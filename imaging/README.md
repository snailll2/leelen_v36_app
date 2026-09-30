# imaging/ — 固件构建 / 分区烧录工具链

把设备应用源码(`app/`)与 AnyCloud37E SDK / u-boot / 空分区数据组合成**两个版本的部署物**:

| 版本 | 产物 | 用途 |
|---|---|---|
| **v1 RAM boot** | `output/uImage.initrd` + `output/initramfs_mini.cpio.gz` + `output/dtb.initrd4` | 内存启动,零写 flash,日常迭代最快 |
| **v2/v4 整片 flash** | `output/B_full_16MB_v4.bin` | 8 分区新布局,生产烧录(整片) |

分区布局(NEW layout,mtdparts):`UBOOT 464K@0x0 | ENV 4K@0x74000 | DTB 64K@0x75000 | KERNEL 2M@0x85000 | ROOTFS 2M@0x285000 | CONFIG 300K@0x485000(jffs2) | APP 5M@0x4D0000 | DATA 6.2M@0x9D0000(jffs2)`

## 自包含布局(核心)

构建链采用**发布树自包含**:黄金输入与产物都在仓库 `imaging/` 内,
**不依赖外部工作区的 `tftpboot/`**。

```
imaging/
├── inputs/             ← 黄金输入(随仓库走,只读):
│   ├── u-boot.bin          UBOOT 分区源
│   ├── uImage              KERNEL 分区源(flash 内核)
│   ├── uImage.initrd       v1 RAM boot 内核
│   ├── data.jffs2          空 DATA 分区(484B)
│   ├── _fwenv/             build_fwenv.sh 交付(fw_printenv/fw_setenv)
│   └── mtdw.c              build_mtdw.sh 源码(应急 NOR 烧录器)
└── output/             ← 构建产物 + TFTP 根(全可再生成,不入库):
    ├── uImage.initrd / initramfs_mini.cpio.gz / dtb.initrd4   ← v1 三件套
    ├── dtb_flash_wifi.dtb / env_v4.img / B_full_16MB_v4.bin   ← v2/v4
    └── _imgwork/slices/     ← split_v4 / burn_parts 的切片与 manifest
```

外部工作区(`INTERCOM_WS`,默认 `/mnt/d/200-Person/leelen_v36`)只提供
**AnyCloud SDK / 交叉工具链 / app 编译产物** —— 见 `env.sh`。烧录时的
tftpd64 根目录应指向 `imaging/output/`。

> **搬家/改路径**:工作区路径统一在 `env.sh` / `env.py` 单点(macOS/Linux/Win
> 各自形式);仓库内路径全部相对自身,无需 relocate。换机器只需
> `export INTERCOM_WS=...`(或改 env.sh 一行)。

## macOS 上跑 make_release(hosttools 层)

SDK 自带的主机工具(mksquashfs / mkfs.jffs2 / `*-strip`)是 x86-64 或 i386 的
Linux ELF,macOS 直接跑会 `exec format error`;`stat` 也是 BSD 语法(`-f %z` 而非
`-c %s`)。`imaging/hosttools/` 是**同名透明包装**,`make_release.sh` 把它放在
`PATH` 最前,脚本正文不用改:

| 包装 | 真身 | macOS 上怎么办 |
|---|---|---|
| `mksquashfs` | SDK `rootfs/mksquashfs`(x86-64 ELF) | `_in_docker.sh` → Docker |
| `mkfs.jffs2` | 上游 mtd-utils 2.1.2(x86-64) | 宿主镜像内(SDK 那份是 i386;镜像补 32 位运行库要的 security 源已 404) |
| `arm-anykav500-…-strip` | 仓库自带工具链的 strip | `_in_docker.sh` → Docker |
| `stat` | BSD `stat` | `-c %s`/`-c %Y` 译成 `-f %z`/`-f %m` |
| `unsquashfs` | 宿主镜像 squashfs-tools | 校验 squashfs 内容用 |

- 运行器 `hosttools/_in_docker.sh`:容器内路径与宿主一致,按参数自动推导 `-v`
  挂载点(`/tmp` 恒挂),相对路径先转绝对。**Linux 宿主机上包装内部直接 exec 原生
  工具**(WSL/CI 零开销)。
- 宿主镜像一次构建:`docker build -t s1e-hosttools:latest ~/.cache/s1e-hosttools`
  (Dockerfile 已在该目录:base = `s1e-bullseye-cmake` + mtd-utils + squashfs-tools)。
- 用法:`INTERCOM_WS="$PWD/sdk" bash imaging/make_release.sh`。

