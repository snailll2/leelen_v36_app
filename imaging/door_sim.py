#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""door_sim.py — Mac 模拟门口机,主动向室内机发起呼叫/挂断/RTP 语音(2026-09-30)

用途:测设备被叫侧(ic_sdp_server)——INVITE→振铃→切对讲屏→ACK→双向 PCMA→HANDUP。

组包与 app/intercom/ic_sdp.c 的 ic_sdp_build 逐字节同构(27B 头 + AES 子头 + LRC),
真机样本对照见 ic_sdp.c 自检段与 sdp_vendor_probe.py。

⚠️ 设备被叫 socket 绑死 eth0(SO_BINDTODEVICE "eth0",ic_sdp_server.c udp_bind):
   包必须从**现场网口**进(设备 eth0=10.99.15.165)。Mac 需有现场网链路
   (旧 en7 时代: setup_field_ip.sh 给网卡配 10.99.15.200 再发)。
   设备回包固定发到 对端IP:5060(硬编码),所以本工具必须绑 5060 收 ACK/HANDUP。

用法:
  python3 imaging/door_sim.py call   --src-ip 10.99.15.200 --to-ip 10.99.15.165 \
        [--from-num 0006-9001] [--to-num 0006-3001] [--listen 60]
  python3 imaging/door_sim.py handup --src-ip 10.99.15.200 --to-ip 10.99.15.165
  python3 imaging/door_sim.py rtp    --to-ip 10.99.15.165 [--secs 10] [--src-ip ...]
  python3 imaging/door_sim.py decode <hex>      # 离线解一个抓到的包
