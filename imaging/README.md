# imaging/ — 固件构建 / 烧录 / 部署工具链

把设备应用源码(`app/`)与 AnyCloud37E SDK / u-boot / 空分区数据组合成部署物:

| 产物 | 用途 |
|---|---|
| `output/usr.sqsh4.new`(APP 分区) | **常规发布**:含最新 app,`flash_usr.sh` 在线刷 mtd6,重启生效 |
| `output/B_full_16MB_v4.bin`(整片 16MB) | 新板/救砖:8 分区整片,逐区自检 |
| `output/{uImage.initrd,initramfs_mini.cpio.gz,dtb.initrd4}` | RAM 内存启动(开发期,零写 flash) |

分区布局(NEW layout,mtdparts):`UBOOT 464K@0x0 | ENV 4K@0x74000 | DTB 64K@0x75000 | KERNEL 2M@0x85000 | ROOTFS 2M@0x285000 | CONFIG 300K@0x485000(jffs2) | APP 5M@0x4D0000 | DATA 6.2M@0x9D0000(jffs2)`

## 自包含布局(核心)

构建链**发布树自包含**:黄金输入与产物都在仓库 `imaging/` 内,不依赖外部 tftpboot/:

```
imaging/
├── inputs/             ← 黄金输入(随仓库走,只读):u-boot.bin / uImage /
│                         uImage.initrd / data.jffs2 / usr_base.sqsh4(厂方 /usr 基线) /
│                         _fwenv/ + mtdw.c;toolchain/(闭源工具链,不入库)
└── output/             ← 构建产物 + TFTP 根(全可再生成,不入库):
    ├── usr.sqsh4.new / root.sqsh4 / config.jffs2 / B_full_16MB_v4.bin
    ├── dtb_flash_wifi.dtb / env_v4.img
    └── _imgwork/slices/    ← split_v4 / burn_parts 的切片与 manifest
```

工作区单点在 `env.sh`:SDK 树默认 `./sdk`(`export INTERCOM_WS=...` 可指别处),
交叉工具链回落仓库 `imaging/inputs/toolchain/`。**通常一条命令出全链**:

```bash
bash imaging/release.sh        # 升版本号 → Docker 交叉编译 app → make_release 出厂镜像
```

## Docker 交叉编译(app)

Anyka GCC 4.9.4 是 x86-64 Linux ELF,Mac(arm64)不能原生跑;`build_app_docker.sh` 在
Docker 容器里完成交叉编译(容器路径与宿主一致,首次自动 cmake)。工具链放
`imaging/inputs/toolchain/`(gitignored)。产物 `app/build/leelen_intercom`。

## macOS 上的 make_release(hosttools 层)

SDK 自带主机工具(mksquashfs/strip 是 x86-64 ELF、mkfs.jffs2 是 i386、stat 是 GNU 语法),
`imaging/hosttools/` 用**同名透明包装**解决,`make_release.sh` 把它放在 PATH 最前,脚本正文不改:

| 包装 | 真身 | macOS 上怎么办 |
|---|---|---|
| `mksquashfs` / `strip` | SDK x86-64 ELF | `_in_docker.sh` → Docker |
| `mkfs.jffs2` | mtd-utils 2.1.2 | 宿主镜像内 |
| `stat` | BSD `stat` | `-c %s` 译成 `-f %z` |
| `unsquashfs` | 宿主镜像 squashfs-tools | 校验 squashfs 内容用 |

Linux 宿主机(WSL/CI)上包装内部直接 exec 原生工具,零开销。宿主镜像一次构建:
`docker build -t s1e-hosttools:latest ~/.cache/s1e-hosttools`。

## 两条硬容量约束(改产物前先看这里)

| 约束 | 数值 | 症状 | 处置 |
|---|---|---|---|
| v1 initrd 窗口 | `0x82800000`–`0x83000000`(**8MB**,紧邻 CMA) | `_mk_wifi_dtb.sh` 报 `initrd-end 撞 CMA!` | 主题素材**不进** rootfs 树(只进 v2 的 `data.jffs2`) |
| v2 ROOTFS 分区 | `0x200000`(**2MB**) | `assemble_v4.py` 报 `[OVERFLOW] ROOTFS` | root.sqsh4 不放 `/lib/modules`(模块走 `/usr/modules` + rc.local 显式 insmod) |

