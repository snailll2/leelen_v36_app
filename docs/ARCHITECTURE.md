# ARCHITECTURE — 模块划分 / 线程模型 / 数据流

应用主体在 `app/intercom/`,由 `main.c` 拉起,LVSG 作为唯一 UI 框架,运行于 Anyka 平台之上。
编译宏 `IC_PLATFORM_AK` 开启真实音视频后端(vi/venc/ai/ao 全走平台)。

## 1. 启动顺序

```
main.c
  ├─ ak_init:平台能力初始化(Anyka SDK)
  ├─ X11? 不—— 实际:LVGL 初始化 + lv_port_disp / lv_port_indev (GUI 图层 / 触控)
  ├─ crash_probe:注册 SIGSEGV/SIGABRT 处理(串口打印 PC/模块/栈回溯,定位静默崩溃)
  └─ ic_main_run():
       ├─ ic_main_init:   实体引擎、配置、Web 服务、网络(WiFi 自联)、媒体栈、主题
       └─ LVGL 主循环 lv_timer_handler(周期)tick + 事件异步处理
```

## 2. 线程模型

| 线程 | 职责 | 关键模块 |
|---|---|---|
| 主线程 | LVGL 事件循环 + 定时器(所有 UI 操作必须在主线程) | `ic_ui.c` `ic_home.c` `ic_settings.c` |
| ic_web | HTTP 服务:内嵌 Socket 并行处理 `/api/*`,大 JSON 分片收发 | `ic_web.c` |
| ic_entity_sync | HA 实体轮询/发现,全量入库(`g_pool`),与 Web 注册表并发读 | `ic_entity.c` `ic_cards.c` |
| ic_media | 采集→编码(H.264 / JPEG),RTSP 对外,回传播放 | `ic_camera.c` `ic_h264_rtp.c` `ic_record.c` |
| ic_audio | 双工对讲:采音 AEC→网络→放音(PCM) | `ic_audio.c` `ic_net_audio.c` `ic_talk.c` |
| ic_wpa | Wi-Fi 扫描/连接/状态(后台,不阻塞 UI) | `ic_wifi.c` `ic_eth.c` |
| (原厂)ic_action | 动作队列:开锁/抓拍/重启等,Web 投递 | `ic_action.c` |

**并发纪律(重要)**:
- 所有 `lv_obj_*` 操作只允许在主线程;其他线程改动 UI 状态须经
  `ic_ui` 的延迟切屏/脏标记机制(如 `ic_home_layout_set_dirty()` 由主线程 lv_timer 轮询重建)。
- `g_ents` / `s_cards` 跨线程共享:注册表重建须走「脏标记单一写者 + 互斥」模式
  (`POST /api/cards` 崩溃曾因并发 rebuild 撞实体线程,已修复为加锁)。
- 损坏对象防护:`ic_home_invalidate()` 在主页重建时把全部悬垂 label 引用置空,
  防止 2s/30s 定时器写已释放对象(UAF)。

## 3. 模块地图(intercom/*.c)

### UI 层(LVGL)
| 模块 | 职责 |
|---|---|
| `ic_ui.c` | 屏幕栈/导航:主页、设置、告警、摄像头预览;切屏 = 延迟 30ms lv_timer 真切换(防释放帧内建新屏段错误) |
| `ic_home.c` | 主页三区:顶栏(状态栏,web 可编排)、卡片区(左右滑)、底部;`status_refresh_cb`/`env_refresh` 定时刷新 |
| `ic_home_layout.c` | 首页布局 JSON 解析器(支持引号键/\\uXXXX 解码/滚动链修复) |
| `ic_layout.c` | 卡片样式引擎:radius/icon 块/主题色/尺寸自适应(可选 options:name_color/border/state_border/show_actions/action_mode) |
| `ic_settings.c` | 6-Tab 设置屏(网络/显示/声音/存储/系统/关于),绝对定位与 C 同源坐标 |
| `ic_ent_tile.c` | 实体磁贴(开关/亮度/温控等)渲染 + 内联操作 |
| `ic_dashboard.c` | 仪表盘聚合视图 |
| `ic_theme.c` | 主题解码 + **预缩放图源缓存**(引用计数;资源来自 `/data/theme`,见 §4.1) |
| `ic_scale.c` | 素材一次性重采样(RGBA→目标盒等大:cover 裁边 / contain 补边) |
| `ic_lock.c` / `ic_screen.c` | 锁屏 / 屏幕开关(含自动息屏计时) |
| `ic_icons.c` | 顶栏图标(gen_icons.js 生成,1-bit) |

### 数据 / 引擎
| 模块 | 职责 |
|---|---|
| `ic_entity.c` | HA 实体引擎:全量发现(pool)、注册表(`g_ents`)、`/api/ha/entities` 浏览/控制;`ic_entity_lookup(entity_id)` 精确绑定 |
| `ic_cards.c` | 卡片/子卡数据模型(注册表 → 卡片),实体状态映射 |
| `ic_config.c` | 持久配置结构(**ic_cfg_dir_ensure**:写前确保 `/etc/config/intercom` 存在,jffs2) |
| `ic_stbar`(在 config 内) | 状态栏编排配置(show_wifi/show_eth/show_bell + 环境项绑定实体) |

### Web
| 模块 | 职责 |
|---|---|
| `ic_web.c` | HTTP 解析 + 24 条 `/api/*`(清单见 WEB_CONSOLE.md);投屏帧、触控回传、大 JSON 收发、SO_RCVTIMEO 防空闲连接拖死 |
| `web/index.html` | 控制台成品(由 s1e_web 管线生成) |

### 音视频 / 对讲
| 模块 | 职责 |
|---|---|
| `ic_camera.c` `ic_h264_rtp.c` | VI 采集 → H.264 编码 → RTSP(RTP) |
| `ic_rtsp.c` | RTSP 服务(被动供流,H264,Basic,TCP 交织) |
| `ic_rtspc.c` `ic_md5.c` | **RTSP 客户端**(拉远端门口机/IPC):OPTIONS/DESCRIBE/SETUP/PLAY、Basic+Digest(MD5 自实现)、TCP 交织、H264/H265/MJPEG 解包(单 NAL/STAP-A/FU-A、AP/FU)、断线重连 |
| `ic_vdec.c` | **硬件解码封装**(AKV/mpi_vdec):Annex-B 访问单元 → ARGB8888(优先)/YUV420SP → LVGL 32bpp 缓冲;帧几何按驱动 `data_size` 硬边界保护 |
| `ic_addr.c` `ic_aes.c` | **原厂地址发现(号码 → IP)**:C5C6 报文(组播 239.0.0.10 + 广播 255.255.255.255:9876)、原厂 CRC8 表、GroupId(配置 0xB4)与 dev_type(0x1002)校验、应答载荷 **AES-128-CBC 解密**(密钥 `h9sv5JUzjeJKW81z` 与 IV 派生均从固件提取,见 docs/VENDOR_INTERCOM_PROTOCOL.md §3)、静态表 `/usr/addrtable/addrtab.txt`;身份持久化 `/etc/config/intercom/addr.cfg`,可用 `POST /api/monitor {"gid":"…"}` 写入 |
| `ic_audio.c` `ic_net_audio.c` | 采音/AEC/网络 PCM 收发 |
| `ic_talk.c` | 双向对讲会话管理、振铃 |
| `ic_capture.c` | 抓拍:VENC 整帧 JPEG(硬件编码,11–23KB/帧)/ NV12→ARGB8888→lv_img 预览(ic_preview.c) |
| `ic_record.c` | 呼叫记录 + 门禁录像(JPEG 序列) |
| `ic_alarm.c` `ic_elevator.c` | 一键呼叫物业 / 梯控 |
| `ic_monitor.c` | **监控屏(原厂"监视"对应件)**:镜头 0=本机预览、`rtsp://` 源=拉流+硬解显示、`camera.xxx`=HA 实体仅状态;顶栏 抓拍(留影落相册)/镜头切换/实时状态(监视中·重连中·fps);离开屏停流(非阻塞) |

