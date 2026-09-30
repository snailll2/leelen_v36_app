#ifndef IC_CONFIG_H
#define IC_CONFIG_H

#include <stddef.h>   /* size_t(ic_cfg_stbar_serialize 参数) */

/* 本机持久配置统一落在 CONFIG 分区(/etc/config, jffs2 可写),挂在
 * 子目录 intercom/ 下 —— 与只读 ROOTFS(/etc/intercom 不存在)区分。
 * 写文件前调用 ic_cfg_dir_ensure() 确保目录存在。 */
#define IC_CFG_DIR "/etc/config/intercom"
void ic_cfg_dir_ensure(void);

/* HA 连接配置(参照项目 ha_config.json)。默认常量可用,Web 后台可改并热重载。 */
typedef struct {
    char host[64];       /* HA 主机(IP 或域名,不含端口) */
    int  port;           /* 8123 */
    char token[256];     /* 长期访问令牌(Long-Lived Token)。原 [128] 会截断完整
                          * JWT(~219 字符)去掉签名段 → HA 回 auth_invalid
                          * "Invalid access token"(2026-09-13 实测)。256 足够。 */
    int  enabled;        /* 1 = 启用 HA 守护 */
} ic_ha_cfg_t;

const ic_ha_cfg_t * ic_cfg_ha(void);
void ic_cfg_ha_set(const ic_ha_cfg_t * c);   /* 应用新配置(ic_ha 读到变更即重建连) */

/* 工程配置(工程屏 999999,UI_DESIGN.md §2 IC_ENG):本机编码 + 平台/管理机/物业中心地址 */
typedef struct {
    char code[32];       /* 本机地址 = 系统编码(非 IP;设置屏「本机地址」项,可编辑) */
    char platform[64];   /* 平台服务器 */
    char mgmt[32];       /* 管理机地址 */
    char estate[64];     /* 物业中心地址 */
} ic_eng_cfg_t;

const ic_eng_cfg_t * ic_cfg_eng(void);
void ic_cfg_eng_set(const ic_eng_cfg_t * c);   /* 持久化到 /etc/config/intercom/eng.json */
#define IC_ENG_CFG_PATH_DEV IC_CFG_DIR "/eng.json"

/* 监控门禁(门口机)配置(设置屏「监控」/ Web 监控 tab 维护多个门口机号码;
 * 持久化到 /etc/config/intercom/cameras.json)。监控屏左侧按钮列在此列间切换。
 * 本设备无摄像头 → 条目是门口机号码(num=0006-0001)而非 HA camera/rtsp。 */
#define IC_CAM_MAX      40    /* 2026-09-29 全 B 段扫段 34 台门禁入册,留余量 */
#define IC_CAM_NUM_LEN  16
#define IC_CAM_NAME_LEN 32
#define IC_CAM_IP_LEN   24
#define IC_CAM_FROM_LEN 16
typedef struct {
    int  count;                          /* 已配置门禁数(≤ IC_CAM_MAX) */
    struct {
        char num[IC_CAM_NUM_LEN];        /* 门口机号码 0006-0001 */
        char name[IC_CAM_NAME_LEN];      /* 显示名,如 单元门(可空 → 显示 num) */
        char ip[IC_CAM_IP_LEN];          /* 门口机 IP(可空 → 走发现;2026-09-28) */
        char from[IC_CAM_FROM_LEN];      /* 发起者(From)号码,可空=用本机码;跨域门禁配 <对端域>-9999 */
    } door[IC_CAM_MAX];
} ic_cam_cfg_t;

const ic_cam_cfg_t * ic_cfg_cam(void);
/* 去重(按 num)更新或新增,成功返回 1:
 * 已存在 → name 非 NULL 且非空才覆盖;ip 按 ip 规则(见下)。
 * 不存在 → 新增(name/ip 可空;ip 留空时按编号走 6789 明文自动发现,见 ic_addr_discover_plain)。
 * ip 规则:NULL=不动(更新)/留空(新增自动发现);""=清空;其余必须是合法点分 IP,非法返回 0。
 * ip 变化会同步进 ic_addr 静态解析表(ic_addr_set),监控/解锁各处 ic_addr_ip 直接生效。
 * from 规则:NULL=不动/留空;""=清空;其余须形如 NNNN-NNNN(非法返回 0)。 */
