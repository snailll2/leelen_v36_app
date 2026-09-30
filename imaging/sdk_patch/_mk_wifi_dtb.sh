#!/bin/bash
# _mk_wifi_dtb.sh — 生成 S1E USB-WiFi 版 dtb.initrd4
# 在基板 dtb 上:usb@20200000 下补 usb_wifi(pwr=gpio77)、mmc1/mmc2 status=disable,
# 然后沿 rebuild_dtb_initrd.sh 的同管线:ION 20M->4M -> initrd start/end。
# (pwm0 使能+pinctrl 在 step1 python edit 内完成,base 是 status="disable",不复用只锚 "okay" 的 add_pwm0_pins_dtb.sh)
# 必须先跑 mk_initramfs_mini.sh(新 cpio 尺寸决定 initrd-end)。
set -uo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"   # sdk_patch/(发布树唯一源)
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
. "$ROOT/env.sh"
IMG="$SDK/image"
DTCB="$SDK/os/bd/scripts/dtc/dtc"                 # anyka dtc(回编)
DTCK="$SDK/os/kernel_build_dtbs/scripts/dtc/dtc"  # 校验 dtc
CPIO="$SDK/rootfs/initramfs_mini.cpio.gz"
SRC="$IMG/EVB_CBDR_AK3760E_V1.0.1.dtb"

# 专属 scratch 目录(每次全新 mktemp —— 固定 /tmp 文件名会被其他用户/上次运行留下
# 的 root-owned 文件挡住,报 Permission denied;痛点见 decompile-fail 排查)
WK="$(mktemp -d /tmp/s1e_dtb.XXXXXX 2>/dev/null || { W=/tmp/s1e_dtb_$$; mkdir -p "$W" && echo "$W"; })"
[ -d "$WK" ] && [ -w "$WK" ] || { echo "[ERR] 无法建立可写 scratch($WK);检查 /tmp 权限"; exit 1; }
BASE_WIFI="$WK/base_wifi.dtb"
ION="$WK/dtb_ion_wifi.dtb"
PWM="$WK/dtb_pwm_wifi.dtb"
DTB_WK="$WK"
export DTB_WK

# 依赖预检(缺失项直接点名,便于定位;真机搬机最常见就是 SDK 缺 os/ 或 image/)
for v in DTCB DTCK SRC CPIO; do
  p="${!v}"
  [ -f "$p" ] || { echo "[ERR] $v 缺失: $p (SDK 需含 os/bd/scripts/dtc、os/kernel_build_dtbs/scripts/dtc、image/EVB_CBDR_AK3760E_V1.0.1.dtb、rootfs/initramfs_mini.cpio.gz;见 docs/BUILD.md §1.1)"; exit 1; }
done

# /tmp/dtc 是脚本全程调用的 dtc(绝对路径,PATH 包装拦不到)。macOS 上 SDK 自带的
# DTCB 是 x86-64 Linux ELF,exec 直接 format error —— 仓库自带一份同版本 darwin dtc
# (imaging/inputs/hosttools/darwin/dtc,DTC 1.4.1)优先用它。判据用"能否跑通 --version":
# /tmp 重启会清空,也可能留有误拷的 Linux ELF 占位,只有真能执行才算就位。
if ! /tmp/dtc --version >/dev/null 2>&1; then
    DARWIN_DTC="$ROOT/imaging/inputs/hosttools/darwin/dtc"
    if [ -x "$DARWIN_DTC" ]; then
        cp -f "$DARWIN_DTC" /tmp/dtc && chmod +x /tmp/dtc
        echo "[dtc] 安装仓库自带 darwin dtc -> /tmp/dtc"
    else
        cp -f "$DTCB" /tmp/dtc && chmod +x /tmp/dtc \
            || { echo "[ERR] 建立 /tmp/dtc 失败:DTCB 不可复制/不可执行($DTCB)"; exit 1; }
    fi
fi
/tmp/dtc --version >/dev/null 2>&1 || { echo "[ERR] /tmp/dtc 不可执行(macOS 需 darwin 版 dtc: $ROOT/imaging/inputs/hosttools/darwin/dtc)"; exit 1; }

echo "== 1) decompile base -> edit (usb_wifi + mmc1/2 disable) -> recompile =="
/tmp/dtc -I dtb -O dts "$SRC" -o "$WK/_w.dts" || { echo "decompile-fail(run dtc manually): /tmp/dtc -I dtb -O dts $SRC -o $WK/_w.dts (scratch=$WK)"; exit 1; }
python3 - <<'PY'
import os, posixpath
WK=os.environ["DTB_WK"]
src=open(posixpath.join(WK,"_w.dts")).read()
def rep(o,n):
    global src
    assert o in src, "ANCHOR MISSING: %r"%o[:70]
    src=src.replace(o,n,1)
