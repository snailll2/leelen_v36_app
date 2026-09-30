# S1E/AK37E Intercom (立林对讲机)

基于 **安凯 AK3760E (AnyCloud37E)** 平台的室内对讲机应用固件 —— LVGL v8.2 图形界面,
自带 Web 控制台(HTML/JS),支持 Home Assistant 实体发现与场景联动、RTSP/抓拍/对讲/呼叫记录、
Wi-Fi(USB ATBM6032)自联、双版本部署(内存启动 / Flash 整片)。

> 语义预告:`S1E` 是交互对象(某家用对讲面板),平台是 AK37E;本仓库是它的**应用层源码 + 构建/烧录工具链**。

## 特性

- **屏端交互**:LVGL v8.2,256 字深月应用:主页(卡片/子卡/状态栏/环境项)、6-Tab 设置、锁屏/息屏、来电与呼叫记录。
- **Web 控制台**:设备内置 HTTP 服务,浏览器访问即得完整后台 —— 投屏/触控转发、门禁记录、HA 实体浏览/控制、布局编排、Wi-Fi/有线设置、系统监测。
- **Home Assistant 联动**:实体全量自动发现(pool ≥1536 实体)、任意实体搜索/控制/绑卡、卡片状态实时联动。
- **音视频栈**:H.264 编码/RTSP、双工对讲(AEC)、硬件抓拍(整帧 JPEG)。
- **双启动形态**:`initramfs` 内存启动(零写 flash,开发期)+ 8 分区 flash 整片(生产)。
- **中文字库**:完整 GB2312 全集字库预烘焙(lv_font_cjk_16/24)。

## 目录结构

```
.
├── README.md                     ← 本文件
├── LICENSE                       ← Apache-2.0(模板工程随附)
├── NOTICE                        ← 第三方/闭源依赖与衍生声明(发布前必读)
├── .gitignore
├── env.sh / env.py               ← 工作区路径单点映射(SDK/BSP/工具链在外部工作区)
│
├── app/                          ★ 设备应用源码(Arm 侧)
│   ├── CMakeLists.txt            ← 交叉编译定义(B 平台 AK 全后端)
│   ├── build_arm.sh              ← WSL 一键编译
│   ├── lv_conf.h                 ← LVGL 配置(32bit 色深 / FMT_TXT_LARGE)
│   ├── lv_port_disp.c            ← 显示桥(Anyka GUI 图层,3 字节/像素 BGR)
│   ├── lv_port_indev.c           ← 触控桥(/dev/input/event0)
│   ├── gen_icons.js              ← 顶栏 1-bit 图标生成器
│   ├── main.c                    ← 入口 + 崩溃探针(SIGSEGV→串口回溯)
│   ├── ak37e/                    ← Anyka 平台封装(ai/ao/vo/base)+ 闭源静态库 lib/
│   ├── lvgl/                     ← 内嵌 LVGL v8.2(+cjk 字库)
│   └── intercom/                 ★ 对讲应用主体(34 个模块,见 docs/ARCHITECTURE.md)
│       ├── ic_main.c             ← 应用主线程调度
│       ├── ic_ui.c               ← 屏幕栈/导航/切屏
│       ├── ic_home.c             ← 主页(卡片/顶栏/环境项)
│       ├── ic_settings.c         ← 6-Tab 设置屏
│       ├── ic_web.c              ← HTTP/API(24 条 /api/*)
│       ├── ic_entity.c           ← HA 实体引擎(发现/注册表/控制)
│       ├── ic_cards.c            ← 卡片/子卡数据模型
│       ├── ic_layout.c           ← 卡片样式布局引擎
│       ├── ic_theme.c            ← 主题(Aqara 资源)
│       ├── ic_wifi.c / ic_eth.c  ← 联网
│       ├── ...                    ← 媒体/对讲/抓拍/记录等(详见 ARCHITECTURE)
│       ├── web/index.html        ← 设备 Web 控制台(成品 250KB)
│       ├── s1e_web/              ← 控制台生成管线(裁剪自 S1E 原厂页面)
│       └── tools/                ← 设备侧运维脚本(python/serial)
│
├── imaging/                      ★ 固件构建 / 分区烧录工具链(Host 侧)
│   ├── inputs/                   ← 黄金输入(随仓库走):u-boot.bin / uImage /
│   │                                uImage.initrd / data.jffs2 / _fwenv/ / mtdw.c
│   ├── output/                   ← 构建产物 + TFTP 根(全部可再生成,不入库):
│   │                                initramfs_mini.cpio.gz / dtb.initrd4 /
│   │                                dtb_flash_wifi.dtb / env_v4.img / B_full_16MB_v4.bin
│   ├── make_release.sh           ← 一键双版本部署包(不依赖 WS/tftpboot)
│   ├── assemble_v4.py / split_v4.py / gen_env_v4.py
│   ├── burn_parts_v4.py          ← 串口分区烧录(默认跳过 UBOOT/ENV 生死区)
│   ├── build_{sqsh,cfg,fwenv,mtdw,usr_64k}.sh
│   ├── flash_ram_boot.sh         ← RAM 内存启动一键刷写
│   ├── boot_v4.py                ← 串口 RAM boot 编排
│   ├── sdk_patch/                ← SDK 工作树补丁:rootfs_overlay/ 产品化文件 +
│   │                                apply_rootfs_patch.sh(一键铺进干净 SDK,幂等)
│   └── scripts/relocate.sh       ← 更换工作区路径的一键修改工具
│
└── docs/
    ├── ARCHITECTURE.md   ← 模块划分 / 线程模型 / 数据流
    ├── BUILD.md          ← 工具链 + WSL + 交叉编译全流程
    ├── FLASH.md          ← 分区布局 + 烧录矩阵 + 恢复
    ├── WEB_CONSOLE.md    ← Web 控制台生成管线 + /api 一览
    └── PLATFORM.md       ← 硬件平台 + AnyCloud SDK 依赖 + 许可边界
```

