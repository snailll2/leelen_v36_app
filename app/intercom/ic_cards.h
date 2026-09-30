#ifndef IC_CARDS_H
#define IC_CARDS_H

/* =========================================================
 *  ic_cards - HA 设备卡片配置(移植 Aqara s1e ha_cards.json)。
 *
 *  数据文件 /etc/config/intercom/ha_cards.json,沿用 s1e 卡片 schema:
 *    [ { "id":..., "entity_id":"switch.xxx", "name":"客厅灯",
 *        "type":"switch", "icon":"light", "area":"客厅" }, ... ]
 *  仅 ic_entity 引擎 / ic_web / ic_settings 读写;手写扁平 JSON,
 *  无第三方库,字符串内不出现未转义 '}'。
 * ========================================================= */

#define IC_CARDS_PATH_DEV  "/etc/config/intercom/ha_cards.json"
#define IC_MAX_CARDS       8          /* 屏上 dashboard 卡片上限(7" 屏 2 页可容纳) */

typedef struct {
    char id[40];         /* 卡片唯一 id(时间戳派生) */
    char entity_id[160]; /* HA 实体 id,如 switch.leelen_dnd */
    char name[64];       /* 显示名(友好名) */
    char type[24];       /* 域: switch/light/cover/climate/fan/sensor/... */
    char icon[72];       /* 图标 key(mdi 名 / LV_SYMBOL 名 / 主题图 key <key>_nor|control_*) */
    char area[32];       /* 房间/区域 */
} ic_card_t;

/* 从数据文件载入卡片表;返回卡片数(未配置=0) */
int ic_cards_load(void);
int ic_cards_save(void);
int ic_cards_count(void);
const ic_card_t * ic_cards_get(int i);
const ic_card_t * ic_cards_find(const char * entity_id);  /* 无则 NULL */

/* 增/删卡片;成功后落盘。返回 1=成功/已存在,0=失败。 */
int ic_cards_add(const char * entity_id, const char * name,
                 const char * type, const char * icon, const char * area);
int ic_cards_del(const char * entity_id);

#endif /* IC_CARDS_H */