### 监控(监视)链路 —— 外部摄像头预览
- **数据流**:镜头源 → 取流 → 解码 → `lv_img`(UI 定时器 40ms pull/invalidate)→ 抓拍落 `记录屏同一相册目录`。
  | 源 | 取流 | 解码 |
  |---|---|---|
  | `camera.xxx`(HA 实体) | `ic_mjpeg` 拉 HA 相机代理流 `/api/camera_proxy_stream/<entity>`(自动带 Long-Lived Token) | 硬件 MJPEG(`ic_vdec`)优先,失败回落软件(tjpgd,`ic_jpeg`) |
  | `http://…` | `ic_mjpeg`(支持 `Transfer-Encoding: chunked`,按 SOI..EOI 切帧) | 同上 |
  | `rtsp://…` | `ic_rtspc`(TCP 交织 + Basic/Digest) | 载荷是 JPEG/90000 → 同上;H264/H265 → 硬件解码(**默认关闭**,见下) |
- **配置**:设置屏「监控」Tab 与 `POST /api/cameras` 均接受 `camera.xxx` / `http://…` / `rtsp://…`;
  `GET /api/cameras` 返回 `kind=rtsp|http|ha`。
- **硬件解码的用法(2026-09-19 修正,照 AnyCloud37E SDK 官方样例
  `platform/sample/vdec/ak_vdec_sample.c`)** —— 三处以前写错就会"open 成功但永不吐帧":
  1. `output_type` 必须是 **`AK_YUV420SP`**(官方样例强制它;ARGB8888 只会 open 成功、不吐帧);
  2. `sc_width/sc_height` 是 **源分辨率**(样例的 `--resolution`),不是显示尺寸;源尺寸从
     H.264 SPS(`ic_sps.c`)或 JPEG SOF 里读;
  3. 有限输入(文件/单张 JPEG)发完必须 **`ak_vdec_end_stream`** 才会出帧;
     另外头文件建议的 `ak_vdec_frame_decode` **样例从不调用,实测会把进程带崩,勿加**。
  修正后真机实测:JPEG 文件回放 `frames=17`,`src=1024x600 pitch=1024x608 dsize=933888`(自洽)。
- **⚠️ 两个真机坑**:
  1. **VDEC 与 VENC 并发会崩进程**:监控解码期间调 `/api/snap`(屏显硬件 JPEG 编码)时,
     日志停在 `[VENC] ak_venc_open ...` 后即 `[FAULT] sig=11 ... pc in /lib/ld-uClibc.so.1`。
     → 验证监视画面请用 `POST /api/monitor {"snap":1}`(从解码缓冲直接写 BMP,纯 CPU,不碰 VENC);
     且 `ic_vdec` 内部已对驱动调用加互斥,避免 feed 线程/UI 线程并发。
  2. **H264/H265 硬件解码默认关闭**(`s_hw_h264_disabled=1`):早期用错参数时曾把内核带崩(设备
     自动重启)。MJPEG 走硬解不受影响。要试 H264 用 `POST /api/monitor {"hw":1}` 显式打开。
### 网络
| 模块 | 职责 |
|---|---|
| `ic_wifi.c` | USB ATBM6032 自联:scan→`ssid\|sig\|freq\|sec`、status→`SSID=..band=..sec=..rssi=..`;自动重连 app.wifi_auto |
| `ic_eth.c` | 有线 link/ip 状态 |
| `ic_eng.c` `ic_httpd.c` | 工程后台 + 网页端通道 |

## 4. 数据流要点

1. **HA 实体 → 屏**:`ha_cfg`(token/url)→ `ic_entity_sync` 轮询 → 注册表锁 → `g_pool`
   → 卡片绑定(`entity_id` 精确或子串回落)→ `status_refresh`/`env_refresh` 定时刷新到 LVGL label。
2. **Web 编排 → 屏**:`POST /api/home_layout|cards|statusbar` → 落盘 JSON → 置脏 →
   主线程 lv_timer 重建成主页/顶栏(热更,无需重启)。
3. **屏 → Web**:点按芯片/卡片 → `ic_web` `/api/touch` 或实体控制 → HA。
4. **媒体流**:camera 线程 → `ic_video_hook.on_stream` → RTSP 推流与 `/api/frame` 存帧双路。

## 4.1 屏上渲染管线(主题图源 / 滑动性能)

本机 64MB RAM + 无 GPU + LV_COLOR_DEPTH=32 画布写 24bit 硬件图层,滑动一页 =
全容器(972×476 ≈ 462k 像素)重绘,所以"图源/刷屏/抓帧"三条路径都要按像素算账。

- **主题图源先缩放到盒子尺寸再上屏**(`ic_theme.c` + `ic_scale.c`):
  LVGL8 的 `lv_img` 在"对象比(缩放后的)图大"时会**在对象内平铺**该图 ——
  `lv_img.c` draw_img 里对 `coords_tmp.x/y` 的双层循环就是"小于对象就重复贴"。
  旧实现 `offset 居中 + lv_img_set_zoom` 依赖整数截断恰好铺满,差 1px 边上就多刷一条;
  `contain`(等比内接,key 非 `lay_*` 的实体艺术)更是成片重复 —— 现象就是
  "卡片背景图横向平铺"。现在 `ic_theme_img_add` 用 `ic_scale_rgba` 一次性重采样成与盒子
  **逐像素等大**的位图(cover=铺满居中裁边 / contain=整体可见+边缘像素补边),
  `lv_img` 上 `zoom=256`、`offset=0` → 平铺循环恒走一次,绘制落进
  `lv_draw_sw_img` 的"无缩放 = 整块拷贝"快路径(原来每像素都要做 zoom 乘除/插值)。