## 快速开始(三步)

```bash
# 1. 准备环境:WSL + AnyCloud 工具链 + SDK/BSP(闭源随板分发、不入库)
#    按 docs/BUILD.md §1.1 把 SDK 放进工作区,export INTERCOM_WS=<工作区根>
# 2. 交叉编译应用
cd app && wsl bash build_arm.sh          # 产出 build/leelen_intercom
# 3. 产出部署包(make_release.sh 第一步会自动把 rootfs 产品化 overlay
#    铺进 SDK rootfs 工作树 —— 干净 SDK 无需手工重做产品化修改;
#    产物全部落在 imaging/output/,把 tftpd64 根目录指到它即可)
cd ../imaging && wsl bash make_release.sh  # v1 RAM boot 三件套 + v2 Flash 整片
```

烧录/部署矩阵见 [`docs/FLASH.md`](docs/FLASH.md);默认 RAM boot 三件套
(uImage.initrd / initramfs_mini.cpio.gz / dtb.initrd4)由 u-boot `tftp` 载入后 `bootm`,
全程不写 flash。

## 平台与许可快速声明

- **SoC**:安凯 AK3760E,双核,Linux 4.4.192;64MiB RAM;16MiB SPI NOR (XM25QH128C)。
- **工具链**:arm-anykav500-linux-uclibcgnueabi-gcc 4.9.4(AnyCloud B 工具链)。
- **SDK**:AnyCloud37E_SDK_V1.08(向安凯申请/随开发板分发) —— **闭源、带私有二进制**。
- **许可**:本仓库应用源码 Apache-2.0;`app/ak37e/lib/*`、Web 控制台衍生页等
  **不随发布**或仅随文档说明的第三方许可 —— **发布前必读 [`NOTICE`](NOTICE)**。

## 已知边界(Wi-Fi 等,见 docs/PLATFORM.md)

- USB Altobeam ATBM6032(007a:8888):**Wi-Fi 掉链已修复**(2026-09-18)。根因是该模块的
  供电脚 `gpio77` **低有效**(0=上电),而脚本按高有效写(1=上电),等于把芯片一直关着 ——
  与 RAM/Flash 启动形态、全频段扫描、jffs2 均无关。详见 [`docs/PLATFORM.md`](docs/PLATFORM.md) §4.1。