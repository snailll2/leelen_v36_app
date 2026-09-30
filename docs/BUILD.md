# BUILD — 工具链 / WSL / 交叉编译全流程

## 1. 环境构成

| 组件 | 说明 | 来源 |
|---|---|---|
| WSL(Ubuntu 16/18 系) | 构建宿主(除 Windows 串口工具外几乎全部在此跑) | 微软商店 |
| 交叉工具链 | `arm-anykav500-linux-uclibcgnueabi-gcc 4.9.4`(AnyCloud B 工具链) | AnyCloud SDK `/SDK/toolchain/` |
| AnyCloud SDK | `AnyCloud37E_SDK_V1.08`(含 rootfs/image/os/bsp) | 安凯(随板分发) |
| tftpd64(或任意 TFTP 服务器) | 烧录/内存启动时的文件服务,根目录= 仓库 `imaging/output/` | tftpd32 官网 |

> 注意 Linux 侧路径与 Windows 侧路径等价:`/mnt/d/200-Person/leelen_v36` == `D:\200-Person\leelen_v36`。
> 构建一律在 **WSL 内执行**(NTFS 上 mksquashfs 会把符号链接展平,导致 uClibc 动态 app
> 报 "not found",必须用 ext4 工作区,即 WSL `/tmp`)。

### 1.1 SDK / BSP 前置放置(许可受限,不入库)

AnyCloud SDK 与 BSP 属安凯**闭源、随开发板分发**(见 NOTICE),**不随本仓库发布**。
它们是构建的**前置依赖**;仓库根 `env.sh`(WSL/Linux 视角)与 `env.py`(Windows 视角)
统一映射它们在【外部工作区】的位置,默认指向本机原始工作区。**搬机器三步:**

1. 从安凯取得工具链 + `AnyCloud37E_SDK_V1.08`(= BSP),按 §2 布局放进新工作区;
2. 指定工作区根(WSL: `export INTERCOM_WS=/mnt/d/<新路径>/leelen_v36`;
   Windows: `set INTERCOM_WS=D:\<新路径>\leelen_v36`);
   个别脚本(如 `app/build_arm.sh`)只认工具链,另支持 `INTERCOM_TC` 覆盖;
3. `cd app && wsl bash build_arm.sh` 编译通过即 OK。

| 能力 | 所需 SDK / BSP 件 | 被谁用 |
|---|---|---|
| 仅编译应用 | 交叉工具链(4.9.4) | `app/build_arm.sh` |
| 打 v1 RAM 三件套 / v2 整片 | SDK `rootfs/`(initramfs 瘦身、mksquashfs)、`os/`(dtc)、`image/`(模板) | `make_release.sh`、`sdk_patch/*` |
| **rootfs 产品化**(首次构建自动执行) | SDK `rootfs/` 工作树 + 仓库 `imaging/sdk_patch/rootfs_overlay/` | `make_release.sh` step0、`apply_rootfs_patch.sh` |
| 重建内核 / atbm6032.ko | SDK `os/`(kernel 4.4.192 源码) | 手动(见 §6) |
| 分区烧录 | 无需 SDK(host python 直驱串口) | `burn_parts_v4.py` |

## 2. 工作区布局(与 imaging/README 一致)

外部工作区(env.sh 的 `WS`)只放 SDK/BSP/工具链:**构建链自包含,不再用 WS/tftpboot**。

```
<工作区根>/                          ← INTERCOM_WS(只这两样 + app 产物)
├── anycloud_bsp/ak-linux-sdk-main/AnyCloud37E_SDK_V1.08/   ← SDK
├── SDK/toolchain/...                 ← 交叉工具链
└── SDK_unpacked/ak37e_lvgl8-main/    ← app 编译产物(本仓库 app/)

<本仓库>/imaging/                     ← 构建链自包含
├── inputs/                           ← 黄金输入:u-boot.bin / uImage / uImage.initrd /
│                                        data.jffs2 / _fwenv/ / mtdw.c(随仓库走)
└── output/                           ← 构建产物 + TFTP 根(tftpd64 指这里)
```

## 3. 编译应用(单独编译)

```bash
# 在仓库 app/ 目录(自定位;工具链默认取 env.sh 的 TC,可用 INTERCOM_TC 覆盖)
wsl bash build_arm.sh
# 等价手撸(先 source 仓库根 env.sh 取 TC):
wsl bash -c '
source ../env.sh
export PATH="$TC/bin:$PATH"
cd ../app               # 本仓库 app/ 即源码
cmake -B build          # 首次
cmake --build build -j4
ls -la build/leelen_intercom
'
```

产出 `build/leelen_intercom`(ELF,动态链接 uClibc)。编译宏:
- `-DIC_PLATFORM_AK`:走真实 Anyka 音视频后端(默认开)。
- `lv_conf.h`:`LV_COLOR_DEPTH` 32;**`LV_FONT_FMT_TXT_LARGE` 已开**(GB2312 全集字库依赖);
  `LV_USE_PNG` 相关注意 `ic_web` 投屏 lodepng 解耦(见 WEB_CONSOLE.md)。

## 4. 产出部署包(整链)

见 [`imaging/README.md`](../imaging/README.md)。要点:

```bash
# Windows Git Bash → WSL
cd imaging
MSYS_NO_PATHCONV=1 wsl bash make_release.sh

# macOS:主机工具(mksquashfs / mkfs.jffs2 / strip / stat)经 imaging/hosttools/
# 透明重定向(见 imaging/README.md「hosttools 层」);宿主镜像先构建一次:
#   docker build -t s1e-hosttools:latest ~/.cache/s1e-hosttools
INTERCOM_WS="$PWD/sdk" bash imaging/make_release.sh
```

`make_release.sh` 内部:
0. **rootfs 产品化 overlay**:`sdk_patch/apply_rootfs_patch.sh` 幂等铺 rc.local /
   wifi_driver.sh / wpa_supplicant.conf / lib modules / 运维工具 —— 干净 SDK 一步产品化,
   首次覆盖前原厂备份进 `$ROOTFS/rootfs/.product_backup/`(可 `-n` 干跑 / `-c` 校验);
1. app 拷进 SDK rootfs(`/usr/bin/leelen_intercom`)+ 同步 fw_printenv/fw_setenv;
2. `mk_initramfs_mini.sh` → `initramfs_mini.cpio.gz`(v1);
3. `_mk_wifi_dtb.sh` → `dtb.initrd4`(v1,initrd 尺寸随 cpio 实际值);
4. mksquashfs → `root.sqsh4` / `usr.sqsh4.new`;mkfs.jffs2 → `config.jffs2`(v2);
5. `patch_initrd.py` 清零 → `dtb_flash_wifi.dtb`(v2,无 initramfs);
6. `gen_env_v4.py` → `env_v4.img`(v2,新布局 env);
7. `assemble_v4.py` 拼 16MB 整片 + 逐区自检。

### 幂等构建(2026-09-23)

`make_release.sh` 连跑两次产出**逐字节相同**(整片 md5 不变),因此 README 里的 md5 可当校验
基线。为此做了:mtime 钉死(`pin_mtimes` + `mksquashfs -mkfs-time/-all-time` + `mkfs.jffs2 --faketime`)、
`gzip -n`、`cpio_norm.py`(清 newc 的 inode/设备号)、以及**把 `.product_backup` 排除出镜像**
(它是 `apply_rootfs_patch.sh` 的原厂备份 + 每次重写的 APPLY.log,812K,曾让每次构建 md5 都变)。

两条容量上限也要记住(详见 [`imaging/README.md`](../imaging/README.md)):
v1 initrd 窗口只有 8MB(`0x82800000`–`0x83000000`,紧邻 CMA),主题素材只进 v2 的 `data.jffs2`;
ROOTFS 分区 2MB,root.sqsh4 打包时砍掉 `/lib/modules`(模块都走 `/usr/modules`)。

## 5. 常见问题

| 现象 | 处置 |
|---|---|
| 进 u-boot:`dtb_size` 截断(DTB 被裁 192B)→ bootm/内核 panic | 确保 env `dtb_size=0xf901`(DTB 实际 FDT 低于 `0x10000` 时勿用 `0x10000`) |
| 动态 app 报 `not found` | root.sqsh4 内缺 `lib/ld-uClibc.so.0`/`libc.so.0` 符号链接 → 用 `build_sqsh.sh/repack_root.sh` 重打 |
| RAM boot 解包截断:`initrd-end` 大于实际 cpio | 必须用 `patch_initrd.py` 把 `/chosen/linux,initrd-end` REPLACE 成 `0x82800000 + cpio 尺寸`(勿用 ADD,会双份) |
| `insmod ak_ion.ko` 卡死(RAM boot) | `timeout 6 insmod ... || true` 兜底(模块 Live 但 insmod 不返回是平台怪癖) |
| 串口 COM 被占 | 关闭 MobaXterm/串口工具会话;`mode COM3` 看占用 |

## 6. 可选:内核 / 驱动重建

- 内核:AnyCloud SDK `os/` 目录提供构建流程,产出 `uImage`(2MB,mmu,载入 `KERNEL` 分区)。
- **WiFi 不稳的一半是软件问题(2026-09-23 实测并固化)**:内核把 ak_pcm/ADC 的 printk 与
  atbm 驱动日志(`atbm_printk_mask` 默认 74031=全开)猛灌 **115200 串口控制台**;printk
  走慢速控制台是同步持锁写,会拖慢 WiFi 驱动的时间敏感路径。同一链路实测:
  洪水全开 = 5.8% 丢包 / max 3.1s,关掉 = **2.5% / max 0.84s**(更早的最坏样本是 33% / 4.3s)。
  固化 = 产品化 `rc.local` 里两行:`echo 1 > /proc/sys/kernel/printk`(前部)与
  `echo 0 > /sys/module/atbm6032/parameters/atbm_printk_mask`(insmod atbm 之后)。
  剩下的 ~2.5% 丢包是射频层面(RSSI 实测 -67 dBm、2.4G ch1、省电 on 且 iwconfig 改不动),
  靠天线/位置/AP 信道改善,软件已到极限。
- Wi-Fi 驱动 `atbm6032.ko`:源码在 SDK kernel 对应目录;本项目曾重建 64K RX 缓冲 +
  长度纠正补丁版(真机扫描吞大帧问题),构建基础设施见 Kbuild prepare/scripts 的
  Module.symvers 校验流程(参考仓库 issue)。