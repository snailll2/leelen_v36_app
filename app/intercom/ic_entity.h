#ifndef IC_ENTITY_H
#define IC_ENTITY_H

#include "ic_cards.h"

/* =========================================================
 *  ic_entity - 通用 HA 实体引擎(移植 Aqara s1e ha_daemon 核心)。
 *
 *  单进程融合版:引擎跑在一个后台线程(akt/anyka 线程),实体状态
 *  放内存(替代 s1e 的 /tmp/ha_entity_<slot>.json 槽文件),Dashboard/
 *  Web 通过 getter 只读轮询,零闪存、无 IPC。
 *
 *  职责:
 *    - 注册表:cards(ha_cards.json)+ 本机 leelen 实体,按 entity_id 去重;
 *    - 展示:每实体 round-robin REST GET /api/states/<id> 拉状态 + WS
 *      state_changed 推送(同源 reducer 一份解析共用);
 *    - 控制:远端实体由 UI/Web 经 ic_entity_control 按域发 REST POST;
 *      本机实体由 WS call_service 反向驱动 ic_action;
 *    - 上报:本机实体脏扫描 POST 回 HA(<300ms 双向)。
 * ========================================================= */

#define IC_MAX_TILE_ENT    24
#define IC_MAX_REGISTRY    (IC_MAX_CARDS + IC_MAX_TILE_ENT)

/* 全量 HA 实体自动发现池:引擎启动/周期 GET /api/states 批量拉入,供 Web
 * 全览浏览/搜索/控制(屏上 dashboard 仍走 g_ents 精选卡)。1591 个量级。 */
#define IC_MAX_POOL        2048

#define IC_ENTITY_LOCAL_UNLOCK  "switch.leelen_unlock"
#define IC_ENTITY_LOCAL_DND     "switch.leelen_dnd"
#define IC_ENTITY_LOCAL_RING    "switch.leelen_ring"
#define IC_ENTITY_LOCAL_CALL    "sensor.leelen_call_state"

typedef struct {
    char entity_id[160];
    char domain[24];     /* switch/light/cover/climate/fan/sensor/... */
    char friendly[64];   /* 显示名 */
    char icon[24];
    char area[32];
    int  is_local;       /* 1=本机 leelen 实体(走 ic_action,不外拉) */
    int  is_card;        /* 1=上 dashboard 卡片 */
    int  enabled;        /* 1=参与轮询/展示 */

    /* ---- 实体状态(engine 线程写,UI 只读轮询) ---- */
    int  is_on;          /* 0/1(off/unavailable/unknown/none→0) */
    char state[64];      /* 原始 state 串(HA 的汉语长状态如"未来2小时不会下雨"需 ≥64) */
    int  temp, cur_temp; /* climate 目标/当前温度(整度) */
    int  mode;           /* climate:0 cool 1 heat 2 fan_only 3 dry */
    int  bri, cct;       /* light:亮度 0..100 色温 0..100 */
    int  pos, speed;     /* cover 位置 / fan 档位 0..100 */
    char unit[16];
    int  dirty;          /* 状态最近更新过(UI 据此重绘) */
} ic_entity_t;

/* 启动引擎(ic_main 装配;后台线程,配置好 URL/token 后自动连) */
void ic_entity_start(void);

/* 只读访问(engine 线程持有写锁语义为单线程,UI/Web 读共享) */
int  ic_entity_count(void);
const ic_entity_t * ic_entity_get(int i);
int  ic_entity_lookup(const char * entity_id);     /* -1 未注册 */
int  ic_entity_is_ha_connected(void);              /* 1=WS 已连上 HA */
int  ic_entity_card_count(void);                   /* 上卡的实体数 */

/* ---- 全量自动发现池(Web 全览/搜索/控制) ---- */
int  ic_entity_pool_count(void);
const ic_entity_t * ic_entity_pool_get(int i);
int  ic_entity_pool_lookup(const char * entity_id); /* -1 不在池 */

/* 控制远端/本机实体:按 domain 发服务请求。
 * service: turn_on/turn_off/toggle/set_temperature/set_brightness/...
 * data:   可选 JSON 附加字段(如 {"value":50}),NULL 表示无。
 * 异步执行,不阻塞调用线程。返回 1=已发起。 */
int  ic_entity_control(const char * entity_id, const char * service,
                       const char * data_json);

/* 触拍当前状态快照(本机实体 Chroma 上报用,非必需)。 */
void ic_entity_sync_init(void);   /* 在 ic_main 装配时调用:注册本机实体 */

#endif /* IC_ENTITY_H */