## 两条硬容量约束(改产物前先看这里)

| 约束 | 数值 | 症状 | 处置 |
|---|---|---|---|
| v1 initrd 窗口 | `0x82800000`–`0x83000000`(**8MB**,紧邻 CMA) | `_mk_wifi_dtb.sh` 步骤 3 报 `initrd-end 撞 CMA!` | 主题素材**不进** rootfs 树(只进 v2 的 `data.jffs2`);cpio 现 ~7.7MB |
| v2 ROOTFS 分区 | `0x200000`(**2MB**) | `assemble_v4.py` 报 `[OVERFLOW] ROOTFS` | root.sqsh4 里砍 `/lib/modules`(mdev 热插拔冗余树 2.8M;模块一律走 `/usr/modules` + rc.local 显式 insmod,从不 modprobe 按名)。现 1.32MB |

> 两个 squashfs 都是 `-comp xz` / 128K 块,与设备正在挂载的 `usr.sqsh4.new` 同款
> (内核 xz squashfs 已实证可用)。

## 脚本一览

### 入口(通常只用这一个)

| 脚本 | 作用 |
|---|---|
| `make_release.sh` | **一键双版本**:v1 RAM boot 三件套 + v2 flash 整片。内部顺次做:**应用 rootfs 产品化 overlay(干净 SDK 也能一条命令产品化)** → 同步 app 进 rootfs → 打 initramfs → 生成 dtb.initrd4 → 打 root.sqsh4 / usr.sqsh4.new / config.jffs2 → 生成 env_v4.img → `assemble_v4.py` 组装 16MB 整片并逐区自检 |

### 单分区重建(改了某分区再局部重打,不必走全链)

| 脚本 | 重建的分区 |
|---|---|
| `build_sqsh.sh` | ROOTFS `root.sqsh4`(含 uClibc 符号链接修复:ld-uClibc.so.0 / libc.so.0) |
| `build_cfg.sh` | CONFIG `config.jffs2`(app.sh + wpa_supplicant.conf) |
| `build_fwenv.sh` | 交叉编译 u-boot env 工具 `fw_printenv/fw_setenv`(0xff-padding 兼容补丁) |
| `build_mtdw.sh` | 交叉编译 NOR 写入器 `mtdw`(u-boot 死去时的急救通道) |
| `repack_root.sh` | 只重打 root.sqsh4(复用 build_sqsh 的同款流程) |
| `rebuild_usr_only.sh` | 只重打 usr.sqsh4.new(不动 ROOTFS) |

### 组装 / 分区 / 烧录

| 脚本 | 作用 |
|---|---|
| `assemble_v4.py` | 按分区布局把源组件拼成 16MB 整片 + 逐区自检(magic/CRC) `assemble_v4.py <stage=output> <sdk> <out.bin>` |
| `split_v4.py` | 逆向拆成 8 个分区切片 + manifest(与 assemble 同源,保证逐字节一致) |
| `burn_parts_v4.py` | **串口分区烧录器**(u-boot tftp),默认只烧 DTB/KERNEL/ROOTFS/CONFIG/APP/LOGO/DATA,**默认跳过 UBOOT/ENV 生死区**;`--parts DTB APP` 只烧指定区;`--dry` 预览(会打印解析出的串口/宿主 IP)。串口与网络三项按 `--port/--baud/--ser-ip/--host` > 环境变量(`INTERCOM_SERIAL`/`INTERCOM_UBOOT_IP`/`INTERCOM_TFTP_HOST`)> 默认值(COM3/.199/.220,均为 Windows+tftpd64 习惯);macOS 上 `--port` 自动探测 USB 串口,`--host auto` 按到板子的路由自动取宿主 IP;`--serve` = **用脚本自带的极简 TFTP**(`imaging/tftp_min.py`,支持 u-boot 的 blksize/tsize 协商),不依赖系统 tftpd —— u-boot 固定请求 69 端口,所以 `--serve` 要 `sudo` |
| `gen_env_v4.py` | 生成 NEW 布局 u-boot env 镜像(CRC=zlib,4K) `gen_env_v4.py <out.img>` |
| `boot_v4.py` | 串口 RAM boot 编排(自动停在 u-boot → tftp 三件套 → bootm),不写 flash |
| `flash_ram_boot.sh` | RAM 内存启动一键刷写(全自动,WSL 编译 + tftp 载入 bootm,零 flash 写) |

### SDK 侧工作树补丁(`sdk_patch/`)