- **PNG 透明必须显式声明**(2026-09-19):主题 311 张 PNG **全部**带真透明,而图源一直
  被声明成 `LV_IMG_CF_TRUE_COLOR`(忽略 alpha)→ 透明区按 RGB 原样画出(多为黑),
  卡片/图标/开关图顶着黑底。现在按"扫 alpha 字节,任一 <255 → `TRUE_COLOR_ALPHA`"选色型;
  重采样同时改 **alpha 预乘**(颜色按 `c*a/255` 参与加权、alpha 单独加权,再反预乘),
  缩放后边缘不会混进透明区的黑 → 无黑边(`ic_scale.c`,单测 23 项)。
- **"文字背后有绿块" = disp_flush 行首对齐补偿算错**(2026-09-19 结案):曾被误判为
  "局部失效残留",改用"状态指纹 + 整页重绘"绕过(现已拆掉)。真因在 `lv_port_disp.c` 的
  4 像素/轮拷贝:行首补对齐的像素数写成了 `(4-(dst&3))&3`(那是"还差几个**字节**"),
  正确值是 `dst&3`(每像素 3 字节 ≡ -1 mod 4,写 offset 个像素正好补齐)。偏移 0/2 巧合
  正确,偏移 1/3 补错 2 字节 → 其后的 32bit 存落到非 4 字节对齐地址,ARMv5 对非对齐
  **存**不报错、静默把字节在字内旋转 → 该块出现 **4 像素周期**的通道错位:深蓝灰卡底
  (23,29,40) 被旋成橄榄绿 (30,41,23),而近白文字(0xF1F5F9)旋转后肉眼仍是白 ——
  于是看着就是"文字背后一块橄榄绿"。这解释了全部现象:只有**被单独失效的小框**会绿
  (整屏/宽条 flush 的 x1 多为偶数,偏移 0/2 不触发)、只有"刚切换过的那部分"绿、
  整屏重建即恢复。判据:`IC_FLUSHCHK=1` 落屏回读自检 —— 修复前 `area=(139,265)...mism=4272/4464`,
  修复后 73 个区域 **mism 全 0**。诊断入口:`/api/frame?rect=x,y,w,h[&src=draw]`(直读矩形)、
  `/api/uidump`(整屏对象树 + 每层 bg/圆角/文本)。
- **实体卡四角版式**(`ic_ent_tile.c`,2026-09-19 用户:「左上角图标(不展示背景)/右上角开关/
  左下角名称/右下角快捷控制区域」→「图标和开关往角落上面靠,边距太大;名称要和控制区域
  底部对齐;图标的左边要跟名称的左边对齐」):实体卡按四角分区,常量 `IC_TILE_MARGIN 20`
  (左右边距,图标块 x=20、总开关右缘 cw-20、控件盒右缘同值)、`IC_TILE_ICON_Y 12`
  (图标块上边距;总开关按块中轴跟随 `swy = ICON_Y + (58-sw)/2`)、`IC_TILE_GAP 16`
  (名称→控件盒)、`IC_TILE_NAME_BAND 26`(名称/状态两行的行距)。
  - **图标去底色 + 贴角 + 字形左对齐**:`tile_decor` 把图标放在 58×58 圆角色块 `blk` 里
    (ico_clr 约 26% 淡填充);`ic_ent_tile_decor` 开头把 blk 的 bg/border/shadow 全清、
    `set_pos(MARGIN, ICON_Y)`,blk 只留作定位容器。块内**字形**(`LV_SYMBOL_*`)由
    `icon_glyph_left()` 从居中改 `LV_ALIGN_LEFT_MID` —— 居中时字形可见左缘比名称缩进
    ≈20px;主题图本来就是 (0,0) 铺满块(左缘=块左缘),素材自带透明边距不可控。
    字形左对齐**只在有控件的卡**做:居中版式(`ent_tile_quiet_center`)的块本身居中,
    字形必须继续居中。**只改实体卡**;s1 功能卡(智能家居/报警/…,无开关/无快捷控制)
    保留彩色图标块。
  - **左下角名称 = 控件盒底轴**:名称底缘贴控件盒底(`ch` = 内容区底边内 FB),有总开关图的
    卡隐藏状态文字(开关素材本身表 on/off),名称单行 `LV_ALIGN_BOTTOM_LEFT (MARGIN,-FB)`;
    无总开关图的卡(cover/只读域)两行,**状态行**贴这条底轴、名称在其上 `IC_TILE_NAME_BAND`。
  - **新加实体也能出内联样式**(2026-09-19 用户:「为什么新加的实体即使勾选内联样式也不显示?」):
  注册表 `g_ents` 只在引擎启动/`ic_entity_sync_init()` 时收首页实体,而新加的实体先只存在于
  **全量发现池** → 磁贴里 `ic_entity_lookup` 落空直接 `EL<0, skip controls`(退化成居中卡),
  要等下次重启才正常。两处一起修:
  - `ic_ent_tile.c` 加 `ent_resolve()`:注册表优先 → `ic_entity_pool_lookup` 兜底,
    decor/refresh/`toggle_cb`/温度 ± 回调全部改用它(控制本来就走 `ic_entity_control`,
    它自己也会回落池)。日志会打一行 `pool-only <eid> dom=…` 便于辨认。
  - `POST /api/home_layout`(以及 `/api/statusbar`)保存后加 `ic_entity_sync_init()`:
    布局一落盘就置注册表脏,引擎 ≤1 tick 重建并入册(实体状态随之进入轮询,不再只靠池的
    批量发现)。
- **控制台页签合并:设置 + 系统状态 + 网络与联网 → 一页,排到最后**(2026-09-19 用户:
  「合并 web 中的设置以及系统状态两个为一个 放到最后」「网络与联网也放进去」):
  三个面板并进 `#tab-settings`(⚡快捷硬件操作 → 📶WiFi → 🔌以太网 → 📊系统资源监视 →
  🔄系统重启;两个页里重复的"系统重启"卡合并成一张),导航里三个按钮删掉,末尾(Web 终端之后)
  加一个 `🛠️ 设置 / 系统 / 网络`。`switchTab('settings')` 一次跑三个加载钩子
  (`loadHardwareSettings` + `initNetworkTab` + `refreshStats`);`visibilitychange` 里的
  `network` 判断改成 `settings`;`tabFromHash()` 把旧的 `#network`/`#system` 链接重定向到
  `settings`(旧书签/分享链接不失效)。
