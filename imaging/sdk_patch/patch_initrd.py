#!/usr/bin/env python3
"""patch_initrd.py — 在原 dtb 的 /chosen 原地 REPLACE linux,initrd-start/end 的值(不新增属性)。

用途:Anyka 私有 dtc 回编时会在 /chosen 注入一份硬编码 linux,initrd-start/end。
这里把它们的值改成当前 initramfs 的真实 start/end(window 对 start 恒 0x82800000,
end=0x82800000+cpio_size)。只改 4 字节,不增删 prop,不会产生重复属性。

用法: python3 patch_initrd.py <in.dtb> <start_hex> <end_hex> <out.dtb>
"""
import sys, struct

def main():
    inp, start_s, end_s, outp = sys.argv[1:5]
    start, end = int(start_s, 16), int(end_s, 16)
    dt = bytearray(open(inp, 'rb').read())
    assert struct.unpack('>I', dt[:4])[0] == 0xd00dfeed, "not a dtb"
    st_off = struct.unpack('>I', dt[8:12])[0]
    ss_off = struct.unpack('>I', dt[12:16])[0]
    s_size = struct.unpack('>I', dt[32:36])[0]
    st_size = struct.unpack('>I', dt[36:40])[0]
    strings = bytes(dt[ss_off:ss_off + s_size])
    st = bytes(dt[st_off:st_off + st_size])

    def g(no):
        e = strings.find(b'\0', no)
        return strings[no:e].decode()

    def al(n):
        return (n + 3) & ~3

    # 定位 /chosen (根下首层节点名为 chosen)
    target_off = {}  # {propname: absolute file offset of value u32}
    i = 0
    path = []
    found_start = found_end = False
    while i < len(st):
        tok = struct.unpack('>I', st[i:i+4])[0]
        if tok == 1:  # BEGIN_NODE
            e = st.index(b'\0', i+4)
            nm = st[i+4:e].decode()
            path.append(nm)
            i = e + 1; i += (al(i - st_off) - (i - st_off))
        elif tok == 2:  # END_NODE
            path.pop(); i += 4
        elif tok == 3:  # PROP
            ln, no = struct.unpack('>II', st[i+4:i+12])
            nm = g(no)
            val_abs = st_off + i + 12
            if path == ['', 'chosen'] and ln >= 4:
                if nm == 'linux,initrd-start':
                    target_off['start'] = val_abs; found_start = True
                elif nm == 'linux,initrd-end':
                    target_off['end'] = val_abs; found_end = True
            i += 12 + al(ln)
        elif tok == 4:  # NOP
            i += 4
        elif tok == 9:  # END
            break
        else:
            break

    if not found_end:
        print(f"ERROR: linux,initrd-end not found in /chosen (dtc 未注入占位?); file size={len(dt)}")
        sys.exit(1)
    # start 由 dtc 注入或已存在;缺失则忽略(start 默认 0x82800000 正确)
    if found_start:
        struct.pack_into('>I', dt, target_off['start'], start)
    struct.pack_into('>I', dt, target_off['end'], end)
    open(outp, 'wb').write(bytes(dt))
    print(f"OK  start@0x{target_off.get('start',0):x}={'missing,kept default 0x82800000' if not found_start else hex(start)}  "
          f"end@0x{target_off['end']:x}={hex(end)}  out={outp} ({len(dt)} B)")

if __name__ == '__main__':
    main()