#!/usr/bin/env python3
"""cpio newc 归一化:读 stdin 的 newc 流,写 stdout,把 inode / 设备号清零。

为什么需要:macOS 的 BSD cpio 会把 st_ino 写进 newc 头,而 initramfs 的 stage
目录每次重建(inode 号全新)→ cpio 字节不同 → gzip 后尺寸抖动几字节 →
`dtb.initrd4` 的 `linux,initrd-end`(= 0x82800000 + cpio.gz 尺寸)跟着变,
整链 md5 不可复现。newc 头没有校验和,清零是安全的(内核只按名字取文件)。

用法(与 find | cpio 串联):
    find . | cpio -o -H newc | python3 cpio_norm.py | gzip > out.cpio.gz
"""
import sys

MAGIC = b"070701"
HDR = 110          # newc 固定头长度(magic + 13 个 8 位十六进制字段)
F_INO, F_FILESIZE, F_DEVMAJ, F_DEVMIN, F_NAMESIZE = 0, 6, 7, 8, 11


def field(hdr: bytes, idx: int) -> bytes:
    return hdr[6 + 8 * idx: 6 + 8 * (idx + 1)]


def main() -> int:
    src, dst = sys.stdin.buffer, sys.stdout.buffer
    while True:
        hdr = src.read(HDR)
        if len(hdr) < HDR:
            break
        if hdr[:6] != MAGIC:                 # 非 newc(如 070702 crc 变体):原样转发
            dst.write(hdr)
            dst.write(src.read())
            break
        namesize = int(field(hdr, F_NAMESIZE), 16)
        name = src.read(namesize)
        npad = src.read(-(HDR + namesize) % 4)
        filesize = int(field(hdr, F_FILESIZE), 16)
        data = src.read(filesize)
        dpad = src.read(-filesize % 4)

        out = bytearray(hdr)
        out[6 + 8 * F_INO: 6 + 8 * (F_INO + 1)] = b"00000000"
        out[6 + 8 * F_DEVMAJ: 6 + 8 * (F_DEVMAJ + 1)] = b"00000000"
        out[6 + 8 * F_DEVMIN: 6 + 8 * (F_DEVMIN + 1)] = b"00000000"
        dst.write(bytes(out))
        dst.write(name)
        dst.write(npad)
        dst.write(data)
        dst.write(dpad)

        if name.startswith(b"TRAILER!!!"):
            break
    dst.flush()
    return 0


if __name__ == "__main__":
    sys.exit(main())