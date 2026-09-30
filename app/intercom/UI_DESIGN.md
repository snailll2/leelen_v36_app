# 立林 AK3760E 室内机 —— 对讲机 UI 设计(1024×600)

> 落点:B 方案 = AnyCloud37E Linux + LVGL v8。显示走 AK37E VO 硬件图层(`anyka_gui_info.vir_addr`),
> 触摸走 `/dev/input/event0`(GT911→goodix)。本设计参照 **`AqaraS1E-GUI-app` standalone APP** 的
> 数据驱动模式(JSON 布局 + 主题 + 二进制资源 + 后端 Web 控制台),渲染引擎换成 LVGL,屏幕换成 1024×600 横屏。

---

## 1. 参考机制(standalone APP 的可复用结论)

| 概念 | 参照项目做法 | 我们在 B 的落法 |
|---|---|---|
| **布局描述** | `layout_*.json`: `grid(cols,rows)` + 组件数组 `{type,col,row,w,h,style}` | 同一份 JSON 布局规范;由 `ic_layout` 解析成 LVGL 对象,坐标 = 网格 * 单元格尺寸(随 1024×600 缩放) |
| **主题** | 主题 JSON 存配色/字体;字体/数字/图标/动效都是 `.bin/.rgba/.anim` 二进制(mmap) | `ic_types.h` 定义主题色板;LVGL `lv_style` 承载;中文字体用 `font_opposans_12/15.bin` 类似机制 |
| **渲染引擎** | 自研 C 直写 `/dev/fb0` | LVGL(官方示例就是 LVGL,省一半工作量,AK37E 路线已验证) |
| **Web 控制台** | `index.html`(单文件 SPA)+ `api.cgi`(REST/CGI): 实时投屏、可视化布局编辑、设置、OTA | `intercom/web/` 移植同思路:`index.html` + `api.cgi.c`,走轻量 httpd |
| **所见即所得编辑** | 屏幕端拖拽画布 + Web 端布局编辑 | 先做 Web 端布局编辑(复用 JSON 格式),屏幕端 WYSIWYG 后置 |

---

## 2. 窗口地图 / 功能地图(来自原厂 app 逆向,LVGL 重写目标)

| 窗口 id | 名称 | 说明(逆向依据) | 优先级 |
|---|---|---|---|
| IC_HOME | 主页/主屏 | 时间 + 状态栏 + 功能宫格入口 | P0 |
| IC_TALK | 对讲 | 与门口机/副机双向对讲,实时画面 + 开锁/接听/挂断 | P0 |
| IC_MONITOR | 监控 | 门口机 1..6 切换,实时画面 | P0 |
| IC_ELEVATOR | 梯控 | 电梯 1..N 楼层/联动(elevator_window) | P1 |
| IC_ALARM | 报警 | defense/disarm/security:有线防区 01-16、居家外出、胁迫撤防 | P1 |
| IC_RECORD | 记录 | 呼叫记录 / 报警记录 / 抓拍缩略(callrecord/alertrecd/monlist_record) | P1 |
| IC_SETTINGS | 设置 | 设备信息/显示/声音/语言简繁/免扰/黑名单 | P1 |
| IC_ENG | 工程 | 工程调试(密码 999999),平台/管理机/物业中心地址 | P2 |
| IC_LOCK | 待机锁屏 | 微光时钟 + 快捷对讲 | P2 |

**口令记忆**:工程密码 `999999`,用户密码 `123456`(原厂默认,config 未被改)。

---

## 3. 主屏 1024×600 线框

```
+------------------------------------------------------------------+
|  10:24  星期五 2026-09-09                    状态栏:网络/信号/时间 |
|        [ 状态区: 时间大钟(左) · 天气/日期(右) ]                  |
+------------------------------------------------------------------+
|                                                                  |
|   +---------+ +---------+ +---------+ +---------+                |
|   | 📞 对讲  | | 📹 监控  | | 🛗 梯控  | | 🚨 报警  |   (宫格 4 列) |
|   +---------+ +---------+ +---------+ +---------+                |
|   +---------+ +---------+ +---------+ +---------+                |
|   | 📖 记录  | | ⚙️ 设置  | | ✋ 免扰  | | 🔑 开锁  |  (多加一列)  |
|   +---------+ +---------+ +---------+ +---------+                |
|                                                                  |
+------------------------------------------------------------------+
|  快捷底栏: 开锁 ⏻  对讲 ⏻  静音 ⏻  (单键触发)                    |
+------------------------------------------------------------------+
```

- 尺寸基准:1200×1040 算不出来——直接 **1024 宽 / 600 高,RGB888,LANSCAPE**。
- 宫格:4 列 × 2 行 = 8 块,每块约 `(1024-padding)/4`。顶部状态栏约 48px,底部快捷栏约 56px,中间宫格区占满余下。
- 比参照项目(480 竖屏宫格)更宽,所以用 **4 列横排**(而不是 3×3 竖排),更符合对讲机横向触屏。