- **日期时间自动同步 + /etc/resolv.conf**(2026-09-19 用户:「怎么自动更新日期呢」「添加
  /etc/resolv.conf」):
  - **根因**:根文件系统是**只读 squashfs**(`mount` 显示 `/dev/root on / type squashfs (ro)`),
    而 `/etc/config` 是 rw 的 jffs2(CONFIG 分区)。开机内核时钟从 2000-01-01 00:00 起算
    (RTC 也没值),`udhcpc` 虽然把 DNS 写进了 `/etc/config/resolv.conf`(SDK 的
    `default.script` 里 `RESOLV_CONF` 指那里),但**解析器只读 `/etc/resolv.conf`** —— 那个
    文件在只读根里根本不存在 → 全部域名解析失败(nslookup/ping 域名都报 no servers)。
  - **修法**(`imaging/make_release.sh` + `imaging/build_cfg.sh` + `ic_timesync.c`):
    镜像里补两条**零体积软链** `/etc/resolv.conf → /etc/config/resolv.conf`、
    `/etc/TZ → /etc/config/TZ`(只读根写不了,链接到可写分区即可);`build_cfg.sh` 给新设备
    种一份 resolv.conf(网关 + AliDNS/DNSPod)与 `TZ=CST-8`;应用启动时 `ts_ensure_tz()`
    写 `/etc/config/TZ`(不是 `/etc/TZ`)、`ts_ensure_resolv()` 只在没 nameserver 时补兜底,
    不覆盖 DHCP 写入的网关 DNS。
  - **时间源**:`ic_timesync.c` 独立线程,取 **HA 主机 HTTP 响应的 `Date:` 头**(GMT,HA 自己
    已 NTP 对时;走内网 IP,**不需要 DNS 也不需要外网**)→ 解析 RFC1123 → `settimeofday`
    → `system("hwclock -w")` 写 RTC。首次每 30s 重试,成功后每 6h 校一次;每次成功写黑匣子。
  - **真机核对**:`date` = `Sat Sep 19 11:23:55 UTC 2026`(UTC 正确 ✓)、应用日志
    `[timesync] 已对时(HA Date 头): 2026-09-19 19:22:57`(CST=UTC+8 ✓)、`hwclock -r`
    由 2000-01-01 变为 `Sep 19 11:24:16 2026`(RTC 已写入 → 重启即接近正确时间 ✓)、
    `/etc/config/TZ` = `CST-8` ✓;ROOTFS 切片里 `unsquashfs` 可见两条软链 ✓。
    **需刷 ROOTFS 才生效**(APP 无需 CONFIG:CONFIG 分区是用户的 intercom 配置,别刷)。
- **打开 web 页面自动"开灯"的根因 = 自动唤醒用的两点式触摸注入**(2026-09-19 用户:
  「为什么 web 页面打开会自动 touch 导致自动开灯了」):`startLiveStream()` 在页面打开 600ms
  后为了"把待机中的设备唤醒回首页"注入了 `injectSwipe('up')` —— 而它当时是**两点式**
  (`sendTouch(512,540 → 512,160)`:只有 down/up 两个点、中间无 move),LVGL 判定为**点按**,
  按在 (512,540) 那张卡片上 → 卡片点击回调 → action_mode=0 的灯/开关**直接开灯**。
  复现实验:手工重放该两点注入 → 筒灯 (0→1) ✓(随后已复原为 0)。
  修法:① 页面唤醒改用 `POST /api/screen {"on":1}`(零触摸,只点背光);② `injectSwipe('up')`
  改 `sendDrag(...,6,40)` 逐点下发 → 真的拖动,连带修掉"🏠 返回首页/主页"按钮与 ↑ 快捷键
  误点卡片的问题。真机核对:打开控制台停留 6s,所有 light/switch 状态无变化 ✓。
- **控制台新增三页签 + 快捷硬件操作**(2026-09-19 用户:「参照 s1e 项目 web 添加 ⚡ 快捷硬件操作
  ☀️ 唤醒屏幕 🌙 熄灭屏幕 … web 终端 telnet、黑匣子飞行记录器、配置备份与恢复」):
  - **⚡ 快捷硬件操作**(设置页):☀️ 唤醒屏幕 / 🌙 熄灭屏幕 → `setScreenPower()` →
    `POST /api/screen {"on":1|0}`(与面板电源键同一路)。
  - **💻 Web 终端 (Telnet)**(`#tab-terminal`,S1E 同款 UI:快捷诊断 chips + 历史命令 ↑/↓ +
    清屏/复制):设备端新增 `POST /api/exec {"cmd"}` → `popen("cmd 2>&1")` → `{"code","output"}`
    (输出截断 12KB)。**等价 root shell,控制台无鉴权 —— 仅限可信内网**;每次执行写黑匣子。
    同一台机器也开着真 telnetd(:23),页签里标注了。
  - **✈️ 黑匣子飞行记录器**(`ic_flight.c/.h` + `#tab-flight`):独立 pthread 每 60s 采一行
    `时间|uptime|可用/总内存|load|HA连接|注册实体/发现池|屏幕|版本`,环形写内存盘
    `/tmp/ic_flight.log`(静态 24KB 环形缓冲,零 Flash 磨损);`ic_flight_event()` 供各处留痕
    (BOOT/WS 连接断开/布局保存/屏幕开关/web 终端执行/配置恢复)。
    **重启检出**:内存盘重启即清空,若上一条样本 uptime > 当前 → 记一行 `!! REBOOT 检出`。
    接口 `GET /api/flight`(文本,`?download=1` 带附件头)/`DELETE /api/flight`(清空);
    页签里显示行数/丢弃数 + 「异常现场」(REBOOT/FAULT 过滤)+ 流水 pre。
  - **💾 配置备份与恢复**(`#tab-backup`):`GET /api/backup` 把 `/etc/config/intercom` 下
    7 个可写配置(ha_config/home_layout/statusbar/app/cameras/eng/blacklist)打包成**单 JSON**
    (`{"schema":"leelen-intercom-backup","files":{文件名:原文}}`),`POST /api/restore` 写回
    + `ic_cfg_load` + 注册表重建 + 首页热更。UI 支持下载/复制/文件选择/拖拽/粘贴文本恢复。
    实测往返:导出 6919B(4 个存在的文件)→ 原样回写 `{"ok":1,"files":4}`,布局 JSON 前后完全一致。
    `IC_WEB_MAX_BODY`/`IC_WEB_REQ_MAX` 相应提到 48K/52K(备份 JSON 可能超原 20K)。
    注意:备份含 HA token 等凭据,文件要妥善保管。
- **控制台状态栏编排的实体下拉**(2026-09-19 用户:「没有根据响应的实际数据进行选中,也没有
  展示对应的实体」):三个问题一起修 ——
  - **竞态**:`sbRefill()` 并行拉「实体列表」和「状态栏配置」,若配置先到,`selEl.value=…`
    时 select 还是空选项 → 选中丢掉。现在 `sbFill` 记下配置(`g_sbData`),`sbBuildEnv()`
    建完选项后重放一次;绑定实体不在列表里(非 sensor/已删除)就补一条并标「不在实体列表,
    可能已失效」,至少让"绑的是谁"看得见。
  - **选项可读性**:每项显示 `名称 (entity_id) = 当前值+单位`(几百个 sensor 里能认出对的那个),
    并按该项关键字(temperature/温度、humidity/湿度、pm25、hcho…)命中优先排序,其余仍全列出。