两个 squashfs 都是 `-comp xz` / 128K 块(内核 xz squashfs 已实证)。

## 脚本一览

### 入口(日常只用这一层)

| 脚本 | 作用 |
|---|---|
| `release.sh` | **一键发布**:升版本号(`VERSION`)→ `build_app_docker.sh` → `make_release.sh`;结束打印 app/镜像 md5 |
| `build_app_docker.sh` | Docker 交叉编译 app(见上节) |
| `make_release.sh` | 出厂镜像:rootfs 产品化 overlay → 打 root/usr/config squashfs/jffs2 → dtb/env → `assemble_v4.py` 组装整片并逐区自检。**幂等**:同输入连跑两次逐字节相同 |

### 单分区重建(局部重打,不走全链)

| 脚本 | 重建的分区 |
|---|---|
| `build_sqsh.sh` / `repack_root.sh` | ROOTFS `root.sqsh4`(含 uClibc 符号链接修复) |
| `rebuild_usr_only.sh` | APP `usr.sqsh4.new`(不动 ROOTFS) |
| `build_cfg.sh` | CONFIG `config.jffs2`(app.sh + wpa 配置) |
| `build_fwenv.sh` | u-boot env 工具 `fw_printenv/fw_setenv` |
| `build_mtdw.sh` | NOR 写入器 `mtdw`(u-boot 死去时的急救通道) |

### 组装 / 分区 / 烧录

| 脚本 | 作用 |
|---|---|
| `assemble_v4.py` / `split_v4.py` | 拼装/逆向拆 16MB 整片 + 逐区自检(同源保证逐字节一致) |
| `gen_env_v4.py` | 生成 NEW 布局 u-boot env 镜像 |
| `burn_parts_v4.py` | u-boot 串口分区烧录器;默认跳过 UBOOT/ENV 生死区;`--parts DTB APP` 选区;`--dry` 预览;`--serve` 自带极简 TFTP(`tftp_min.py`,blksize/tsize 协商,固定 69 端口故需 sudo);macOS 自动探测串口、`--host auto` 自动取宿主 IP |
| `boot_v4.py` / `flash_ram_boot.sh` | RAM 内存启动(串口停在 u-boot → tftp 三件套 → bootm,零 flash 写) |

### 部署 / 设备通道(运行中的设备)

| 脚本 | 作用 |
|---|---|
| `flash_usr.sh` | **APP 分区在线烧写**(主路径):FTP 传输 + md5 门 → `mtdw` 写 mtd6(须 VERIFY OK)→ 回读 md5 数值复核 → 重启(uptime 不回退时串口兜底强制重启);控制通道走 telnet(`devctl.py`) |
| `flash_rootfs.sh` | ROOTFS 分区烧写(含 wpa 工具的 root.sqsh4,先烧 mtd4 再验 WiFi 再刷 mtd6) |
| `deploy_app_tmp.sh` | /tmp 热部署(重启回滚,调试用;注意进程名是 `leelen_new`) |
| `deploy_theme.sh` | 主题素材部署 |
| `dev_powercycle.sh` | 经 HA 开关远程断电重启(令牌读 `~/.config/leelen/ha_token`) |
| `devctl.py` / `icdev.py` / `serial_sh.py` | telnet/串口控制通道 |
| `ftp_xfer.py` / `captures/tcpsend.py` / `captures/mtdw` | 设备文件传输与 NOR 写入器 |

### 立林协议互通调试

| 脚本 | 作用 |
|---|---|
| `door_sim.py` | Mac 门口机模拟器:呼叫/挂断/RTP 音频/报文解码(被叫全流程联调用) |
| `sdp_decode.py` / `sdp_vendor_probe.py` | 信令解码 / 原厂行为探针 |
| `sdp_port_probe.c` | 设备侧 freestanding 探针(复用 app 协议栈) |
| `setup_field_ip.sh` | 给 Mac 配现场网唯一 IP(默认占位网段,现场传参覆盖) |
| `nobind_dev.c` | LD_PRELOAD shim(测试时吞 SO_BINDTODEVICE;测完必须还原) |

协议本体见 [`../docs/VENDOR_INTERCOM_PROTOCOL.md`](../docs/VENDOR_INTERCOM_PROTOCOL.md)。

### SDK 侧工作树补丁(`sdk_patch/`)

