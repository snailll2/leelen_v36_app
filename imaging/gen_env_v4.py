#!/usr/bin/env python3
"""gen_env_v4.py — 生成 NEW 布局 u-boot ENV(en_anycloud 格式,CRC=zlib.crc32)。

NEW mtdparts: spi0.0:464K(UBOOT),4K(ENV),64K(DTB),2M(KERNEL),2M(ROOTFS),300K(CONFIG),5M(APP),300K(LOGO),-(DATA)
bootargs root=/dev/mtdblock4(新布局下 mtdblock4=ROOTFS;cfg 源硬编码 mtdblock6 指向 APP,错)。

用法: python3 gen_env_v4.py <out.img>
"""
import sys, zlib, struct

def build(vars_):
    data = b''.join(k.encode() + b'=' + v.encode() + b'\0' for k, v in vars_)
    data = data.ljust(0x1000 - 4, b'\xff')
    crc = zlib.crc32(data) & 0xFFFFFFFF
    return struct.pack('<I', crc) + data

def _dtb_size():
    """读同目录 dtb_flash_wifi.dtb 实际字节数(u-boot sf read 按 dtb_size 读;
    分区 cap=0x10000 但实际 dtb=63745B=0xF901,读多/读少都不对)。"""
    import os
    here = os.path.dirname(os.path.abspath(__file__))
    for p in (os.path.join(here, 'dtb_flash_wifi.dtb'),
              os.path.join(here, 'output', 'dtb_flash_wifi.dtb'),
              os.path.join(here, 'inputs', 'dtb_flash_wifi.dtb')):
        if os.path.exists(p):
            return hex(os.path.getsize(p))
    return '0xF901'  # 兜底:实测 63745B

VARS = [
    ('a_uboot_flags', '0x1'), ('sf_hz', '80000000'), ('part_table_offset', '0x0'),
    ('kernel_offset', '0x85000'), ('kernel_size', '0x200000'), ('kernel_addr', '0x80008000'),
    ('dtb_offset', '0x75000'), ('dtb_size', _dtb_size()), ('dtb_addr', '0x81300000'),
    ('fdt_high', '0xFFFFFFFF'), ('update_flag', '0x0'), ('loadaddr', '0x80008000'),
    ('fdtcontroladdr', '0x81300000'), ('filesize', '0x0'), ('image_name', 'uImage'),
    ('update_offset', '0x0'), ('update_size', '0x0'),
    ('update', 'tftp $(loadaddr) $(image_name); sf probe ; sf update $(loadaddr) $(update_offset) $(filesize) '),
    ('ethaddr', '00:55:7b:b5:7d:f7'), ('ipaddr', '192.168.50.199'), ('serverip', '192.168.50.220'),
    ('netmask', '255.255.255.0'), ('baudrate', '115200'), ('console', 'ttySAK0,115200n8'),
    ('mtd_root', '/dev/mtdblock4'), ('rootfstype', 'squashfs'), ('init', '/sbin/init'),
    ('mem', 'mem=64M'), ('memsize', 'memsize=64M'),
    ('mtdparts', 'mtdparts=spi0.0:464K(UBOOT),4K(ENV),64K(DTB),2M(KERNEL),2M(ROOTFS),300K(CONFIG),5M(APP),300K(LOGO),-(DATA)'),
    ('mtdparts1', ''),
    ('bootargs', 'console=ttySAK0,115200n8 root=/dev/mtdblock4 rootfstype=squashfs init=/sbin/init mtdparts=spi0.0:464K(UBOOT),4K(ENV),64K(DTB),2M(KERNEL),2M(ROOTFS),300K(CONFIG),5M(APP),300K(LOGO),-(DATA) mem=64M memsize=64M bootargs_rmem=0x1400000@0x81400000 loglevel=1'),
    ('setcmd', 'setenv bootargs console=${console} root=${mtd_root} rootfstype=${rootfstype} init=${init} mem=${memsize}'),
    ('read_kernel', 'sf probe 0:0 ${sf_hz} 0; sf read ${loadaddr} ${kernel_offset} ${kernel_size}'),
    ('read_dtb', 'sf probe 0:0 ${sf_hz} 0; sf read ${fdtcontroladdr} ${dtb_offset} ${dtb_size};fdt addr ${fdtcontroladdr}'),
    # boot_normal:2026-09-18 修复 flash 启动挂死。原版把"env set bootargs(长约
    # 200B)+ run read_dtb + run read_kernel + bootm"整成一条超长宏,展开 >500 字符,
    # u-boot 命令行解析打爆 → "jizy Starting kernel" 后永不解压(只走 A-sequence
    # 三条独立命令可启)。修法:完整 bootargs 已静态封进上面 bootargs 变量(bootm
    # 直接取用,无需 env set),boot_normal 只留三条已验证的短命令。
    ('boot_normal', 'run read_dtb; run read_kernel; bootm ${loadaddr} - ${fdtcontroladdr}'),
    ('bootcmd', 'if ping 192.168.50.130; then setenv _rcvd 1; else run boot_normal; fi'), ('logo_switch', '0x0'), ('bootargs_mode', '0x0'),
    ('sd_det_mode', '0x0'), ('root_name', 'ROOTFS'), ('kernel_name', 'KERNEL'),
    ('env_name', 'ENV'), ('dtb_name', 'DTB'), ('uboot_name', 'UBOOT'), ('parttab_type', 'AK'),
    ('setgpio', '0'), ('envup_flags', '1'), ('lcdloadaddr', '0x82600000'),
    ('env_version', '1.1.00'), ('env_platform', 'anycloud_ak37d_nor_60d'),
]

def main():
    out = sys.argv[1] if len(sys.argv) > 1 else 'env_v4.img'
    env = build(VARS)
    open(out, 'wb').write(env)
    crc = struct.unpack('<I', env[:4])[0]
    d = env[4:]
    assert crc == (zlib.crc32(d) & 0xFFFFFFFF), 'crc mismatch'
    # ---- 布局铁证(承接 v4 分区) ----
    assert b'root=/dev/mtdblock4' in d
    assert b'464K(UBOOT)' in d
    assert b'300K(LOGO)' in d and b'5M(APP),300K(LOGO)' in d
    # ---- boot_normal 修复自检(2026-09-18):防止误回退到超长单行宏 ----
    bootargs = dict(VARS)['bootargs']
    # 完整 bootargs 必须自带 mtdparts/mem/memsize(boot_normal 已不再 env set 现拼)
    for need in ('mtdparts=spi0.0:464K(UBOOT)', 'mem=64M', 'memsize=64M'):
        assert need in bootargs, f'bootargs 缺 {need}(boot_normal 不再现拼,必须静态完整)'
    # boot_normal 不得含 ';env set bootargs'(超长启动挂死根因)
    bn = dict(VARS)['boot_normal']
    assert 'env set bootargs' not in bn and bn.startswith('run read_dtb'), \
        f'boot_normal 回退成超长宏了: {bn!r}'
    assert len(bn) == len('run read_dtb; run read_kernel; bootm ${loadaddr} - ${fdtcontroladdr}')
    print(f'env_v4.img -> {out} ({len(env)} B) crc={crc:#x} [OK]')

if __name__ == '__main__':
    main()