int  ic_cfg_cam_add(const char * num, const char * name, const char * ip, const char * from);
int  ic_cfg_cam_del(const char * num);                     /* 返回 1=删除 */
int  ic_cfg_cam_count(void);
/* 拷贝第 i 个门禁的号码/名称/IP,越界返回 -1(out 传 NULL 表示不需要) */
int  ic_cfg_cam_get(int i, char * num_out, int num_cap,
                    char * name_out, int name_cap, char * ip_out, int ip_cap);
/* 取某门禁当前保存的 IP(未配置回 "");供添加后回读自动识别结果。返回 0 找到/-1 无 */
int  ic_cfg_cam_ip_of(const char * num, char * out, int cap);
/* 取某门禁配置的发起者号码(未配置回 "");SDP 起会话时按它选 From。返回 0 找到/-1 无 */
int  ic_cfg_cam_from_of(const char * num, char * out, int cap);
/* 把已配置门禁的 IP 推进 ic_addr 静态表(启动 ic_addr_init 之后调,压过 addrtab) */
void ic_cfg_cam_addr_apply(void);
#define IC_CAM_CFG_PATH_DEV IC_CFG_DIR "/cameras.json"

/* 应用配置(设置屏 显示/声音/语言;持久化到 /etc/config/intercom/app.json) */
typedef struct {
    int lang;          /* 0=简体 1=繁體 */
    int brightness;    /* 背光占空比 0..100 */
    int ring_vol;      /* 振铃音量 0..100 */
    int dnd;           /* 免扰 0/1(开机时同步到 IC_SW_DND) */
    int auto_off_min;  /* 自动息屏分钟(0=常亮;设置屏「自动息屏」段) */
    int wifi_auto;     /* WiFi 自动连接已存网络 0/1(设置屏「自动连接」开关) */
} ic_app_cfg_t;

const ic_app_cfg_t * ic_cfg_app(void);
void ic_cfg_app_set(const ic_app_cfg_t * c);
#define IC_APP_CFG_PATH_DEV IC_CFG_DIR "/app.json"

/* 首页状态栏配置(web 可编排:展示哪些项 + 每环境项绑定的 HA sensor 实体;
 * 持久化到 /etc/config/intercom/statusbar.json)。默认全部开;环境项 entity_id
 * 为空 = "自动"(回落到 ic_home 旧按 entity_id 子串搜索)。 */
typedef struct {
    int en;                    /* 是否展示 */
    char entity_id[160];       /* 绑定的 HA 实体 id;""=自动推断 */
} ic_stbar_env_t;
typedef struct {
    int show_wifi, show_eth, show_bell;   /* 右区芯片开关 */
    int show_ha;                          /* 右区芯片开关:HA 连接状态(WiFi 右侧) */
    ic_stbar_env_t temp, hum, pm25, hcho; /* 温度/湿度/PM2.5/甲醛 */
} ic_stbar_cfg_t;
const ic_stbar_cfg_t * ic_cfg_stbar(void);
void ic_cfg_stbar_set(const ic_stbar_cfg_t * c);   /* 持久化 */
void ic_cfg_stbar_serialize(char * out, size_t cap);   /* 当前配置 → JSON(web GET 回填) */
#define IC_STBAR_CFG_PATH_DEV IC_CFG_DIR "/statusbar.json"

/* 黑名单(逗号分隔号码,持久化到 /etc/config/intercom/blacklist)。
 * 呼叫侧在振铃前查 ic_bl_is_blocked(caller) 判屏蔽。 */
int  ic_bl_is_blocked(const char * num);
int  ic_bl_add(const char * num);
int  ic_bl_del(const char * num);
int  ic_bl_count(void);
/* 把当前名单写入 out(cap 内,逗号分隔),供设置屏展示 */
int  ic_bl_get_all(char * out, int cap);

/* 配置在立林机器上的落地文件(参照项目放 /data/scripts/ha_config.json)。
 * 这里给默认路径,由 ic_main 在启动时 ic_cfg_load() 读取。 */
void ic_cfg_load(void);
void ic_cfg_save(void);

#define IC_HA_CFG_PATH_DEV IC_CFG_DIR "/ha_config.json"   /* 默认路径,可被 ic_main 覆盖 */

#endif /* IC_CONFIG_H */