rep('\t\tusb@20200000 {\n\t\t\tcompatible = "anyka,ak37e-usb";\n\t\t\treg = <0x20200000 0xffff>;\n\t\t\tinterrupts = <0x12 0x0 0x13 0x0>;\n\t\t\tclocks = <0x2 0xf>;\n\t\t\tstatus = "okay";\n\t\t};',
    '\t\tusb@20200000 {\n\t\t\tcompatible = "anyka,ak37e-usb";\n\t\t\treg = <0x20200000 0xffff>;\n\t\t\tinterrupts = <0x12 0x0 0x13 0x0>;\n\t\t\tclocks = <0x2 0xf>;\n\t\t\tstatus = "okay";\n\n\t\t\tusb_wifi {\n\t\t\t\tcompatible = "usb,wifi";\n\t\t\t\tpwr-gpios = <0x5 0x4d 0x0>;\n\t\t\t\tpwr-delay = <0xc8>;\n\t\t\t\tstatus = "okay";\n\t\t\t};\n\t\t};')
rep('\t\tmmc1@20108000 {\n\t\t\tcompatible = "anyka,ak37e-mmc1";\n\t\t\treg = <0x20108000 0x7fff>;\n\t\t\tinterrupts = <0x5 0x0 0x1c 0x0>;\n\t\t\tclocks = <0x2 0x2>;\n\t\t\tstatus = "okay";',
    '\t\tmmc1@20108000 {\n\t\t\tcompatible = "anyka,ak37e-mmc1";\n\t\t\treg = <0x20108000 0x7fff>;\n\t\t\tinterrupts = <0x5 0x0 0x1c 0x0>;\n\t\t\tclocks = <0x2 0x2>;\n\t\t\tstatus = "disable";')
rep('\t\tmmc2@201B0000 {\n\t\t\tcompatible = "anyka,ak37e-mmc2";\n\t\t\treg = <0x201b0000 0x7fff>;\n\t\t\tinterrupts = <0x1b 0x0 0x1c 0x0>;\n\t\t\tclocks = <0x2 0x15>;\n\t\t\tstatus = "okay";',
    '\t\tmmc2@201B0000 {\n\t\t\tcompatible = "anyka,ak37e-mmc2";\n\t\t\treg = <0x201b0000 0x7fff>;\n\t\t\tinterrupts = <0x1b 0x0 0x1c 0x0>;\n\t\t\tclocks = <0x2 0x15>;\n\t\t\tstatus = "disable";')
# --- 2) pwm0:基板为 disable 且无 pinctrl;注入 pwm0_pins 并把 /pwm0 使能+挂 pinctrl(base anchor 是 status="disable",
#    add_pwm0_pins_dtb.sh 只锚 "okay",故直接在这里手动等效注入) ---
rep('\t\t\tpwm5_pins {',
    '\t\t\tpwm0_pins: pwm0_pins {\n\t\t\t\tanyka,pins = <0x52>;\n\t\t\t\tanyka,function = <0x1>;\n\t\t\t\tanyka,pull = <0x1000010>;\n\t\t\t};\n\n\t\t\tpwm5_pins {')
rep('\tpwm0 {\n\t\tcompatible = "anyka,ak37e-pwm0";\n\t\t#pwm-cells = <0x2>;\n\t\tstatus = "disable";',
    '\tpwm0 {\n\t\tcompatible = "anyka,ak37e-pwm0";\n\t\t#pwm-cells = <0x2>;\n\t\tstatus = "okay";\n\t\tpinctrl-names = "default";\n\t\tpinctrl-0 = <&pwm0_pins>;')
