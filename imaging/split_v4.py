#!/usr/bin/env python3
"""split_v4.py — 从源组件生成 8 个独立分区切片(+manifest)。

与 assemble_v4.py 同源(同一份组件事物,offset/md5 完全一致),保证分区烧录
与整片烧录内容逐字节相同。ENV 除外:切片是完整 4096(CRC 覆盖尾部 padding)。

用法:
  python3 split_v4.py                 # 默认: env.py 的 T=IC_OUT → output/_imgwork/slices
  python3 split_v4.py <OUT> <SDK>     # WSL/make_release 传 Linux 路径(与 assemble_v4 同款签名)
"""
import sys, os, hashlib, json

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..'))
from env import WS, TFTP as T, SDK as _SDK   # env.py:INTERCOM_WS 覆盖工作区根(勿再手写绝对路径)

if len(sys.argv) >= 3:
    OUT, S = sys.argv[1], sys.argv[2]
else:
    OUT = sys.argv[1] if len(sys.argv) > 1 else os.path.join(T, '_imgwork', 'slices')
    S = _SDK

# (name, offset, cap, source file)
PARTS = [
    ('UBOOT',  0x0,      0x74000,  os.path.join(T, 'u-boot.bin')),
    ('ENV',    0x74000,  0x1000,   os.path.join(T, 'env_v4.img')),
    ('DTB',    0x75000,  0x10000,  os.path.join(T, 'dtb_flash_wifi.dtb')),
    ('KERNEL', 0x85000,  0x200000, os.path.join(T, 'uImage')),          # flash boot 必须普通 uImage:initrd 变体无外部 initrd 时启动即 watchdog 复位(2026-09-17 实测)
    ('ROOTFS', 0x285000, 0x200000, os.path.join(S, 'rootfs', 'root.sqsh4')),
    ('CONFIG', 0x485000, 0x4B000,  os.path.join(S, 'image', 'config.jffs2')),
    ('APP',    0x4D0000, 0x500000, os.path.join(S, 'rootfs', 'usr.sqsh4.new')),
    ('LOGO',   0x9D0000, 0x4B000,  os.path.join(T, 'logo.bin')),
    ('DATA',   0xA1B000, 0x1000000-0xA1B000, os.path.join(T, 'data.jffs2')),
]

os.makedirs(OUT, exist_ok=True)
man = {}
for name, off, cap, src in PARTS:
    b = open(src, 'rb').read()
    if len(b) > cap:
        raise SystemExit(f'[OVERFLOW] {name}: {len(b)} > {cap}')
    # KERNEL: 零填充到 cap。否则 u-boot boot_normal 按 env kernel_size=0x200000 整读,
    # 分区尾(0x18c408..0x200000)若为擦除 0xFF → RAM 映像尾带 0xFF 垃圾 → 内核早期挂(2026-09-18 定论)。
    # 只烧 size 字节会把尾部留在 0xFF;整片(B_full 零底)天然无恙,分区烧须显式补零。
    if name == 'KERNEL':
        b = b + b'\x00' * (cap - len(b))
    fn = os.path.join(OUT, f'{name}.bin')
    open(fn, 'wb').write(b)
    h = hashlib.md5(b).hexdigest()
    man[name] = {'off': hex(off), 'cap': hex(cap), 'size': len(b), 'md5': h, 'src': src}
    print(f'{name:7s} off={off:#08x} cap={cap:#06x} size={len(b):8d}  md5={h[:16]}')

# 与整片镜像交叉核对:切片写入镜像对应偏移后应等于 B_full_16MB_v4.bin
img = open(os.path.join(T, 'B_full_16MB_v4.bin'), 'rb').read()
cross_ok = True
for name, off, cap, src in PARTS:
    b = open(os.path.join(OUT, f'{name}.bin'), 'rb').read()
    if img[off:off + len(b)] != b:
        cross_ok = False
        print(f'[CROSS-FAIL] {name} 与整片镜像偏移不一致!')
print('整片交叉核对:', 'OK (切片 = 整片对应区段逐字节相同)' if cross_ok else 'FAIL')

with open(os.path.join(OUT, 'manifest.json'), 'w') as f:
    json.dump(man, f, indent=2)
with open(os.path.join(OUT, 'manifest.txt'), 'w') as f:
    for name, m in man.items():
        f.write(f'{name} {m["off"]} {m["cap"]} {m["size"]} {m["md5"]}\n')
print('manifest ->', os.path.join(OUT, 'manifest.json'))