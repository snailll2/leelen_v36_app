# LEELEN 室内机对讲固件(AK37E)

基于 **安凯 AK3760E (AnyCloud37E)** 平台的室内对讲机应用固件,可与**立林(LEELEN)门口机/管理机
私有协议互通**:号码寻址、监视取流、双向对讲、开门解锁、被叫来电。屏端是 LVGL v8.2 界面,
同时内置 Web 控制台与 Home Assistant 联动。

- **互通协议参考**:[`docs/VENDOR_INTERCOM_PROTOCOL.md`](docs/VENDOR_INTERCOM_PROTOCOL.md)
  (端口/报文布局/命令码/会话时序,配套可编译实现 `app/intercom/ic_sdp*.c` 与调试器 `imaging/door_sim.py`)
- **架构与模块**: [`docs/ARCHITECTURE.md`](docs/ARCHITECTURE.md) · 构建
  [`docs/BUILD.md`](docs/BUILD.md) · 烧录 [`docs/FLASH.md`](docs/FLASH.md) · 平台
  [`docs/PLATFORM.md`](docs/PLATFORM.md) · Web 控制台 [`docs/WEB_CONSOLE.md`](docs/WEB_CONSOLE.md)

## 特性

- **立林协议互通**:5B 号码编码 → 6789 明文/C5C6 组发现 → 27B 头+AES-128-ECB+LRC 私有信令
  (命令码 0x01 呼叫/0x02 监视/0x10 应答/0x14 挂断/0x16 解锁);监视 JPEG/H.264 拉流、
  双向 PCMA 对讲、被叫来电(振铃+接听+挂断),真机实测闭环。
- **屏端交互**(LVGL v8.2):主页卡片、6-Tab 设置、对讲/门禁监控页(监视画面+解锁/挂断)、
  来电与呼叫记录、锁屏/息屏;完整 GB2312 字库预烘焙。
- **Web 控制台**:设备内置 HTTP(8080),MJPEG 实时流(`multipart/x-mixed-replace` 长连接)、
  门禁列表管理+弹窗解锁/对讲、HA 实体浏览/控制/绑卡、Wi-Fi/有线设置、系统监测。
- **Home Assistant 联动**:实体全量自动发现(池 ≥1536)、搜索/控制/绑卡、卡片状态实时联动。
- **音视频栈**:H.264 硬编/RTSP、硬件 JPEG 抓拍、AEC 双工对讲;屏端解码默认走
  JPEG 软解安全路径(该 BSP 的硬解组合不稳,详见 PLATFORM.md)。
- **部署形态**:APP 分区(mtd6)在线烧写热更新 + 出厂整片镜像;RAM 内存启动(开发期,零写 flash)。

## 目录结构