# --- 2.5) 【已撤销 no-map】2026-09-23 实机 A/B 反证:给 dma_reserved@0x81400000 加 no-map 会让
#     该区间**没有 struct page**,而 Anyka ION 的 free 路径(ion_heap_clear_pages)会遍历
#     sg_table 的 page 并 vm_map_ram 清零 → 野 struct page → 确定性 panic:
#       PC is at vm_map_ram+0x5c ; LR is at ion_heap_clear_pages+0x1c
#       (Comm: vdec_demo_test / 复现:/data/ak_vdec_sample_static + orig_mon.h264)
#     去掉 no-map 后同一复现器连续跑 100s+95s 无 panic。原厂 DTB/环境也是"不加 no-map"
#     (dump 的 env/dtb 里都没有 no-map / bootargs_rmem) —— 故这里**不再注入 no-map**。
#     需要"既保留又保留 struct page"时,Anyka 内核提供 bootargs 机制:
#     `bootargs_rmem=<size>@<base>`(early_param,见 of_reserved_mem.c),可后续按需启用。
#     ★ 2026-09-24 按用户要求:先还原成"注入 no-map"(当时的可运行版本),H.264 的
#     稳定性问题另议。
# no-map 可关:IC_NOMAP=0 时不注入(原厂 DTB 即无 no-map)。默认 1 保持现状。
# 注意:本段在 python heredoc 里,所以条件判断要用 os.environ(不能写 shell if)。
if os.environ.get("IC_NOMAP", "1") == "1":
    rep('\t\tdma_reserved@0x81400000 {\n',
        '\t\tdma_reserved@0x81400000 {\n\t\t\tno-map;\n')
    print("   no-map: 注入")
else:
    print("   no-map: 不注入(实验)")
# --- 3) /chosen 占位:基板无 linux,initrd-*,anyka dtc 回编也不保证注入;这里直接写占位
#    (start=0x82800000 恒对,end 先用 start 值),稍后 patch_initrd 原地 REPLACE end 为 cpio 真实值 ---
rep('\tchosen {\n\t\tbootargs = ',
    '\tchosen {\n\t\tlinux,initrd-start = <0x82800000>;\n\t\tlinux,initrd-end = <0x82800000>;\n\t\tbootargs = ')
open(posixpath.join(WK,"_w.patch.dts"),"w").write(src)
print("edits ok")
PY
[ -f "$WK/_w.patch.dts" ] || { echo edit-fail; exit 1; }
# --- 1.5) 触摸三件套:基板 EVB_CBDR_AK3760E_V1.0.1 本身**没有 goodix 节点、i2c0 还是
#     disable**、而 i2c2 上的 icn85xx(0x48)反而是 okay 会抢 gpio68/69 —— 三处任缺其一,
#     刷上去触摸整段失效(2026-09-28 实测:产出 dtb_flash_wifi.dtb 缺 goodix、i2c0=disable)。
#     本机面板是 GT911(ID 读回 '911'),按下面补齐/关掉,和设备上正在跑的 DTB 行为对齐。
python3 - "$WK/_w.patch.dts" <<'PY'
import re, sys
p = sys.argv[1]
src = open(p).read()

def block(text, header):
    """返回 header 起那一整块的 [起,止) 下标;header 只写节点名花括号,不带前导 tab。"""
    i = text.find(header)
    assert i >= 0, "ANCHOR MISSING: %r" % header
    j = text.index("{", i)
    d, k = 1, j + 1
    while d:
        if text[k] == "{": d += 1
        elif text[k] == "}": d -= 1
        k += 1
    return i, k, text[i:k]

# 1) i2c0 打开(GT911 挂这条总线,关着就永远探不到)
i, j, blk = block(src, "i2c0@20150000 {")
assert 'status = "disable";' in blk, "i2c0 已不是 disable(改过?),人工确认"
src = src[:i] + blk.replace('status = "disable";', 'status = "okay";', 1) + src[j:]
print("   i2c0: disable -> okay")

# 2) phandle 按当前这份 dts 现解(换基板时编号会变,不能写死):
#    gpio 控制器 = interrupt-parent;icn85xx_pins(anyka,pins=68/69)= GT911 的 RST/INT 复用
def phandle_of(header):
    i, j, blk = block(src, header)
    m = re.search(r"(?<![\w,])phandle = <(0x[0-9a-fA-F]+|\d+)>;", blk)
    assert m, "no phandle in %s" % header
    return m.group(1)

gpio_ph = phandle_of("gpio@20170000 {")
pins_ph = phandle_of("icn85xx_pins {")
print("   phandle: gpio=%s  icn85xx_pins=%s" % (gpio_ph, pins_ph))

# 3) 注入 goodix_ts@14(锚在 i2c0 的 camera@0x42 之前)
i, j, blk = block(src, "camera@0x42 {")
inject = (
    "\t\t\tgoodix_ts@14 {\n"
    '\t\t\t\tcompatible = "goodix,gt911";\n'
    "\t\t\t\treg = <0x14>;\n"
    '\t\t\t\tpinctrl-names = "default";\n'
    "\t\t\t\tpinctrl-0 = <%s>;\n"
    "\t\t\t\tinterrupt-parent = <%s>;\n"
    "\t\t\t\tinterrupts = <0x45 0x1>;\n"
    '\t\t\t\tstatus = "okay";\n'
    "\t\t\t};\n\n" % (pins_ph, gpio_ph)
)
src = src[:i] + inject + src[i:]
print("   goodix_ts@14: 注入")

