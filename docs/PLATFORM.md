# PLATFORM — 硬件平台 / AnyCloud SDK 依赖 / 许可边界

## 1. 硬件(EVS 实测)

| 项 | 值 |
|---|---|
| SoC | 安凯 AK3760E(AnyCloud37E) |
| 内核 | Linux 4.4.192(u-boot 引导,mmu) |
| 内存 | 64MiB(RAM boot 时 ION CMA 可缩至 4M 换取内核空间) |
| Flash | 16MiB SPI NOR **XM25QH128C**(8 分区,见 FLASH.md) |
| 显示 | 1024×600 RGB 屏(GUI 图层 3B/像素,[B,G,R] 字节序) |
| 触摸 | GT911,i2c bus0@0x14;开机偶发 probe -111 → rc.local 重绑自愈 |
| 网络 | eth0 + **USB Altobeam ATBM6032(007a:8888)**(注意:**Wi-Fi 走 USB**,非 SDIO) |
| 调试口 | ttySAK0(串口,不带登录 shell;登录走 telnet:23 root 空密码) |

## 2. 平台适配层(app/ak37e)

| 文件 | 职责 |
|---|---|
| `ai.c/h` | 音频输入(capture)封装 |
| `ao.c/h` | 音频输出(playback)封装 |
| `vo.c/h` | 显示输出:LCD 尺寸宏 `ANYKA_LCD_W/H`、GUI 图层 vir_addr |
| `base.c/h` | Anyka SDK 初始化/线程/错误打印 |
| `include/` | 平台头 |
| `lib/` | **Anyka 闭源二进制库**(libplat_*, libmpi_venc, libakaudiocodec 等)—— 见 NOTICE |

平台 AV 全量走真实后端:VI/VENC/RTSP/对讲/AEC;`IC_PLATFORM_AK` 打开。

## 3. 启动形态

| 形态 | cmdline 差异 | 行为 |
|---|---|---|
| RAM 内存启动(`flash_ram_boot.sh`) | 无 mtdparts(initramfs) | `/proc/mtd` 只见 `spi0.0`;零写 flash;开发最快 |
| Flash 整片(v4) | 含 mtdparts(8 分区) | `/proc/mtd` 8 个设备;CONFIG/DATA jffs2 挂载可写 |

## 4. 已知边界 / 已知问题

1. **Wi-Fi 掉链根因已定位并修复(2026-09-18):供电脚 `gpio77` 极性写反。**
   该脚是**低有效** —— 真机 A/B 实测 `gpio77=0` = 上电(≤2s 枚举出 wlan0、连续 138s
   不掉链、`wpa_state=COMPLETED`),`gpio77=1` = 断电(≤2s 掉 USB、wlan0 消失)。
   而 `rc.local` / `wifi_driver.sh` / `wifi_guard.sh` 都按高有效写(1=上电),等于把芯片
   一直关着:重试循环的 40s "泄放"窗口反倒是芯片唯一通电期,"上电"那一下恰恰断了电,
   随后在断电态等 25s 看 wlan0 → 必然等不到 → 4 次全败 → 整机再无 wlan0。
   dtb `usb_wifi/pwr-gpios` 的 `flags=0`(ACTIVE_HIGH)与硬件相反、且该节点无驱动消费
   (sysfs 写入立即生效),是当初写反的源头 —— **勿再照它推理**。
   处置:三处脚本统一为 `echo 0`=上电 / `echo 1`=断电;`wifi_guard.sh` 已移出 rootfs
   (备份见 `imaging/sdk_patch/_backup_overlay_stray/`)。`gpio71`(复位)实测对芯片
   无任何影响(置 1 时照常枚举/关联),保留仅为时序完整。
2. **随该 bug 一并证伪的旧结论(勿再追)**:"固件下载峰值电流后 1–2s 掉链"、
   "jffs2(flash 忙窗)与固件下载叠加"、"全频段扫描把 USB 链路打掉"、`atbm_wtd` 40s
   看门狗、"RAM boot 与 Flash boot 的本质差异"。依据:每次掉链都精确对齐 `gpio77=1`
   的写入时刻,其中一次全程无任何射频动作照样掉;`####disconnent happen @ N` 只是
   jiffies 时间戳(HZ=100、`INITIAL_JIFFIES=-300s`),不是看门狗计数。
   仍然成立并已实测:kernel/ko 字节一致,module params 正确生效
   (ak_hcd `bulk_nak_timeout_disabled=1` + usbcore `autosuspend=-1`)。