---

## 4. 配色主题(初版 dark_modern,待实际屏校色)

| Token | 值 | 用途 |
|---|---|---|
| `CLR_BG` | `#0B0F14` | 主背景(深) |
| `CLR_SURFACE` | `#161B22` | 卡片底 |
| `CLR_BORDER` | `#2A313C` | 卡片描边 |
| `CLR_PRIMARY` | `#38BDF8` | 主色(开锁/选中) |
| `CLR_ACCENT` | `#F59E0B` | 强调(报警/待处理) |
| `CLR_TEXT_ON` | `#F1F5F9` | 正文亮字 |
| `CLR_TEXT_OFF` | `#94A3B8` | 次要文字 |
| `CLR_DANGER` | `#EF4444` | 危险/断开 |
| `CLR_OK` | `#22C55E` | 在线/接通 |

---

## 5. 布局 JSON 规范(立林版,`ic_layout` 解析)

```json
{
  "version": 1,
  "theme": "dark_modern",
  "default_screen": "home",
  "panels": [
    {
      "id": "home",
      "grid": {"cols": 4, "rows": 2, "gap": 16, "pad": 20},
      "topbar_height": 48,
      "bottombar_height": 56,
      "components": [
        {"type": "tile",  "icon": "talk",     "label": "对讲", "col": 0, "row": 0, "w": 1, "h": 1, "action": "goto:talk"},
        {"type": "tile",  "icon": "monitor",  "label": "监控", "col": 1, "row": 0, "w": 1, "h": 1, "action": "goto:monitor"},
        {"type": "tile",  "icon": "elevator", "label": "梯控", "col": 2, "row": 0, "w": 1, "h": 1, "action": "goto:elevator"},
        {"type": "tile",  "icon": "alarm",    "label": "报警", "col": 3, "row": 0, "w": 1, "h": 1, "action": "goto:alarm"},
        {"type": "tile",  "icon": "record",   "label": "记录", "col": 0, "row": 1, "w": 1, "h": 1, "action": "goto:record"},
        {"type": "tile",  "icon": "settings", "label": "设置", "col": 1, "row": 1, "w": 1, "h": 1, "action": "goto:settings"},
        {"type": "tile",  "icon": "dnd",      "label": "免扰", "col": 2, "row": 1, "w": 1, "h": 1, "action": "toggle:dnd"},
        {"type": "tile",  "icon": "unlock",   "label": "开锁", "col": 3, "row": 1, "w": 1, "h": 1, "action": "action:unlock"}
      ]
    }
  ]
}
```

**适配不同分辨率屏** = 只改 `panel.width/height`(或顶层 target 尺寸),网格/托盘自动缩放 —— 这正是参照项目能换屏的关键,原样保留。

---

## 6. 工程结构(`intercom/`)

```
intercom/
├── UI_DESIGN.md            # 本文件
├── ic_types.h              # 窗口枚举、主题色板、公共宏(ANYKA 分辨率)
├── ic_layout.h/.c          # JSON 布局 → LVGL 对象(网格计算,适配分辨率)
├── ic_ui.h/.c              # 窗口状态机:IC_*_ACTIVE 当前屏 + 切屏 ic_ui_switch(id)
├── ic_home.c               # 主页/主屏(宫格)
├── ic_talk.c               # 对讲
├── ic_monitor.c            # 监控(屏上摄像头实时预览:ic_preview ARGB8888 → lv_img + lv_timer)
├── ic_preview.h/.c         # 屏上预览:vi NV12 → ARGB8888(最近邻缩放,B,2:1 → 640x360),LVGL 32bit 颜色布局
├── ic_settings.c           # 设置/工程(屏上 WiFi 扫描/连接/状态)
├── ic_lock.c               # 待机锁屏
├── ic_config.h/.c          # 持久配置(HA cfg:host/port/token/enabled → /etc/config/intercom/ha_config.json)
├── ic_action.h/.c          # 动作层:switch 状态位 + 脏标记 + 快照(UI 与 HA daemon 汇合点)
├── ic_ha.h/.c              # HA WebSocket 守护(鉴权/订阅 call_service/ping/断线重连/状态上报)
├── ic_web.h/.c             # 内嵌 HTTP :8080 管理页(/) + REST(ha_cfg/state),单文件 SPA
├── ic_placeholder.*        # 非 P0 窗口占位(返回主页)
├── ic_wifi.h/.c            # WiFi 联网:wifi_driver.sh+wpa_cli+udhcpc;scan/connect/status(供 ic_settings 与 ic_web 复用)
├── ic_eth.h/.c             # 有线 eth0 配置:ifconfig/udhcpc/route;DHCP/静态 IP 持久化到 /etc/config/intercom/eth.conf
└── CMake 集成              # CMakeLists file(GLOB_RECURSE intercom/*.c)
```