# 4) i2c2 上的 gslX680/icn85xx 关掉:它们的 irq/reset 正是 gpio69/gpio68,
#    和 GT911 抢脚会让握手与中断双双失效(设备上 ts_icn85xx.ko 确实被 insmod)。
n = 0
for name in ("touch-screen@48 {", "touch-screen@40 {"):
    i, j, blk = block(src, name)
    if 'status = "okay";' in blk:
        src = src[:i] + blk.replace('status = "okay";', 'status = "disable";', 1) + src[j:]
        n += 1
print("   i2c2 触摸节点: 关闭 %d 个" % n)

# 5) usb_wifi 的 pwr-gpios 上面 step1 是**写死 <0x5>** 的 —— 换基板后 0x5 已经不是
#    gpio 控制器(现在是 lcd_power_pins),USB WiFi 的电源脚会解析不到。改成现解的 phandle。
#    只在 usb_wifi 自己块里改,别误伤别的 pwr-gpios。
i, j, blk = block(src, "usb_wifi {")
# 三格 <控制器 脚 极性>,只换第一格;别把 0x4d/0x0 吃掉。
m = re.search(r"pwr-gpios = <(0x[0-9a-fA-F]+)\s+([^>]*\S)\s*>;", blk)
if m:
    if m.group(1) != gpio_ph:
        blk2 = blk[:m.start()] + "pwr-gpios = <%s %s>;" % (gpio_ph, m.group(2)) + blk[m.end():]
        src = src[:i] + blk2 + src[j:]
        print("   usb_wifi pwr-gpios: %s -> %s  (尾部 %s 保留)" % (m.group(1), gpio_ph, m.group(2)))
    else:
        print("   usb_wifi pwr-gpios: %s OK" % gpio_ph)
else:
    print("   usb_wifi pwr-gpios: 未找到(step1 锚变了?人工确认)")

open(p, "w").write(src)
print("touch edits ok")
PY
/tmp/dtc -I dts -O dtb "$WK/_w.patch.dts" -o "$BASE_WIFI" 2>&1 | grep -i error && { echo recompile-error; exit 1; }
echo "base_wifi $(stat -c %s "$BASE_WIFI") B"

echo "== 2) ION 20M->4M(还原 2026-09-24 之前的设置;用户要求先用回能跑的版本) =="
# 2026-09-23:早前把它缩到 4M 是"省内存+消重叠"的权宜;实测 H.264 走 vdec 时 4M 容易顶满
# (流缓冲 2M+参考帧),对齐原厂 20M(0x1400000) 更接近其可用配置。原厂 DTB 即 20M。
# ION 预留区大小:默认 4M(省内存),实验原厂值可 IC_ION_SIZE=0x1400000(20M)。
# 记忆里的线索:4M 时"流缓冲 2M+参考帧"容易顶满 → 解码器可能越出预留区踩普通内存。
# ★ 2026-09-25 实测立论:ION 4M 时 MJPEG **硬解会崩**(用一帧真实门禁 JPEG 做文件回放
#   可稳定复现:硬解 open/send 都成功,随后 app 崩在无关的 LVGL 绘制 draw_letter_normal
#   = 解码器 DMA 越出 4M 预留区踩到普通内存);换成原厂的 20M(0x1400000) 后同一复现
#   不再崩、硬解正常出帧(640x480 YUV420SP),且 **CPU 从 ~90% 降到 ~15%**(同 ~1fps 源)。
#   故默认改为原厂值 20M;要省内存可 IC_ION_SIZE=0x400000 回退(但硬解就别开了)。
ION_ARG="${IC_ION_SIZE:-0x1400000}"
echo "   ION size -> $ION_ARG"
python3 "$HERE/patch_sizes.py" "$BASE_WIFI" "$ION" \
  "reserved-memory/dma_reserved@0x81400000" "size" "$ION_ARG" \
  "reserved-memory/dma_reserved@0x81400000" "reg"   "$ION_ARG" || exit 1

echo "== 2.5) pwm0 bake 已并入 step1 python edit(基板 status=disable 须手动使能+pinctrl) =="