**rootfs 产品化 overlay**:把工程对 SDK rootfs 的产品化修改打包成权威文件,
`make_release.sh` 步骤 0 自动应用,干净 SDK 无需手工重做。

| 条目 | 作用 |
|---|---|
| `sdk_patch/apply_rootfs_patch.sh` | 幂等应用 overlay(有 `-n` 干跑 / `-c` 校验 / `-r` 报告);首次覆盖前把原厂文件备份进 SDK `rootfs/.product_backup/` |
| `sdk_patch/rootfs_overlay/` | 权威产品文件:`etc/init.d/rc.local`(GT911 自愈/wifi 驱动加载/app 自启/背光恢复)、`usr/sbin/wifi_driver.sh`、`etc/config/wpa_supplicant.conf`(工厂测试热点)、`lib/modules/`(USB+WiFi+PPP+NFS 模块集)、`usr/bin/{rz,sz,lrz,lsz,iperf,hexmov,tree}` |
| `sdk_patch/mk_initramfs_mini.sh` | 瘦身 rootfs → initramfs_mini.cpio.gz(内嵌最新 app) |
| `sdk_patch/_mk_wifi_dtb.sh` | 基板 dtb → dtb.initrd4(usb_wifi/mmc 禁用/pwm0/ION 4M/initrd 尺寸) |
| `sdk_patch/patch_initrd.py` | 改写 /chosen 的 linux,initrd-start/end(flash 版清零) |

### 校验 / 诊断

| 脚本 | 作用 |
|---|---|
| `verify_packs.sh` | 解包 root/usr squashfs 核对关键文件(md5、demo 残留数) |
| `verify_root.sh` | 校验 root.sqsh4 内容(优先真解包,失败退 xz 块扫描) |
| `diag_dtb_step.sh` | 诊断 step3 `decompile-fail`:逐个打印 dtc/基板 dtb/cpio 依赖的在位状态 + 实测反编译(搬机后先用它) |

> **脚本唯一源约定**:`make_release.sh` 全部只调用 `sdk_patch/` 下发布树版本(`_mk_wifi_dtb.sh` /
> `mk_initramfs_mini.sh` / `patch_initrd.py` / `patch_sizes.py`),**不使用 SDK 侧副本**。
> SDK 侧旧副本(硬编码旧路径、无依赖预检)是跨机器失败的首要来源,请勿从 SDK 侧直接运行。

## 路径解析(单点)

| 入口 | 路径来源 |
|---|---|
| env.sh / env.py | **工作区唯一单点**:`WS/SDK/ROOTFS/IMG/APP_SRC/TC` + 自包含 `IC_INPUTS` / `IC_OUT`(仓库内,不依赖 WS) |
| make_release.sh / flash_ram_boot.sh / build_*.sh | `source ../env.sh`;输入=`IC_INPUTS`,产物=`IC_OUT`(旧 `tftpboot` 不再引用) |
| split_v4.py / burn_parts_v4.py / assemble_v4.py / gen_env_v4.py | `from env import ...`(env.py)或纯 argv;`INTERCOM_WS / TFTP_ROOT / SDK_DIR` 可覆盖 |
| relocate.sh | 只改 env.sh/env.py 里的 `WS` 缺省值(其余脚本已全部走 env);换机器若不想用 `INTERCOM_WS` 环境变量,用它一次到位 |

## 烧录顺位建议

1. 新板/救砖:整片 `B_full_16MB_v4.bin`(u-boot `sf erase 0 1000000; sf update`),或分区烧 `burn_parts_v4.py`。
2. 开发期:改 app → `flash_ram_boot.sh`(RAM boot)秒级验证。
3. 验收 OK→ `make_release.sh` 出 v4 整片 → `split_v4.py` 出切片 → `burn_parts_v4.py --parts DTB KERNEL ROOTFS CONFIG APP DATA` 逐个烧录+回读校验。

## 当前固化产物(2026-09-23,可直接烧)

make_release 已做成**幂等**:连跑两次产出逐字节相同(md5 见下),所以这些值可当校验基线。
做法=mtime 钉死(`pin_mtimes` + `mksquashfs -mkfs-time/-all-time` + `mkfs.jffs2 --faketime`)
+ `gzip -n` + `cpio_norm.py` 清零 inode + **排除 `.product_backup`**(apply_rootfs_patch 的
备份/日志脚手架,每次运行都重写 APPLY.log,曾让每次构建 md5 都变,还白占 812K)。