3. **u-boot env 真实位置** `0x37000/0x38000`(非 mtd1 幌子)—— 见 FLASH.md,勿被表面布局误导。
4. **ION CMA**:RAM boot 较启动成功路径需要 `ion=4M`(缩 ION 20M→4M 腾内核空间)。
5. **背光**:PWM0/pin82(原厂 RT-Thread dtb 带 pwm0_pins;Linux dtb 需补打磨 `dtb.blfix`,
   `spi0` 抢 pin82 内核 pinctrl 会 -22,须 `devmem` 写 mux + `backlight_apply`)。
6. **串口权限/占用**:Windows 下多个工具抢 COM(见 BUILD 常见问题)。
7. **`/tmp` 是 28MiB tmpfs(吃 RAM),别在里面堆大文件**:总内存 56MiB,放 2–3 个
   5.6MB 的可执行文件(每版 app 留一份)就能把可用内存压到 10MB 以下 —— 此时 app 会在
   `main` 之前**静默 SIGSEGV,连一行日志都没有**,看着像"新编的二进制坏了"。
   真机只留 `/tmp/leelen_sw` 一份,中间产物随手 `rm`。
8. **APP 分区只剩 16KB 余量(2026-09-19,加监控功能后顶破过一次)**:
   APP 分区 5MB(`0x500000`),加"RTSP 客户端 + 硬件解码 + 软件 JPEG"后 `usr.sqsh4` 一度
   5.34MB → 发布切片 `[OVERFLOW]` 直接失败。已做三件事压回来:
   - 发布路径 **strip**(`imaging/make_release.sh` 只 strip 进镜像的那一份;
     `app/build/leelen_intercom` 保持带符号,崩溃探针要靠它定位);
   - `lv_conf.h` 关掉 `LV_FONT_MONTSERRAT_30/38/40`(启用但 app 代码从未引用);
   - 字体位图是镜像最大单项(**约 3.4MB**,`lv_font_cjk_16/24` 全字库)。
   现状:APP = 5,226,496 / 5,242,880(**余 16KB**)。
   → 再加功能前必须二选一:**(a) 子集化 CJK 字库**(按实际用字裁剪可省 2–3MB,收益最大);
   或 **(b) 扩 APP 分区**(改 mtdparts + burntool)。`--gc-sections`(已加)**无收益**,别再试。
9. **`/data` 是 flash(jffs2,约 6.1MB,已占 1.4MB),`/tmp` 是 tmpfs(吃 RAM)**:
   测试素材(码流/图片/日志)**放 `/data`**,不要放 `/tmp` —— `/tmp` 塞 2–3 个 5.6MB 文件
   就能把可用内存压到 10MB 以下,app 会静默死掉(见第 7 条,2026-09-19 实测过一次,
   设备整机失去用户态响应、只能断电)。**app 本体只能放 `/tmp`**(5.9MB > `/data` 剩余 4.7MB),
   这是唯一必须占 RAM 的文件。
   > 另注:该机 FTFP/FTP 传大文件(6MB app)时偶发掉线/重启,与其供电余量有关(README 里
   > 记录过同类现象);连续部署失败时先断电重启,别连着重试。
10. **VDEC 与 VENC 不能并发**:监控解码运行时调屏显硬件 JPEG 编码(`/api/snap`、`/api/frame`)
   会崩进程(FAULT 在 `ld-uClibc`,紧跟 `ak_venc_open` 之后)。监视画面的落盘请用
   `POST /api/monitor {"snap":1}`(纯 CPU 写 BMP)。

## 5. 许可边界汇总(务必先读 NOTICE)

- 可开源:全部 `app/intercom` 源码(自研)、`app/*.c/h` 自研部分、LVGL(内嵌)。
- 需授权:Anyka SDK `lib/*.a(.so)`、Aqara 控制台衍生页、Aqara 主题视觉。
- 工具链/NSDK:闭源,遵守安凯分发条款,不随仓库发布。