echo "== 3) initrd start/end =="
# cpio 尺寸决定 initrd-end。用 `wc -c` 而不是 `stat -c %s`:BSD stat 没有 -c,
# 本机(或任何没把 imaging/hosttools 放到 PATH 最前的调用)会拿到空串 → SIZE=0 →
# end 被写回成 start(等于没有 initramfs),DTB 看着正常却起不来内核。静默错,故换掉。
START=$((0x82800000)); SIZE=$(wc -c < "$CPIO" | tr -d ' '); END=$((START+SIZE))
[ $END -lt $((0x83000000)) ] || { echo "initrd-end 撞 CMA!"; exit 1; }
echo "cpio=$SIZE B  start=0x$(printf %x $START)  end=0x$(printf %x $END)"
python3 "$HERE/patch_initrd.py" "$ION" "$(printf %x $START)" "$(printf %x $END)" "$IMG/dtb.initrd4" || exit 1

echo "== 4) verify =="
"$DTCK" -I dtb -O dts "$IMG/dtb.initrd4" -o "$IMG/check4_wifi.dts" 2>&1 && echo "dtc rc=0"
echo "--- usb_wifi ---";  awk '/usb_wifi \{/{f=1} f{print} f&&/};/{exit}' "$IMG/check4_wifi.dts"
echo "--- mmc1/2 status ---"; grep -E 'mmc1@20108000|mmc2@201B0000' -A9 "$IMG/check4_wifi.dts" | grep -E 'mmc[0-2]@|status'
echo "--- chosen ---"; awk '/^\tchosen \{/{f=1} f{print; if(/^\t\};/)exit}' "$IMG/check4_wifi.dts"
ls -la "$IMG/dtb.initrd4"

# --- 5) 触摸守门校验:不合格直接 fail,不让坏 DTB 流进 make_release/烧录 ---
# 2026-09-28 堵的雷:基板缺 goodix + i2c0 disable,产出看着正常(能启动、能出图),
# 但一刷就触摸整段失效;当时 _imgwork/slices/DTB.bin 就是这么一份坏的。
G_OK=$(awk '/goodix_ts@14 \{/{f=1} f&&/status =/{print $3; exit}' "$IMG/check4_wifi.dts")
I_OK=$(awk '/i2c0@20150000 \{/{f=1} f&&/status =/{print $3; exit}' "$IMG/check4_wifi.dts")
T48=$(awk '/touch-screen@48 \{/{f=1} f&&/status =/{print $3; exit}' "$IMG/check4_wifi.dts")
fail=0
[ -n "$G_OK" ] || { echo "[ERR] 产出 DTB 缺 goodix_ts@14 —— 刷上去触摸全死"; fail=1; }
[ "$G_OK" = '"okay";' ] || { echo "[ERR] goodix_ts@14 status=$G_OK (须 \"okay\")"; fail=1; }
[ "$I_OK" = '"okay";' ] || { echo "[ERR] i2c0 status=$I_OK (GT911 总线,须 \"okay\")"; fail=1; }
[ "$T48" = '"disable";' ] || { echo "[ERR] i2c2 touch-screen@48 status=$T48 —— 会抢 gpio68/69"; fail=1; }
# usb_wifi 的 pwr-gpios 必须指到 gpio 控制器本身,写死 0x5 换基板后会指到
# lcd_power_pins → 解析不到脚、WiFi 电源不受控(静默坏)。
# 两边都剥掉 < > ; 再比:phandle 行是 `<0x7>;` 一个字段,pwr-gpios 行是 `<0x7` 一个字段。
GPH=$(awk '/gpio@20170000 \{/{f=1} f&&/^[ \t]*phandle = </{print $3; exit}' "$IMG/check4_wifi.dts" | tr -d '<>;')
UPH=$(awk '/usb_wifi \{/{f=1} f&&/pwr-gpios/{print $3; exit}' "$IMG/check4_wifi.dts" | tr -d '<>;')
[ -n "$GPH" ] || { echo "[ERR] 取不到 gpio@20170000 的 phandle"; fail=1; }
[ -n "$UPH" ] || { echo "[ERR] 取不到 usb_wifi 的 pwr-gpios"; fail=1; }
[ "$UPH" = "$GPH" ] || { echo "[ERR] usb_wifi pwr-gpios=$UPH 但 gpio 控制器=$GPH (悬空引用)"; fail=1; }
[ $fail -eq 0 ] || { echo "[ERR] 触摸守门校验未过,坏 DTB 已中止产出"; exit 1; }
echo "   触摸守门: goodix_ts@14=$G_OK i2c0=$I_OK touch-screen@48=$T48 pwr-gpios=$UPH  OK"

echo "DONE"