- **顶栏 HA 连接状态**(2026-09-19 用户要求):状态栏右区在 WiFi 右侧加一项 `HA`
  (图标 `ic_icon_ha`,gen_icons.py 新画的小屋),值 = `ic_entity_is_ha_connected()`
  (WS 会话在线态,2s 定时器刷新,绿/红与 WiFi/有线同色规则);配置 `show_ha`(缺省 1,
  控制台「状态栏/环境条」里可关)。顶栏加项后可能顶到时钟区 → `ic_place_chip_right()`
  增加 `IC_HOME_CHIP_XMIN 216` 溢出保护:放不下的项隐藏(不渲染也不命中点击)。
- **环境项绑定没生效的根因 = JSON 解析不认冒号后的空格**(2026-09-19 用户:「现在温度湿度的
  关联没有生效」):控制台保存走 `JSON.stringify`,写出 `"temp_entity": "sensor.xxx"`
  (冒号后一个空格),而 `ic_config.c` 的 `json_get_str` 只匹配 `"key":"` → **绑定串被静默丢弃**,
  回落到子串搜索(于是"室内温度"显示成 S1E 主板温度 46°)。修法:key 精确匹配后跳过空白再吃
  `':'`,两种写法都读(`json_get_int` 同样处理)。另外 `env_resolve()` 在注册表查不到时补一次
  `ic_entity_pool_lookup` —— 注册表只装"上卡片/首页磁贴"的实体,控制台里绑的温湿度 sensor
  通常只在全量发现池里,原先绑定也会被忽略。
  真机验证:绑定 `sensor.mo_pai_lite57360_wen_du_chuan_gan_qi_57361` → 顶栏显示 25.9°(原为
  46°);用户随后在控制台绑 南京天气 的温/湿/PM2.5,顶栏即显示 24.7°/86.0%/25.0 ✓。
  自动关联(未绑定)另加排除表:`board_temperature`/`s1e_`/`cpu`/`battery`/`device_temperature`/
  `set_temperature` 这类"设备自身"温度 sensor 不参与子串匹配。
- **乐观切换 + 控制发送异步化**(2026-09-19 用户:「开关切换状态,点击完先立即乐观切换状态,
  不要等后续 HA 同步的状态再更新」):`ic_entity_control` 里先 `optimistic_apply()` 本地按意图
  改 `is_on/temp/bri/cct/mode/speed/pos`(UI 立即反映),再**入队**由专用线程发 REST ——
  HA 回包/WS state_changed 到达后按真实值覆盖(命令没生效会自动纠正回去)。
  磁贴回调随后立刻 `ic_ent_tile_refresh(rt)` 重绘本卡(不等 2s tick),首页点主体开关走
  `home_ent_refresh_one()`。
  **为什么必须异步**:老实现是"乐观写 + 同步 POST",`ha_http_post` 会 recv 到连接关闭
  (实测 ~0.6s),而磁贴回调跑在 LVGL 线程上 —— 整个 GUI 卡住、重绘还排在 POST 之后,
  所以实测翻转要 ~700ms。改成 `IC_CTL_QN=8` 环形队列 + `ic_ctl_thread`(pthread 锁,
  与 ic_cards.c 同款)后,真机实测开关翻转 **53~68ms**(未加乐观更新时是等 2s tick)。
- **图标随开关状态切 _nor/_abnor**(`ic_ent_tile.c`,2026-09-19 用户:「图标可以根据开关状态
  自动显示那个不同状态的 nor 或者 abnor 图标」):主题素材成套 —— `xxx_nor`=亮(开)、
  `xxx_abnor`=灭(关/离线),设备上 25 套 nor 全部有 abnor 配对。配置的 key 以 `_nor`/`_abnor`
  结尾时,建卡把**两张都建好**(同 blk 内 58×58),刷新只切 `LV_OBJ_FLAG_HIDDEN`
  (`rt->ico_main/ico_alt/ico_inv/ico_lit`;配的若是 abnor 则映射反相);缺素材 → alt=NULL,
  只留原图,不影响老配置。真机核对:客厅灯 off → abnor 暗图、筒灯 on → nor 亮图(同一帧内可见
  两态),`/api/uidump` 可见同一 blk 下两张图一显一隐。
- **窗帘状态读数在右上角开关位**(`ic_ent_tile.c`,2026-09-19 用户:「窗帘的开关状态,在右上角放
    开关的那个位置显示,显示是全开还是全关,还是开的百分比」):cover 没有总开关(它用开/停/关
    三键),原来把状态当副标题文字显示("opening"),现在改为右上角一行读数 `rt->cov_st`:
    `cover_state_text()` → 位置 1..99 → `N%`;`open`/100 → 「全开」;`closed`/0 → 「全关」;
    `unavailable/unknown/空` → `--`(不误报全关);opening/closing 且 pos 为端点值时如实报
    `0%/100%`。读数与名称同字号 cjk_16、右缘 `IC_TILE_MARGIN`、竖向对齐图标中轴。
    副标题(`rt->lbl`)对 cover 一律隐藏(用户要求去掉「opening」);`e->pos` 已加入刷新指纹,
    位置变化才会重绘。真机核对:实体 state=closed → 卡上「全关」,随后 state=open → 「全开」。
- **内联控件与 `action_mode` 解耦**(2026-09-19 用户:「它的操作模式不应该影响它的内联样式的
    展示模式」):`action_mode` 只管**点主体**的行为(直接开关/打开详情/智能),内联控件与样式
    只看 `show_actions` + `inline_style` —— 旧代码 `action_mode==1` 时整块跳过内联(退化成
    居中卡),现已去掉该耦合;控制台预览同理(不再要求 `amPreview===0||2`),帮助文字也注明。
