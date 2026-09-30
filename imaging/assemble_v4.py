#!/usr/bin/env python3
"""assemble_v4.py — 按 NEW 分区布局组装 16MB 整片 flash 镜像。

布局: UBOOT 464K@0x0 | ENV 4K@0x74000 | DTB 64K@0x75000 | KERNEL 2M@0x85000 |
       ROOTFS 2M@0x285000 | CONFIG 300K@0x485000 | APP 5M@0x4D0000 | LOGO 300K@0x9D0000 | DATA -(DATA)@0xA1B000
完成后逐区自检(ENV crc / uImage magic / dtb d00dfeed+usb_wifi+无污染 / hsqs / jffs2 头每字节一致)。

用法: python3 assemble_v4.py <stage_dir> <sdk_dir> <out.bin>
stage_dir = imaging/output(u-boot.bin/env_v4.img/dtb_flash_wifi.dtb/uImage/data.jffs2
已由 make_release.sh 汇聚;不再读 WS/tftpboot)。
"""
import sys, os, hashlib, struct, zlib

T, S, OUT = sys.argv[1:4]
S = os.path.abspath(S)

PARTS = [
    ('UBOOT',  os.path.join(T, 'u-boot.bin'),            0x0,      0x74000),
    ('ENV',    os.path.join(T, 'env_v4.img'),            0x74000,  0x1000),
    ('DTB',    os.path.join(T, 'dtb_flash_wifi.dtb'),    0x75000,  0x10000),
    ('KERNEL', os.path.join(T, 'uImage'),                 0x85000,  0x200000),  # flash boot 用普通 uImage:initrd 变体在无外部 initrd 的 flash 引导下启动即 watchdog 复位(2026-09-17 实测)
    ('ROOTFS', os.path.join(S, 'rootfs', 'root.sqsh4'),  0x285000, 0x200000),
    ('CONFIG', os.path.join(S, 'image', 'config.jffs2'), 0x485000, 0x4B000),
    ('APP',    os.path.join(S, 'rootfs', 'usr.sqsh4.new'), 0x4D0000, 0x500000),
    ('LOGO',   os.path.join(T, 'logo.bin'),              0x9D0000, 0x4B000),
    ('DATA',   os.path.join(T, 'data.jffs2'),            0xA1B000, 0x1000000-0xA1B000),
]

img = bytearray(0x1000000)
for name, fn, off, cap in PARTS:
    if not os.path.exists(fn):
        raise SystemExit(f'[MISSING] {name}: {fn}')
    b = open(fn, 'rb').read()
    if len(b) > cap:
        raise SystemExit(f'[OVERFLOW] {name}: {len(b)} > {cap}')
    img[off:off + len(b)] = b
    print(f'{name:7s} @0x{off:06x} {len(b):8d} B  md5={hashlib.md5(b).hexdigest()[:8]}')

open(OUT, 'wb').write(img)
d = bytes(img)
print('written:', OUT, len(d), 'md5', hashlib.md5(d).hexdigest())

# ---- verify each region ----
k = d[0x85000:0x852000]
assert k[:4] == bytes([0x27, 0x05, 0x19, 0x56]), 'KERNEL bad magic'
assert d[0x285000:0x285004] == b'hsqs' and d[0x4D0000:0x4D0004] == b'hsqs', 'sqsh bad magic'
dt = d[0x75000:0x75000 + 0x10000]
assert dt[:4] == b'\xd0\x0d\xfe\xed', 'DTB bad magic'
assert b'usb_wifi' in dt, 'DTB missing usb_wifi'
assert dt.count(b'\x82\xe7\xfa\xd6') == 0, 'DTB has dtc-polluted initrd-end'
env = d[0x74000:0x75000]
crc, = struct.unpack('<I', env[:4])
assert crc == (zlib.crc32(env[4:]) & 0xFFFFFFFF), 'ENV crc mismatch'
assert b'464K(UBOOT)' in env and b'root=/dev/mtdblock4' in env, 'ENV content bad'
assert b'300K(LOGO)' in env and b'5M(APP),300K(LOGO),-(DATA)' in env, 'ENV missing LOGO part'
assert d[0x0:0x8] == b'\x95\x00\x00\xeaANYKA'[:8], 'UBOOT head bad'
# LOGO 分区:与黄金输入 logo.bin 逐字节一致(原样迁移 dump)
logo_src = open(os.path.join(T, 'logo.bin'), 'rb').read()
assert d[0x9D0000:0x9D0000 + len(logo_src)] == logo_src, 'LOGO region != logo.bin'
# jffs2 heads (CONFIG/DATA) 应与老分区逐字节一致 (85 19 magic)
cfg_h = d[0x485000:0x485000 + 16]
data_h = d[0xA1B000:0xA1B000 + 16]
assert cfg_h[:4] == bytes.fromhex('85 19 03 20') and data_h[:4] == bytes.fromhex('85 19 03 20'), 'jffs2 head bad'
print('ALL REGION CHECKS PASSED')