说明:首次以**可编译、可上屏、可切屏**为目标(P0:HOME/TALK/MONITOR + 切屏状态机),
再逐屏补 P1/P2 与 Web 后台。UI 与业务(对讲/监控音视频,任务#9-#12)解耦:UI 只发
`action:unlock` 等事件,由 `ic_main`/业务层消费。

---

## 6.5 迁移范围(用户明确:整套迁移,不止布局)

> 2026-09 定案:B 方案要**整套照搬** AqaraS1E standalone APP 的能力,不只是 UI 布局,还包括:

| 参照模块 | 参照角色(SSD202D) | 我们迁移(立林 AK37E Linux) | 落点文件 |
|---|---|---|---|
| `s1e_standalone_app` | 原生 C 渲染 + 手势 + 布局 JSON + WYSIWYG | LVGL 渲染 + 布局 JSON + 切屏状态机(已完成骨架) | `intercom/ic_*.c` |
| `ha_daemon.c` | HA 原生 WebSocket 双向控制 | **移植为 `ic_ha_daemon`**:连 HA websocket、鉴权、订阅 `call_service`、20s ping、断线 100ms 重连、实体状态双向上报 | `intercom/ic_ha.c/h` |
| `api_cgi.c` + `index.html` | Web REST + 单文件 SPA 管理台 | **已内嵌 `intercom/ic_web.c`**:监听 :8080,`/`(管理页)、`GET/POST /api/ha_cfg`、`GET /api/state`,已接线进 `ic_main_init()`(WYSIWYG 投屏/布局编辑为 follow-on) | `intercom/ic_web.c/h` |
| `ha_cards.json`/`ha_config.json` | HA 配置持久化 | `intercom/ic_config.c`(URL + 长期访问 Token + 实体清单) | `intercom/ic_config.c/h` |
| 三路继电器 (ubus switch) | 物理输出 | **映射为对讲机可控面**:门锁开锁、免扰/静音、振铃音量(具象化到 home assistant switch.*) | `intercom/ic_action.c/h` |
| OTA (`version.json`+`fetch_https.sh`) | 在线升级 | 后置(先做本地 Web 升级,OTA 通道待定) | — |

### HA 控制到对讲机的接口映射(核心)

参照项目 HA 控制的本质 = **一台低功耗 WebSocket 客户端**:连 HA → 订阅 `call_service`(网页/App/自动化点开关) → 转发到本地执行器 → 再反向把本机状态 POST 回 HA。

对讲机上,本地执行器不再是"继电器",而是对讲机真正能被控制的功能(拟按此建对象,用户可再增减):

| HA 实体(拟) | domain | 动作 | 状态来源 |
|---|---|---|---|
| `switch.leelen_unlock` | switch | 开/闭 → 触发门锁开 | 手动开/关入 HA state |
| `switch.leelen_dnd` | switch | 免扰开关 | UI 切换 → 上报 |
| `switch.leelen_ring` | switch | 振铃静音 | UI 切换 → 上报 |
| `sensor.leelen_call_state` | sensor | 正在呼叫/对讲中 | 业务层写入 |

**接线原则(与参照项目一致)**:
- HA `call_service` 事件 → ic_ha 解析实体 → `ic_action`(开锁/免扰)→ 硬件或业务层;
- 屏幕触摸(UI 事件 `action:unlock` 等)→ ic_action → 同时 **100ms 高频扫描 + 0.05s POST** 回 HA(沿用 `/tmp/states_updated` 中断标记思路,让 UI 与 HA 双向延迟 <300ms);
- `ha_config.json` 存 `{url, token}`,Web 后台可改并热重载。

**与 Ledlen 云端的关系(重要澄清)**:这套 HA 控制是**独立的本地网桥**,不冲突、不依赖立林 MQTT 云。
对讲机原有的立林云对讲/门禁(AES-MQTT `rd.iot.leelen.com`)照样跑;HA 控制 = 额外开一扇本地智能家居集成门,
把"开锁/免扰/振铃"暴露给 Home Assistant。两者独立并存。

---

## 8. 与接入无关的驱动结论(回答"需要驱动支持吗")

**不需要新写驱动。** 需要的底层 BSP 驱动(屏/LCD、触摸 GT911、VO 图层、TDE 加速)已在
任务#5 适配、#6 编译通过;LVGL 的 `lv_port_disp.c`(VO 图层)与 `lv_port_indev.c`(`/dev/input/event0`)
已把驱动封装好。UI 工程只改 `ak37e/vo.h` 分辨率宏到 1024×600(已完成)。
唯一的"驱动数据缺口"是 GC4653/5268 sensor 寄存器初始化序列 —— 影响对讲/监控出画面,不影响 UI 上屏。