- **内联操作样式 `options.inline_style`**(2026-09-19 用户:「内联操作加个样式选择:只保留开关,
    或者显示详细控制栏;显示详细控制栏的时候把名称设置在图标的后面」):0/缺省=详细控制栏
    (旧配置行为不变,向后兼容)|1=只保留开关。控制台卡片编辑器里是「内联操作样式」单选
    (详细控制栏 / 只保留开关),`ic_home_layout.c` 解析+回写该键(控制台两处 options 白名单
    也要带上,否则保存时会丢)。
    - **详细控制栏**(`switch_only=0`):顶行 = [图标块][名称](名称 `TOP_LEFT` 于
      图标右缘+`IC_TILE_GAP`、竖向对齐图标中轴;过长用 `LV_LABEL_LONG_DOT` 截断,不压开关),
      控件行独占**底部整宽**(`bx0=MARGIN`、`box_w=cw-2*MARGIN`,比旧的"避开左下角名称"更宽
      → 滑条更长);状态文字(cover)留在左下角底轴。
      顶行变高后 `row_hits_head()` 逐行判矩形相交:空调**风速三档行**会压到顶行名称 →
      该行不排(模式行 x 范围在图标右侧、不相交,仍排),所以详细版式下空调是"模式 + 温度"两行。
    - **只保留开关**(`switch_only=1`):控件行全部不排,名称留在左下角底轴,状态由开关素材表达
      (有开关图 → 隐藏「已开/已关」)。无开关的域(cover/只读)退化为"只有名称/状态"。
    - 真机核对:`/api/uidump` 灯带(style=1)名称 (20,119)、开关 (250,19)、无控件行;
      客厅灯(style=0)名称在图标右侧、亮度/色温滑条整宽 (bx0=20/box_w=274)。
  - **控件底缘不得超过名称底缘**(2026-09-19 用户二次强调,`IC_TILE_ART_PAD 3` /
    `IC_TILE_KNOB_PAD 3`):
    - **滑条行**:标签用与名称**完全相同**的 `BOTTOM_LEFT(MARGIN,-FB)` 语义 → 同字体同底缘,
      墨迹逐行相同;滑条底缘取 `-FB-4`。
    - **knob 才是主犯**:本移植版 `lv_slider` 的 knob 尺寸 = 对象高 + **LV_PART_KNOB 的 pad**
      (不是 width/height 样式),主题默认 pad=6 → knob 26px、比 14px 轨道低 6px 探出名称底缘。
      收到 pad=3(knob 20px,仍够点按)后 knob 墨迹与名称墨迹同底;轨道中线比标签墨迹中线高 2px。
    - **图标钮行**(窗帘三键 / 空调温度·模式·风速行):底缘取 `-IC_TILE_ART_PAD`(3)。
      实测主题图按钮的墨迹 ≈ 对象框 ±1px(右上角开关素材墨迹反而比框小 11px,素材自带透明边距)。
    - 真机像素核对(打进 log 的 box 几何 + 截图取墨迹行):风扇卡 名称/风速标签/knob 墨迹底
      **同为 545**;风扇灯卡(两条滑条)名称 383、色温标签 382、knob 380 —— 全部 ≤ 名称底。
  - **右下角控件盒**:左缘 = 名称实测宽 + `IC_TILE_GAP`(盒宽 <120 时退化为满宽 + 上移一个
    名称行),右缘 `cw-20`、底缘 `ch`(= 卡底内 10px)。各域控件全部改吃盒坐标:滑条整行
    (标签 + 滑条)、窗帘三键右缘对齐、空调"温度行 + 模式行 + 风速行"自底向上堆叠。
  - **开关占位保护**:盒内**高于开关下缘**的行(空调模式/风速行)右缘退到 `sw_x-8`,
    开关下方的行(滑条/温度行)用满盒宽 —— 两种右缘常量化,任何卡高都不与开关相碰。
  - 真机几何核对(`/api/uidump`,316×150 卡,cw=314/ch=139,内容区原点 = 卡框 +1):图标块
    (20,12)、名称 (20,119)/底缘 137 = 控件盒底、开关 (250,19);客厅灯 bx0=84/盒宽 210、
    风扇灯 bx0=68/226、窗帘 bx0=68/226、风扇 bx0=68/226、客厅空调 bx0=100/194(hi 行 242);
    空调风速行 (120,33)-(221,62) 与开关 (250,19)-(293,62) 不相交、模式行下移后 (131,71) 用满盒;
    点按 +/− 实测 26°→27°→26°。