```
.
├── README.md / NOTICE / .gitignore
├── env.sh / env.py               ← 路径单点映射(工具链回落仓库自带;INTERCOM_WS 覆盖 SDK 树位置)
│
├── app/                          ★ 设备应用源码(ARM 侧)
│   ├── build_arm.sh              ← WSL 原生编译(备用;主路径走 imaging 的 Docker 编译)
│   ├── lv_conf.h / lv_port_disp.c / lv_port_indev.c   ← LVGL 显示/触控桥
│   ├── main.c                    ← 入口 + 崩溃探针(SIGSEGV→串口回溯)
│   ├── ak37e/                    ← Anyka 平台封装(ai/ao/vo/vdec)+ 闭源静态库 lib/
│   ├── lvgl/                     ← 内嵌 LVGL v8.2(+cjk 字库)
│   └── intercom/                 ★ 应用主体(~40 模块,见 docs/ARCHITECTURE.md)
│       ├── ic_main.c / ic_ui.c / ic_home.c / ic_settings.c     ← 主线程/UI/主页/设置
│       ├── ic_sdp*.c ic_aes.c ic_addr.c                         ← 立林协议栈(信令/加密/发现)
│       ├── ic_sdp_client.c / ic_sdp_server.c / ic_monitor.c    ← 主叫/被叫/监视会话
│       ├── ic_web.c web/index.html                              ← Web 控制台(改 HTML 后跑
│       │                                                          s1e_web/gen_ic_web_index.py)
│       ├── ic_entity.c ic_cards.c ic_theme.c                    ← HA 实体/卡片/主题
│       └── ic_wifi.c ic_eth.c ...                               ← 网络/媒体/记录等
│
├── imaging/                      ★ 固件构建/烧录/部署工具链(Host 侧)
│   ├── release.sh                ← 一键发布:升版本号→Docker 交叉编译→出厂镜像
│   ├── build_app_docker.sh       ← Docker 交叉编译 app(工具链在 inputs/toolchain,不入库)
│   ├── make_release.sh           ← 出厂镜像(usr.sqsh4 + 整片 16MB,幂等可复现)
│   ├── flash_usr.sh / flash_rootfs.sh   ← APP/ROOTFS 分区烧写(FTP+md5 门+VERIFY OK)
│   ├── deploy_app_tmp.sh         ← /tmp 热部署(重启回滚,调试用)
│   ├── dev_powercycle.sh         ← HA 开关远程断电重启
│   ├── burn_parts_v4.py          ← u-boot 串口分区烧录(--serve 自带 TFTP)
│   ├── flash_ram_boot.sh + boot_v4.py   ← RAM 内存启动(开发期)
│   ├── door_sim.py sdp_*.py      ← 立林协议互通调试器(门口机模拟/解码/探针)
│   ├── inputs/                   ← 黄金输入(随仓库走):u-boot/uImage/usr_base.sqsh4 等
│   ├── sdk_patch/                ← SDK 产品化 overlay(rc.local/wpa/模块,幂等铺进干净 SDK)
│   └── captures/ devctl.py icdev.py serial_sh.py        ← 设备通道(telnet/串口/传输)
│
└── docs/
    ├── ARCHITECTURE.md   ← 模块划分/线程模型/数据流
    ├── BUILD.md          ← 工具链/SDK 准备 + 交叉编译全流程
    ├── FLASH.md          ← 分区布局 + 烧录矩阵 + 恢复
    ├── VENDOR_INTERCOM_PROTOCOL.md ← 立林互通协议(端口/报文/命令码/时序)
    ├── WEB_CONSOLE.md    ← Web 控制台生成管线 + /api 一览
    └── PLATFORM.md       ← 硬件平台 + SDK 依赖 + 许可边界
```

## 快速开始

```bash
# 0. 一次性准备(详见 docs/BUILD.md):
#    Docker;Anyka 工具链解到 imaging/inputs/toolchain/(闭源,不入库);
#    SDK 树放 ./sdk(env.sh 默认;export INTERCOM_WS 可指别处)
# 1. 编译 + 出厂镜像(自动升版本号;产物 imaging/output/usr.sqsh4.new + B_full_16MB_v4.bin)
bash imaging/release.sh
# 2. 烧写设备 APP 分区(持久;脚本自带传输 md5 门、VERIFY OK、回读复核)
bash imaging/flash_usr.sh <设备IP>
#    只改代码先在设备上试:/tmp 热部署用 imaging/deploy_app_tmp.sh(重启回滚)
```

版本号由 `imaging/VERSION` 管理(`release.sh` 每次发布自动 +1,写入 `ic_version.h`)。

## 平台与许可

- **SoC**:安凯 AK3760E,Linux 4.4.192,64MiB RAM,16MiB SPI NOR;触控 GT911;USB Wi-Fi ATBM6032。
- **工具链**:arm-anykav500-linux-uclibcgnueabi-gcc 4.9.4(x86-64 ELF,Mac 上经 Docker 运行)。
- **闭源边界**:AnyCloud SDK/Anyka 库(`app/ak37e/lib/*`)、交叉工具链、LVGL 主题素材等
  随板/第三方物料**不入库**;发布边界与第三方声明见 [`NOTICE`](NOTICE)。
- 本仓库应用源码供研究与设备互通参考;不包含立林平台凭据/现场网络数据(已脱敏)。

## 已知边界(详见 docs/PLATFORM.md)

- USB Wi-Fi(ATBM6032)掉链已修复:模块供电脚 `gpio77` 低有效,原脚本按高有效写等于一直断电;
  另有驱动 RX 大帧截断补丁(64K-RX 版已固化)。
- 屏端视频解码默认 **JPEG 软解**:该 BSP 的 VDEC 硬解组合(MJPEG/H.264)存在崩溃史,
  互通监视用 JPEG 路径真机验收稳定;H.264 硬解需 ION 预留区修正,结论见 PLATFORM.md。
- u-boot 零等待 autoboot,抓不到提示符;烧写走 Linux 侧通道(telnet/FTP/串口 lrz)。
