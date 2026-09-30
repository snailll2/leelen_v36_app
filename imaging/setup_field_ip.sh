#!/bin/bash
# setup_field_ip.sh — 给 Mac 的网卡配一个**唯一**的现场网 IP
#
# 为什么必须做这一步:
#   若 Mac 网卡上配着与真机相同的 IP(如真机室内机 eth0 的地址),Mac 会应答它的 ARP
#   抢走真机的流量 —— 实测症状=探针能收到门口机的**信令应答**,但收不到**视频**
#   (门口机 ARP 问真机 IP 时有两个主机应答,视频推给谁不确定)。
#   而且门口机只认现场网段(真机 eth0 所在的 /19 超网)内的源地址 —— 用别的地址发它
#   直接不理(实测用 198.19.2.125 发,零应答)。所以必须给 Mac 一个现场网内**没人用**的地址。
#
# 用法(库里默认是**占位网段 10.99.x**;到现场用真实网段时传参或环境变量覆盖):
#   sudo ./imaging/setup_field_ip.sh                        # 默认 en7 + $IP 默认值
#   sudo ./imaging/setup_field_ip.sh en7 <现场网空闲IP>      # 显式传参
#   FIELD_SRC_IP=<空闲IP> FIELD_DEV_IP=<真机IP> FIELD_PEER_IP=<门口机IP> sudo -E ./imaging/setup_field_ip.sh
#   sudo ./imaging/setup_field_ip.sh --undo                 # 还原(删掉临时 IP,不动原配置)
set -e

IF=en7
IP="${FIELD_SRC_IP:-10.99.15.200}"        # 给 Mac 配的现场网临时地址(须现场网内没人用)
DEV_IP="${FIELD_DEV_IP:-10.99.15.165}"    # 真机(室内机)eth0 的 IP:撞号检查 + ping
PEER_IP="${FIELD_PEER_IP:-10.99.15.3}"    # 门口机 IP:ping + 探针示例
UNDO=0
while [ $# -gt 0 ]; do
  case "$1" in
    --undo) UNDO=1; shift ;;
    *) if [ "$IF" = en7 ] && [ "$1" != en7 ]; then IF="$1"; else IP="$1"; fi; shift ;;
  esac
done

[ "$(id -u)" = 0 ] || { echo "需要 root: sudo $0 $@"; exit 1; }

if [ "$UNDO" = 1 ]; then
  ifconfig "$IF" inet "$IP" delete 2>/dev/null || true
  echo "已删除临时 IP $IP($IF)"
  ifconfig "$IF" | grep "inet "
  exit 0
fi

# 1) 删掉和真机撞号的地址(只删本接口上的)
if ifconfig "$IF" 2>/dev/null | grep -q "inet $DEV_IP "; then
  ifconfig "$IF" inet "$DEV_IP" delete
  echo "已删除撞号地址 $DEV_IP($IF) —— 真机的 IP 归还给真机"
else
  echo "($IF 上没有 $DEV_IP,跳过)"
fi

# 2) 配唯一地址
ifconfig "$IF" inet "$IP" netmask 255.255.224.0 alias
echo "已配置 $IF 现场 IP = $IP"

# 3) 验证
echo "--- $IF 现有地址 ---"
ifconfig "$IF" | grep "inet "
echo "--- 连通性 ---"
for t in "$PEER_IP" "$DEV_IP"; do
  printf "  ping %-16s " "$t"
  ping -c1 -t2 "$t" >/dev/null 2>&1 && echo OK || echo FAIL
done
echo
echo "下一步:"
echo "  python3 imaging/sdp_vendor_probe.py --src-ip $IP --peer-ip $PEER_IP --secs 40 --h264 /tmp/mon_ok.h264"