| 产物 | 大小 | md5 | 说明 |
|---|---|---|---|
| `output/B_full_16MB_v4.bin` | 16,777,216 | `c0f7fa0dd45e6a55877d6ea38049d0a3` | **整片 16MB**(8 分区,逐区自检 + 切片交叉核对全过) |
| `output/usr.sqsh4.new` | 4,481,024 | `b21daeda8a9ccccac1753c4eb08b5c8b` | APP 分区(mtd6):33 模块 + 30 库 + strip 后新 app(`codec=3` H264-only 单条 INVITE + **停止路径不再挂死 web**:阻塞 vdec 调用移出会话锁 + 有界 join) |
| `output/root.sqsh4` | 1,056,768 | `ea6cbd65bbbfc947db42ab3eb93d746d` | ROOTFS 分区(mtd4):已去 /lib/modules;rc.local 含控制台/驱动日志降噪(WiFi 稳定性,见 BUILD.md) |
| `output/dtb_flash_wifi.dtb` | 63,746 | `dfcef4e4800911d50274209b55a62f9e` | DTB 分区(ION 20MB、**已撤销我们的 `no-map`**,见 `_mk_wifi_dtb.sh` 2.5 注释:no-map 导致 ION 无 struct page → 复现器确定性 panic) |
| `output/data.jffs2` | 1,123,676 | `9d3185cd6f82040ac75a2b4b1befc027` | DATA 分区(含主题素材) |
| `output/config.jffs2` | 1,224 | `7e196fd005ef4dbab51135d36fa079e4` | CONFIG 分区(app.sh + wpa_supplicant.conf) |
| `output/initramfs_mini.cpio.gz` | 7,678,594 | `9537fcede80b4fd8029ffe0c1ee6add1` | v1 RAM boot(主题与 .product_backup 不在内) |
| `output/dtb.initrd4` | 63,746 | `cec9dd797bd2bcee587fd60e2ab5ae83` | v1 RAM boot(initrd-end 随 cpio 尺寸) |
| `output/env_v4.img` | 4,096 | `c57441e8b54e2c5a678bdc3ae597a761` | ENV 分区(NEW 布局 + root=/dev/mtdblock4) |
| `output/uImage.initrd` | 1,633,008 | `5b50ecc249a54f9a7229306be1687ed7` | v1 RAM boot 内核(黄金输入,不变) |

烧法(任选):
- 单区持久更新 app:`bash imaging/flash_usr.sh`(web `/api/exec` + nc + mtdw 直刷 mtd6;
  期望 md5 取自本地文件,三次对不上即中止,不会把截断的镜像烧进去)。
- 分区烧:`python3 imaging/burn_parts_v4.py [--parts DTB APP …]`(串口 + u-boot tftp,默认跳过 UBOOT/ENV)。
  macOS 上:`python3 imaging/burn_parts_v4.py --dry --host auto` 先看计划(串口自动探测,宿主 IP 自动取),
  确认无误再去掉 `--dry`;板子须停在 u-boot 提示符。宿主 tftp 二选一:
  ① `--serve`(自带服务,根目录自动 = `imaging/output`,需 sudo);② 自己起 tftp,根目录指向 `imaging/output`。
- 整片:`sf erase 0 1000000; sf update ${loadaddr} 0 ${filesize}`(tftp 根 = `imaging/output/`)。
- 自查:`bash imaging/verify_root.sh`(root.sqsh4 关键项:uClibc 软链在、无 /lib/modules、无 /usr、/data 空)。

## 只剩串口时的传输通道(2026-09-24 实测,留档;工具已移出版本库,本地留档可再用)

1. **首选:设备 `lrz --ymodem` + YMODEM 发送器**:实测 113KB/12s(≈9.5KB/s),md5 可逐字节校验。
   注意设备那版 lrzsz 的 YMODEM 只有**长选项** `--ymodem`(`-Y` 会报 invalid option);lrz 落盘后要 `chmod +x`。
2. 备选:base64 分块 + 逐块校验的串口直灌。**踩坑(务必避开)**:
   * 设备 tty 输入队列 4096B —— 一次猛灌会静默丢字符;必须分片 + 节奏。
   * `stty raw` 下 Ctrl-D **不是 EOF**,`cat > file` 会把 shell 永久卡住(只能断电)。
   * heredoc 的"头行 → 体"之间也会丢字符(实测丢 8B)。
3. u-boot 路线:本板 u-boot **零等待 autoboot**,`bootdelay` 未定义且不吃 fw_setenv 设的值 → 抓不到提示符;
   除非改 env 的 bootcmd/bootdelay 并重烧 ENV,否则优先用 Linux 侧 lrzsz。
