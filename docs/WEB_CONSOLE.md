# WEB_CONSOLE — Web 控制台生成管线 + /api 一览

## 1. 生成管线(重要)

`app/intercom/web/index.html` 不是手写的 —— 它由 **Aqara S1E 面板原厂控制台**裁剪而来:

```
intercom/s1e_web/index.html          ← S1E 原厂 HTML(7050 行工作副本,仅作裁剪源)
        │  make_s1e_intercom.py      ← 裁剪脚本:锚点(唯一子串)手术,非行号
        ▼
intercom/web/index.html              ← 成品(设备 HTTP 服务直接吐给浏览器)
        │  gen_ic_web_index.py       ← 把 index.html 转成 C 头(IC_WEB_INDEX),打进 ic_web.c
```

裁剪表(用户确认):保留 状态栏 header / 投屏+触控 / 屏幕卡片(改门禁记录)/
HA 服务连接(改 /api/ha_cfg)/ 资源监视+重启(改 /api/stat、/api/act)/ 通知中心 /
布局编辑器(纯 Web localStorage);新增 WiFi/eth 联网页;**裁掉** HomeKit / Aqara 云 / OTA /
备份 / 终端(exec_cmd)/ 出厂恢复 / DND / PIN / 动效实验室 / YAML 集成 等。

**许可注意**:成品页面保留 Aqara 前端框架/样式(衍生作品),发布前按 `NOTICE` 处理。

改法:改 `s1e_web/index.html`(源)→ 重跑 `make_s1e_intercom.py` → 跑
`gen_ic_web_index.py` 再编译 app,即可热更控制台。

## 2. 设备 HTTP 服务(ic_web.c)

- 端口:`IC_HTTP_PORT` = **80**(默认);并行 Socket 处理,大 JSON 分片收发;
  `SO_RCVTIMEO=3s` 防空闲连接拖死整服务(旧版被空闲连接挂住的教训)。
- 借用 `lodepng` 做 PNG 编码(投屏截图),与 LVGL 的 `LV_USE_PNG` 解耦(`#if 1` 独立编译)。

## 3. /api 一览(24 条)

| 路由 | 方法 | 说明 |
|---|---|---|
| `/api/version` | GET | 版本/序列号 |
| `/api/state` | GET | 设备运行态聚合 |
| `/api/stat` | GET | 资源监视(CPU/内存/温度…) |
| `/api/act` | POST | 动作(解锁/重启/恢复出厂/设置密码…)见 `ic_common.h enum ic_action_type` |
| `/api/frame` | GET | 投屏整帧:res=2 → 硬件 JPEG 整帧(11–23KB);res0/1 → 原始 png | 
| `/api/snap` | GET | 抓拍快照 |
| `/api/touch` | POST | 触控注入(从网页点屏) |
| `/api/screen` | GET/POST | 屏幕开关/亮度 |
| `/api/backlight` | GET/POST | 背光(PWM0)duty 控制 |
| `/api/cameras` | GET | 摄像头列表 |
| `/api/records` | GET | 门禁呼叫记录 |
| `/api/records/clear` | POST | 清记录 |
| `/api/ha_cfg` | GET/POST | HA 连接配置(token/url) |
| `/api/ha/entities` | GET | HA 全量实体(注册表,搜索/浏览) |
| `/api/ha/control` | POST | 实体控制(call service) |
| `/api/entities` | GET | 同注册表(别名) |
| `/api/cards` | GET/POST | 卡片/子卡模型(增删改) |
| `/api/home_layout` | GET/POST | 首页布局 JSON(热更主页) |
| `/api/statusbar` | GET/POST | 状态栏编排(show_wifi/show_eth/show_bell + 环境项绑实体) |
| `/api/wifi/status` | GET | wlan 状态(SSID/band/sec/rssi…格式 `SSID=..` ) |
| `/api/wifi/scan` | GET | 扫网(`ssid\|sig\|freq\|sec`) |
| `/api/wifi/connect` | POST | 连接指定 AP(自动保存+断网续联) |
| `/api/eth/cfg` | GET/POST | 有线配置 |
| `/api/eth/status` | GET | 有线 link/ip |

> 定义于 `ic_web.c` 路由表;响应 JSON 字段随版本演进,以设备实测为准。

## 4. 前端要点(自研替换时的契约)

- **投屏**:浏览器轮询 `/api/frame`(或 `/api/snap`),触控 `POST /api/touch`
  (填充 ring buffer,并发安全);整帧 JPEG 模式对 1024×600 屏 ≈11–23KB/帧。
- **布局编辑**:前端在 localStorage 拼 layout JSON,保存时 `POST /api/home_layout`
  → 设备落盘 + 置脏 → 主页 lv_timer 重建热更。
- **状态栏**:`POST /api/statusbar` → `ic_cfg_stbar_set` 持久化到
  `/etc/config/intercom/statusbar.json`;环境项支持绑定任意 HA 实体 id(空则回落子串搜索)。
- 权限:默认 `admin/admin`(ic_common.h)。