`make_release.sh` 步骤 0 幂等应用,干净 SDK 无需手工重做:

| 条目 | 作用 |
|---|---|
| `apply_rootfs_patch.sh` | 幂等应用 overlay(`-n` 干跑/`-c` 校验);首次覆盖前备份原厂文件进 `rootfs/.product_backup/` |
| `rootfs_overlay/` | 权威产品文件:`rc.local`(GT911 自愈/驱动加载/app 自启)、`wifi_driver.sh`、`wpa_supplicant.conf.example`(**真实配置含 PSK 只留本地不入库**)、`lib/modules/`、`usr/bin/{rz,sz,...}` |
| `mk_initramfs_mini.sh` / `_mk_wifi_dtb.sh` / `patch_initrd.py` | initramfs 瘦身 / 基板 dtb → dtb.initrd4 / initrd 尺寸改写 |

> **唯一源约定**:make_release 只调用 `sdk_patch/` 下发布树版本,不用 SDK 侧旧副本。

### 校验

| 脚本 | 作用 |
|---|---|
| `verify_packs.sh` / `verify_root.sh` | 解包核对 squashfs 关键文件(md5/残留数) |

## 当前固化产物基线(1.0.110,2026-09-30 实测值)

`make_release` 幂等(mtime 钉死 + `gzip -n` + cpio inode 清零 + 排除 `.product_backup`),
同版本重跑 md5 不变,可当校验基线。**注意:`usr.sqsh4.new` 与整片随每次发布升版本而变**,
下表只对 1.0.110 有效;`initramfs_mini.cpio.gz`/`dtb.initrd4` 随 cpio 尺寸走,不当"没变"判据。

| 产物 | 大小 | md5 |
|---|---|---|
| `output/usr.sqsh4.new` | 4,837,376 | `be65f65f8ecd9a28b9d25d3eec53d7ae` |
| `output/root.sqsh4` | 1,474,560 | `bc0ac6dbe31347dddb16f9ac539ae09a` |
| `output/B_full_16MB_v4.bin` | 16,777,216 | `d7c0c0b6465f41086f41bd2261ea1c5a` |
| `output/dtb_flash_wifi.dtb` | 63,925 | `424196dab9160c992470d8bd7a2c56c1` |
| `output/data.jffs2` | 1,123,676 | `9d3185cd6f82040ac75a2b4b1befc027` |
| `output/config.jffs2` | 1,224 | `7e196fd005ef4dbab51135d36fa079e4` |

## 烧录顺位建议

1. **改 app 的日常迭代**:`bash imaging/release.sh` → `bash imaging/flash_usr.sh <设备IP>`(持久);
   快速试验用 `deploy_app_tmp.sh`(重启回滚)。
2. 新板/救砖:整片 `B_full_16MB_v4.bin`(u-boot `sf erase/update`),或 `burn_parts_v4.py` 分区烧
   (板子须停在 u-boot 提示符;先 `--dry --host auto` 看计划)。
3. 只动 ROOTFS(如 wpa/模块):`flash_rootfs.sh`(mtd4)→ 验 WiFi → 必要时再刷 mtd6。
4. 自查:`verify_root.sh` / `verify_packs.sh`。

## 只剩串口时的传输通道(2026-09-24 实测,留档;工具已移出版本库,本地留档可再用)

1. **首选:设备 `lrz --ymodem` + YMODEM 发送器**:实测 113KB/12s(≈9.5KB/s),md5 可逐字节校验。
   注意设备那版 lrzsz 的 YMODEM 只有**长选项** `--ymodem`(`-Y` 会报 invalid option);lrz 落盘后要 `chmod +x`。
2. 备选:base64 分块 + 逐块校验的串口直灌。**踩坑(务必避开)**:
   * 设备 tty 输入队列 4096B —— 一次猛灌会静默丢字符;必须分片 + 节奏。
   * `stty raw` 下 Ctrl-D **不是 EOF**,`cat > file` 会把 shell 永久卡住(只能断电)。
   * heredoc 的"头行 → 体"之间也会丢字符(实测丢 8B)。
3. u-boot 路线:本板 u-boot **零等待 autoboot**,`bootdelay` 未定义且不吃 fw_setenv 设的值 → 抓不到提示符;
   除非改 env 的 bootcmd/bootdelay 并重烧 ENV,否则优先用 Linux 侧 lrzsz。