- **Web 控制台移动端适配**(2026-09-19,`ic_web.c` 内嵌页面):
  - **页签换行铺满**:≤992px 时 `.nav-tabs` 由"横向滚动"改 `flex-wrap: wrap`(手机 390px 下
    7 个页签 4+3 两行全可见;原来右侧 3 个页签被滚出屏外看不见),页签 `min-height: 38px` 便于点按。
  - **两端对齐的行内 flex 行统一允许换行**:老 markup(含 JS 现拼)里有十几处 inline
    `justify-content:space-between`,窄屏放不下时会把整页撑宽、右侧被切;用属性选择器
    `div[style*="justify-content:space-between"] { flex-wrap: wrap !important }` 兜底,
    溢出时按钮落到下一行(仍可点),不再丢内容。
  - 品牌行/版本徽标换行、卡片标题行换行、`.s1e-frame`(专属投屏 480×281)改
    `min(480px, 92vw)` + `aspect-ratio`,终端面板高 `min(640px, 68vh)`,toast 窄屏铺满,
    输入框 ≤640px 强制 16px(避免 iOS 聚焦自动放大)。
  - **排版设计器画布保持 1:1**:拖拽/落格数学写死 480×281(`layoutGridMetrics`/`pxToGridCell`),
    窄屏不缩放画布(否则落点会偏),改为横向可滚 + 提示条;手机上仍可用"位置微调/尺寸缩放"
    步进按钮编辑(纯按钮,无需拖拽)。
  - **页签深链**:`switchTab` 同步写 `location.hash`,`#screen/#editor/#ha_config/#settings/
    network/#system` 可直接打开/分享(也便于按页签做布局回归截图)。
  - **专属交互投屏 = 全屏 + 横屏优先**(2026-09-19):根因在 `setScreencastScale` —— 除
    `fit` 外直接写 `w = 760 × 档位`(115%→874、130%→988px),手机上远超屏宽,而弹层盒子
    只有 `96vw` → **画布撑爆屏幕**(且 JS 写的 inline 宽高会盖掉 CSS 的窄屏规则)。
    现在:所有档位先算可视区再夹一遍(`availW/availH` 用真实 DOM 量头部行高、横屏时再
    扣掉右侧操作列宽),窄屏下盒子 `100vw/100vh`(无圆角/无 padding 浪费)、竖屏显示
    "建议横屏"提示条、横屏时操作区并到画布右侧(画布从 464×272 提到 527×309);打开时
    调 `requestFullscreen()` + `screen.orientation.lock('landscape')`(都需用户手势,
    由按钮 onclick 触发;iOS 不支持锁屏向 → 只提示不强制),退出时解锁 + 退出全屏;
    `resize`/竖横屏切换会重算贴合。
  - **操控按钮做紧凑 + 上一页/下一页 + 横屏单列侧栏**(2026-09-19):侧栏原来是通栏大按钮
    (211px 宽 ×5 行)→ 先改两列网格(103×30),再按用户要求**横屏改单列**:横屏用 2×2 CSS 网格,
    左格 = 画布(跨两行 = **整高**),右格 = 一条 176px 窄栏竖排[头部(缩放/退出) → 5 个按钮
    (85×30,一列)];头部从画布上方挪进窄栏后画布不再被扣头高 → 844×390 横屏下画布
    527×309 → 577×338 → **628×368**(+38% 面积),窄栏从 132 收到定稿 176(画布是高度受限,
    加宽侧栏不占画布)。竖屏仍是画布下方两列网格(82×30)。新增 ⬅️ 上一页 / ➡️ 下一页
    (键盘 ←/→ 同效)。
  - **翻页手势必须逐点拖动**:`sendTouch` 的两点式(按下→抬起,中间无 move)在 LVGL 里
    被判定为**点按**——实测会点开按下位置那张卡片的详情弹窗而不是翻页;新增 `sendDrag()`
    逐点下发(40ms 步长,匹配设备侧触摸注入环 1 点/30ms),横移 640px。
  - **编辑器画布不再超出屏幕**(2026-09-19,用户「解决首页编辑功能展示超过屏幕的问题」):
    根因比普通溢出更隐蔽 —— 画布写死 480×281,在手机上让**移动端 shrink-to-fit 把整个布局
    视口撑成 518px**(`window.innerWidth` 实测 518),于是整页被压窄、右侧被切。修法分两层:
    ①**外框** `#editorCanvas` 用 CSS 约束(`width:100%; max-width:480px; aspect-ratio:480/281`)
    —— 首屏就不出现"比屏幕宽的元素",视口保持 390;②**内层** `#editorScaler`(480×281 逻辑空间)
    用 `transform: scale(z)` 等比缩放,z = 外框宽/480(390 手机上 ≈71%),组件/网格/背景图全部
    挂在内层(渲染仍在 480 空间算,落点语义不变)。指针坐标要折回逻辑空间:`pxToGridCell` 与
    `handlePointerMove` 的位移都除以 `g_editorZoom`;`resize`/切到编辑器页签都会重算贴合。
    实测(390×844):视口恢复 390、`scrollWidth==innerWidth`、无元素越出画布;缩放后**拖拽精度**
    用真指针验证:71% 缩放下左拖 200 显示像素 → 组件正好移动 2 格(200/0.708=282 逻辑 ÷156)。
    桌面端顺带把编辑区左列 500→540(480 画布 + 卡片内边距 48 = 528,500 会让画布顶出卡片)。
  - **天气磁贴内容整体居中**(2026-09-19,用户「天气居中显示,水平垂直都居中」):旧实现把太阳
    圆钉在距左边 14px(`sx = sun_r + 14`)、文本从 `tx = 2*sun_r + 30` 左对齐 → 整块内容偏左约
    65px(316×150 的卡里,内容中心 446 vs 卡中心 511);纵向只让太阳圆心落在 h/2,两行文本块
    自己还偏上。现在:①先建 label 并喂内容,量出两行真实宽高;②**太阳画进一个容器**(圆 + 8 射线
    容器内相对定位),整块可当单个对象移动;③以"太阳含射线外径 + 14px 间隙 + 文本块"为整体,
    水平/垂直都在磁贴内居中,两行文本再在文本块内互相对齐居中;④文本变化(25°→100°、城市名
    变长)后 `weather_tile_relayout()` 重算位置,不重建对象。
  - **详情弹窗控制改主题图标钮**(2026-09-19,用户「参照内联样式那个控制图标样式」):弹窗里的控制
    原来是文字大按钮("+温度"/"打开"/"关闭")与四格文字矩阵,和卡片内联控件两套观感。现在统一:
    新增 `panel_icon_btn()`(透明底 + `ic_theme_img_add` 主题图 + 金色描边 0xF1D25D 表选中/激活,
    与 `ic_ent_tile.c` 同一做法)与 `p_*_cb` 回调(user_data 打包"下标<<2 | 动作")——
    switch/light/fan → `control_switch_on/off`(96/80px,配一行状态提示);cover →
    `control_curtain_open/pause/close` 三键(64px 等距);climate → 模式行
    `control_ac_cool/warm/fan/dry`(54px,当前模式金边 + 金色中文模式名)、温度行
    `control_ac_turn_down/up` + 读数居中、风速行 `control_ac_speed_low/medium/high`
    (当前档金边)。旧的 `btn_ctl_cb/preset_cb/mode_cb/chg_temp_cb` 与 btnmatrix 已删。
    真机截图核对:空调(模式/温度/风速三行不重叠)、窗帘三键、风扇开关均与磁贴内联控件同风格。
  - **HA「服务连接设置」卡片补盒模型**(2026-09-19,用户「没有边距、跟其它样式不一致」):
    该块写的是 `class="card"`,而**全站并没有 `.card` 规则**(只有 `.glass-card`/`.slot-card`/
    `.screen-card`),于是它只拿到 inline 的渐变底与描边 → 无内边距、无圆角,和下面各分区不一样。
    改成 `class="glass-card"`(padding 20 / `--radius-lg` / backdrop-blur,窄屏 13px/14px),
    inline 的渐变与描边保留(覆盖底色)✓。顺带扫了一遍"用了但没定义"的类名:余下 `badge`
    自带 inline 样式,无其它裸容器。
  - 校验方式:Playwright(Chromium)+ `viewport=390×844 is_mobile` 真移动视口测
    `document.documentElement.scrollWidth == innerWidth`(全部页签 0 溢出、7 页签全可见)。
    注意 `chrome --headless --window-size=390` 在 Windows 上**最小只能到 500px**(窗口最小宽度),
    拿它验窄屏会把 500px 布局裁成 390 截图 → 误判"右侧被切"。