"""
import argparse, json, math, os, random, socket, struct, sys, time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from sdp_vendor_probe import derive_key, aes_ecb_enc, aes_ecb_dec, num_to_5b, num5_to_str

STATE = "/tmp/door_sim_state.json"

# 子头 [4..5] = cmd | (mode<<8): 0x0001 呼叫INVITE 0x0214 挂断 0x0110 ACK
CMD_INVITE, CMD_MONITOR, CMD_ACK, CMD_HANDUP = 0x01, 0x02, 0x10, 0x14
MODE_INVITE, MODE_ACK, MODE_ACT = 0, 1, 2

# 门口机呼叫文本:以真机监控样本(ic_sdp.c 自检 V_INVITE)为模板,cmd 换 0x01;
# 被叫侧只看 cmd/mode 不看文本(ic_sdp_server.c srv_handle_signal),文本仅为仿真度。
SDP_CALL = ("From={my}?4\nTo={peer}\nAudio=PCMA/8000\nAudioPort=7078\n"
            "Video=H264/90000\nVideo=JPEG/90000\nVideoPort=9078\n"
            "Resolution=4,3,0\nGroupId=0\n")
SDP_HANDUP = "From={my}?4\nTo={peer}\n"


def build(sid, token, cmd, mode, role, my, peer, text):
    """镜像 ic_sdp_build:返回完整 UDP 载荷。"""
    tb = text.encode()
    pt = bytearray(12 + len(tb))
    struct.pack_into("<H", pt, 0, len(tb) + 9)      # [0..1] tlen+9
    pt[4], pt[5] = cmd, mode
    struct.pack_into("<H", pt, 6, role & 0xffff)    # [6..7] role
    struct.pack_into("<I", pt, 8, token & 0xffffffff)  # [8..11] token
    pt[12:] = tb
    # ic_aes_ecb_encrypt 补零到 16 倍数;aes_ecb_enc 用 openssl -nopad 会丢尾部不满块,
    # 必须自己补零(ic_sdp.c 里 parse 也会 rstrip 掉尾零)
    if len(pt) & 15:
        pt += b"\x00" * (16 - (len(pt) & 15))
    ct = aes_ecb_enc(derive_key(sid), bytes(pt))
    total = 27 + len(ct) + 1
    out = bytearray(total)
    out[0:3] = b"\xd1\xd2\xd5"
    out[3], out[4], out[5], out[6] = 0x01, 0x04, 0xFF, 0xFF
    struct.pack_into("<I", out, 7, sid & 0xffffffff)
    out[11] = mode                                   # 头 mode(与子头 mode 同值)
    out[12] = 0x11
    struct.pack_into("<I", out, 13, total)
    out[17:22] = num_to_5b(my)
    out[22:27] = num_to_5b(peer)
    out[27:27 + len(ct)] = ct
    out[total - 1] = (0 - sum(out[:total - 1])) & 0xff
    return bytes(out)


def parse(pkt):
    if len(pkt) < 45 or pkt[:3] != b"\xd1\xd2\xd5":
        return None
    if (0 - sum(pkt[:-1])) & 0xff != pkt[-1]:
        return {"err": "LRC mismatch", "raw": pkt[:27].hex()}
    sid = struct.unpack_from("<I", pkt, 7)[0]
    total = struct.unpack_from("<I", pkt, 13)[0]
    ct = pkt[27:-1]
    pt = aes_ecb_dec(derive_key(sid), ct)
    tlen = struct.unpack_from("<H", pt, 0)[0]
    cmd, mode, role = pt[4], pt[5], struct.unpack_from("<H", pt, 6)[0]
    token = struct.unpack_from("<I", pt, 8)[0]
    text = pt[12:12 + max(0, tlen - 9)].rstrip(b"\x00").decode("utf-8", "replace")
    return {"sid": sid, "total": total, "hdr_mode": pkt[11], "cmd": cmd,
            "mode": mode, "role": role, "token": token,
            "from": num5_to_str(pkt[17:22]), "to": num5_to_str(pkt[22:27]),
            "text": text}


def sock_bound(src_ip, port):
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    s.bind((src_ip or "0.0.0.0", port))
    return s


def cmd_call(a):
    sid = random.getrandbits(32) or 1
    token = random.getrandbits(32)
    text = SDP_CALL.format(my=a.from_num, peer=a.to_num)
    pkt = build(sid, token, CMD_INVITE, MODE_INVITE, 0xFFFF, a.from_num, a.to_num, text)
    s = sock_bound(a.src_ip, 5060)
    s.sendto(pkt, (a.to_ip, 5060))
    print(f"[call] INVITE 已发 → {a.to_ip}:5060  {len(pkt)}B  sid={sid:#x} token={token:#x}")
    print(f"[call] From={a.from_num}?4 To={a.to_num}  (源 {a.src_ip or '0.0.0.0'}:5060)")
    json.dump({"sid": sid, "token": token, "from_num": a.from_num, "to_num": a.to_num,
               "to_ip": a.to_ip, "src_ip": a.src_ip}, open(STATE, "w"))
    deadline = time.time() + a.listen
    s.settimeout(0.5)
    while time.time() < deadline:
        try:
            data, addr = s.recvfrom(2048)
        except socket.timeout:
            continue
        info = parse(data)
        tag = time.strftime("%H:%M:%S")
        if not info:
            print(f"[{tag}] 收到 {len(data)}B 非法包 from {addr[0]}")
        elif "err" in info:
            print(f"[{tag}] {info}")
        else:
            print(f"[{tag}] ← {addr[0]} cmd={info['cmd']:#04x} mode={info['mode']} "
                  f"role={info['role']} token={info['token']:#x}")
            print(f"        From={info['from']} To={info['to']}  text={info['text']!r}")
    s.close()
    print(f"[call] 监听 {a.listen}s 结束")


def cmd_handup(a):
    st = json.load(open(STATE))
    text = SDP_HANDUP.format(my=st["from_num"], peer=st["to_num"])
    pkt = build(st["sid"], st["token"], CMD_HANDUP, MODE_ACT, 0, st["from_num"], st["to_num"], text)
    s = sock_bound(a.src_ip or st.get("src_ip"), 5060)
    s.sendto(pkt, (a.to_ip or st["to_ip"], 5060))
    print(f"[handup] HANDUP(0x0214) 已发 → {a.to_ip or st['to_ip']}:5060  {len(pkt)}B")
    s.settimeout(2.0)
    try:
        data, addr = s.recvfrom(2048)
        info = parse(data)
        print(f"[handup] ← {addr[0]} {info and {k: info[k] for k in ('cmd','mode','text') if k in info}}")
    except socket.timeout:
        print("[handup] 2s 无回包(设备侧挂断不一定回)")
    s.close()


def alaw(pcm16):
    """16-bit PCM → A-law (G.711)。"""
    import array
    out = bytearray(len(pcm16))
    for i, v in enumerate(pcm16):
        v >>= 2                          # 14-bit 有符号
        sign = 0x80 if v < 0 else 0
        if v < 0: v = -v
        if v > 8159: v = 8159
        exp = 7
        while exp and v <= (1 << (exp + 2)) - 1:  # (exp+3) 段落近似
            exp -= 1
        mant = (v >> (exp + 3)) & 0x0f
        out[i] = ~(sign | (exp << 4) | mant) & 0xff
    return bytes(out)


def cmd_rtp(a):
    s = sock_bound(a.src_ip, 7078)
    peer = (a.to_ip, 7078)
    ssrc = random.getrandbits(32) or 1
    seq, ts, sent, got, got_bytes = 0, 0, 0, 0, 0
    mic = open("/tmp/door_sim_mic.raw", "wb")
    t_end = time.time() + a.secs
    next_t = time.time()
    s.settimeout(0.02)
    while time.time() < t_end:
        # 20ms 正弦(440Hz) → PCMA → RTP PT=8
        pcm = [int(8000 * math.sin(2 * math.pi * 440 * (ts + i) / 8000)) for i in range(160)]
        hdr = struct.pack("!BBHII", 0x80, 8, seq & 0xffff, ts & 0xffffffff, ssrc)
        s.sendto(hdr + alaw(pcm), peer)
        seq += 1; ts += 160; sent += 1
        next_t += 0.02
        d = next_t - time.time()
        if d > 0: time.sleep(d)
        while True:
            try:
                data, addr = s.recvfrom(2048)
            except socket.timeout:
                break
            got += 1; got_bytes += len(data)
            mic.write(data[12:])
    mic.close()
    print(f"[rtp] 发 {sent} 包 → {a.to_ip}:7078 ; 收 {got} 包 {got_bytes}B (对端 mic)")
    print(f"[rtp] 对端语音 A-law 落 /tmp/door_sim_mic.raw ;"
          f" 播放: ffmpeg -f alaw -ar 8000 -ac 1 -i /tmp/door_sim_mic.raw mic.wav")
    s.close()


def cmd_decode(a):
    print(json.dumps(parse(bytes.fromhex(a.hex)), ensure_ascii=False, indent=2))


def cmd_video(a):
    """模拟门口机往设备 9078 推 H.264(Annex-B)。

    封装 = ic_sdp_client.handle_video / ic_sdp_server.srv_handle_video 的解析逆向:
      UDP 载荷 = 12B RTP + 4B 头 + 2B 大端媒体长 + 媒体字节
      头 byte15 高 2bit = 帧位置(00单包/01帧首/10中段/11帧末),0x40=关键帧/0x10=非关键
    设备侧 H.264 逐包喂硬解,还有 IDR 卫生闸 —— 所以**必须从文件头(SPS/PPS/IDR)开始发**,
    循环回卷天然满足(每个 GOP 头都是参数集)。
    """
    if not os.path.isfile(a.file):
        sys.exit(f"[video] 找不到 {a.file}")
    data = open(a.file, "rb").read()
    print(f"[video] 素材 {a.file} {len(data)}B → {a.to_ip}:9078  {a.fps}fps 循环 {a.secs}s")
    s = sock_bound(a.src_ip, 9078)
    peer = (a.to_ip, 9078)
    ssrc = random.getrandbits(32) or 1
    seq = ts = sent = 0
    pkt_int = a.mtu / (a.bitrate * 1000 / 8)      # 按目标码率匀速,不按帧边界
    next_t = time.time()
    t_end = time.time() + a.secs
    off = 0
    while time.time() < t_end:
        chunk = data[off:off + a.mtu]
        if not chunk:
            off, chunk = 0, data[:a.mtu]          # 回卷:GOP 头又是 SPS/PPS/IDR
        tail = off + a.mtu >= len(data)
        # 位置位:组首 01 / 组末 11 / 单块 00 / 中段 10(粗粒度,设备只用于嗅探门)
        pos = 0b00 if (off == 0 and tail) else (0b01 if off == 0 else (0b11 if tail else 0b10))
        # 关键帧标志:块内扫 NAL(5=IDR,7=SPS,8=PPS)
        kf = 0x40 if any(chunk[k:k+5] in (b"\x00\x00\x00\x01\x65", b"\x00\x00\x00\x01\x67",
                                          b"\x00\x00\x00\x01\x68") for k in range(0, max(1, len(chunk)-5))) else 0x10
        hdr = struct.pack("!BBHII", 0x80, 96, seq & 0xffff, ts & 0xffffffff, ssrc)
        head4 = bytes([0, 0, 0, (pos << 6) | kf])
        s.sendto(hdr + head4 + struct.pack("!H", len(chunk)) + chunk, peer)
        seq += 1; ts += 3600 // a.fps; sent += 1; off += a.mtu
        next_t += pkt_int
        d = next_t - time.time()
        if d > 0: time.sleep(d)
    s.close()
    print(f"[video] 完成:发 {sent} 包({sent * a.mtu // 1024}KB) → {a.to_ip}:9078")


def main():
    p = argparse.ArgumentParser()
    sub = p.add_subparsers(dest="cmd", required=True)
    c = sub.add_parser("call"); c.add_argument("--src-ip"); c.add_argument("--to-ip", required=True)
    c.add_argument("--from-num", default="0006-9001"); c.add_argument("--to-num", default="0006-3001")
    c.add_argument("--listen", type=int, default=60)
    h = sub.add_parser("handup"); h.add_argument("--src-ip"); h.add_argument("--to-ip")
    r = sub.add_parser("rtp"); r.add_argument("--to-ip", required=True)
    r.add_argument("--src-ip"); r.add_argument("--secs", type=int, default=10)
    v = sub.add_parser("video"); v.add_argument("--to-ip", required=True)
    v.add_argument("--file", default=os.path.join(os.path.dirname(os.path.abspath(__file__)),
                                                  "captures", "orig_mon.h264"))
    v.add_argument("--src-ip"); v.add_argument("--secs", type=int, default=15)
    v.add_argument("--fps", type=int, default=25); v.add_argument("--mtu", type=int, default=1400)
    v.add_argument("--bitrate", type=int, default=2500, help="kbps,控制发包节奏")
    d = sub.add_parser("decode"); d.add_argument("hex")
    a = p.parse_args()
    {"call": cmd_call, "handup": cmd_handup, "rtp": cmd_rtp,
     "video": cmd_video, "decode": cmd_decode}[a.cmd](a)


if __name__ == "__main__":
    main()