- **顶栏状态项:等宽 chip + 全居中 + 彩色抗锯齿图标**(2026-09-19,用户"图标不好看/看不清,
  布局不对称,状态值没居中"):
  - `ic_home_entry` 建的是 **96×42 等宽** chip(旧版 `LV_SIZE_CONTENT` 宽窄随内容 → 右区
    六个项间隙看着忽大忽小)。上行 `[图标+名称]` 整体居中、下行值 `LV_ALIGN_TOP_MID` 居中
    (旧版值从 `x=0` 左对齐、挂在图标左边);wifi/eth 的状态点改成固定位(值已居中,
    按"值宽+偏移"定位会随文本长度漂)。
  - 图标改由 **`app/gen_icons.py`** 生成 **20×20 `LV_IMG_CF_ALPHA_4BIT`**(PIL 8× 超采样 +
    LANCZOS → 抗锯齿);旧 `gen_icons.js`(16×16 1-bit ASCII art)已弃用标注保留。
    配色按项:温度琥珀/湿度青绿/PM2.5 天蓝/甲醛翠绿,WiFi 与有线**随在线态**绿/红
    (原先一律 CLR_TEXT_OFF 灰 → 小图标看不清)。PM2.5 的图案由"眼睛"换成三条波线(霾),
    PM2.5 图标键名 `ic_icon_eye`→`ic_icon_pm25`。
  - 建栏时立刻跑一次 `status_refresh_cb(NULL)`:否则联网/有线先显示建项占位的
    "未联网/未连接"(红),要等 2s 定时器才纠正。
- **有控件的卡:去重状态字 + 四角版式**(2026-09-19,用户"更整体、更对称"→"左上图标(不展示
  背景)/右上开关/左下名称/右下快捷控制"):"已关/已开"这类状态文字**只在卡上没有总开关图时
  保留**(有开关图时素材已表达 on/off,文字重复且把顶行挤成两行);无开关图的卡(cover 自带
  开/停/关三键)保留名称/状态两行。顶行中轴与四角版式的完整规则见上文
  「实体卡四角版式」(名称已从右上角移到左下角;空调温度行随之改在**控件盒内**居中,
  加减钮贴盒左右缘,不再贴卡边)。
- **实体卡点击语义 = web 下发 `action_mode`**(2026-09-19):0=点按直接开关(switch/light
  直接 toggle;climate/fan/cover 等无"直接"动作的域仍走详情)、1=点按打开详情、
  2=智能模式(区域判断,与 0 同样让内联控件承接点击)。**"详情"= 弹控制面板**
  (`ic_dashboard_entity_panel` → `dash_panel_open`,与仪表盘卡片同一套逐域面板),
  不再是整屏跳到"智能家居"页(用户报的"点击应该弹窗,而不是跳页")。面板/遮罩挂
  **root**(所有窗口的共同父,`ic_ui_root_get()` 实时取),因此在任意窗口都能弹在最上层;
  遮罩层序 = 窗口 < 遮罩 < 面板(原实现把遮罩 move 到底 → 不暗化、点不到),关闭时
  面板与遮罩一起删,并注册 `LV_EVENT_DELETE` 钩子置空全局,防父容器销毁后悬垂。
- **HA 控制 data 约定 = 键值片段**(2026-09-19 修复静默失效):`control_remote` 拼
  `{"entity_id":"…",<data>}`,所以 data 只能是 `"temperature":27` 这种**不含外层花括号**
  的片段(与 `/api/ha/control` 的 data 字段一致)。磁贴内联控件早先传的是完整对象,
  拼出来是 `{"entity_id":"…",{"temperature":27}}` → HA 400:亮度/色温/风速/温度/模式/
  风速档**全部静默无效**(只有不带 data 的开关、窗帘三键是好的)。现两边都规范为片段写法,
  `control_remote` 另做容错(带括号自动剥一层)。
- **图源缓存引用计数**:键 `(key,w,h,cover)` → dsc;交给 `lv_img` 时 refs++,
  对象 `LV_EVENT_DELETE` 时 refs--;evict / `ic_theme_release_all` 只动 refs==0 的条目
  (仍被引用的条目置 dead,最后一个引用消失才 free)—— 杜绝"释放早于 lv_img 销毁"的 UAF。
- **刷屏拷贝 4 像素/轮**(`lv_port_disp.c`):32bit 画布 → 24bit 硬件图层原来逐字节写
  (≈7M px/s)。改成"4 次 32bit 载入 → 3 次 32bit 存储"(12B = 4×RGB,行首补对齐),
  实测 ≈20M px/s;这一条原占一帧的一半以上。
  **行首补齐的像素数 = `dst&3`**(不是 `(4-(dst&3))&3`);补错会让 32bit 存非对齐,
  ARMv5 静默旋转字内字节 → 4 像素周期的假色(见上条"文字背后有绿块")。
  改动这段拷贝后必须跑 `IC_FLUSHCHK=1` 回读自检(mism 必须全 0)才算过。
- **翻页吸附 160ms + 短滑即切页**(`ic_home.c`):吸附动画自插值 160ms ease-out
  (LVGL 内建 scroll 动画写死 200–400ms,`lv_obj_scroll.c` 的 `SCROLL_ANIM_TIME_MIN/MAX`,
  本机一帧 60–80ms,400ms 要硬渲染 6+ 帧,观感拖沓)。
  翻页判定以**当前已提交页** `s_dots_last` 为基准:位移超过 `IC_SWIPE_MIN`(40px,
  ≈4% 页宽)就按方向翻一页 —— 旧逻辑是"四舍五入最近页",必须滑过半页宽(≈486px)
  才换页,短滑一律弹回;现在轻轻一划即切,阈值只用于挡掉点按时的手指抖动
  (30px 内不动,50px 起生效,真机实测)。点圆点跳页同样提交 `s_dots_last`。
- **磁贴子对象按"内容区"定位**(`ic_layout.c` / `ic_ent_tile.c`):`lv_obj_create` 建的
  tile 会吃默认主题 `card` 样式,实测 pad=20(+1px 边框),而子对象的 `lv_obj_set_pos`/
  `lv_obj_align` 都以**内容区**为原点 —— 于是 tile_decor 的设计坐标(图标块 20/22、
  标题底 -42/-14)整体内缩 21px,ic_ent_tile 按"整卡高"算的控件(滑条/温度行/窗帘三键)
  整体下移一个 pad,被卡框裁掉(用户报"控制元素从卡片底部溢出来")。修法:
  `tile_make` 里 `pad_all=0`,ic_ent_tile 用 `cw/ch = 内容区宽/高` 当坐标基准并**按控件块
  自身高度**设门限(如空调三行 = 106 + 名字/状态 66 → `ch>=172` 才排风速行)。
- **抓帧缩放不做逐像素除法**(`ic_capture.c`):ARMv5 无硬件除法,原来整帧 60 万次
  `(ox*sw)/dw` 全在 `ic_capture_lock` 里跑,把刷屏堵住(实测 `/api/snap` 期间
  `disp_flush` 被卡 1.1s)。改增量累加,输出逐像素不变。

## 5. 调试钩子

- `main.c` 崩溃探针把 SIGSEGV 转成串口一行(含 PC 所在模块+偏移+低配栈回溯)。
- **`IC_PERF=1` 渲染探针**:每秒一行 `[perf] flush=.. px=..K flush_ms=..(copy=..)
  gap_ms=.. maxflush=.. maxgap=..`,滑动中每 200ms 一行 `[swipe] scroll/end x=..`
  (`lv_port_disp.c` / `ic_home.c`,默认关闭,零开销)。
- **`IC_FLUSHCHK=1` 落屏自检**(`lv_port_disp.c`):每次 flush 后按"期望 3 字节形式"
  逐像素回读比对,打印 `[flushchk] area=.. WxH mism=N first=(x,y) panel=[..] buf=[..]`。
  任何改 `disp_flush` 拷贝/对齐的改动都必须跑它,mism 全 0 才收工(见 §4 绿块结案)。
- **`/api/frame?rect=x,y,w,h[&src=draw]`**(`ic_capture.c`):直读指定矩形的原始像素
  (屏上 GUI 帧缓冲 / `src=draw` 取 LVGL 绘制缓冲),不做差分与编码 —— 像素级取证的唯一手段。
- **`/api/uidump`**:整屏对象树文本(绝对坐标 + 每层 bg_opa/bg_color/圆角/文本/HIDDEN),
  用来回答"这块区域是谁画的"。
- **`GET /api/monitor`**:监控屏诊断一行文本(当前镜头/源 + `rtspc` 状态/codec/fps/包数 + `vdec` open/输出格式/字节序判定/首帧几何 pitch·data_size/帧数)。
- **`POST /api/monitor`**:`{"open":1,"lens":N}` 远程唤起监控屏并切镜头(异步,UI 线程执行);`{"snap":1}` 远程抓拍;
  `{"file":"/tmp/x.264","fps":10,"vdec":"argb|yuv","sc":0|1}` **诊断态**:把本地裸流(H264/H265 或 JPEG)当监视画面回放,在没有摄像头/远端源时验证"硬解 → 屏显 → 抓拍"这条链。
- `ic_log.c`:分级日志,重定向可到 `/tmp/ic.log`。
- `intercom/tools/*.py`:真机运维(串口/网络)小工具。