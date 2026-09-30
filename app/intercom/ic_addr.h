/*
 * ic_addr.h - 复现原厂 addr_tab:监控目标号码(xxxx-xxxx) → IP 的地址解析
 *
 * 依据(Ghidra 反编译,见 docs/VENDOR_INTERCOM_PROTOCOL.md §3):
 *   · 号码编码  FUN_800ad10c:字符串取数字从右往左,按 2 位一组压成 4 字节,
 *                 首字节 0xFF 作标记 —— 例:"0006-3001" → FF 01 1E 06 00
 *                 (与 app.bin 参数块里实测到的 ff 01 1e 06 00 完全一致)
 *   · 查询报文  FUN_800ad300(param_1=目标号码4字节, param_2=0x0101, payload=0)。
 *               **逐条对照汇编数出的权威布局**(36 字节无载荷;发送侧与接收解析侧一致):
 *                 [0..1]   C5 C6
 *                 [2..5]   1E 00 00 00     长度域 u32 LE(=30=总长-6)
 *                 [6..7]   01 00           版本 u16 LE
 *                 [8]      00              保留
 *                 [9..16]  GroupId 8 字节  ★ = 配置 0xB4 dev_groupid,原样拷贝;解析侧按大端读
 *                 [17..18] 10 02           ★ dev_type=0x1002(大端);对端只接受 0x1002 / 0xFFFF
 *                 [19..20] b5[2] b5[1]    本机号码编码(配置 0xB5)第 2、3 字节
 *                 [21..24] 目标号码 4 字节 = 编码去掉 0xFF 前缀([e1,e2,e3,e4])
 *                 [25..26] 01 01           msg type u16 LE:0x0101 查询/0x0102 应答/0x8102 通知
 *                 [27..28] seq u16 LE
 *                 [29..30] 01 01
 *                 [31..34] 00 00 00 00     载荷长度 u32 LE
 *                 [35..]   载荷(AES-128-CBC,key "h9sv5JUzjeJKW81z",IV=f(GroupId))
 *                 [末]     CRC8(原厂表 0x8075db50,覆盖前面全部字节)
 *   · 发送      FUN_800ad5d4:组播 239.0.0.10:9876 与广播 255.255.255.255:9876 都发
 *   · 接收      FUN_800ada34:校验 C5C6 → CRC8 → GroupId 必须与本机一致(否则对端日志
 *               "groupid error! clientid:%llu, curid:%llu")→ dev_type ∈{0x1002,0xFFFF}
 *               → 号码校验 → 取源 IP 入表。**应答的源地址就是对端 IP,无需解 AES**
 *   · 静态表    /usr/addrtable/addrtab.txt(号码 ↔ IP)
 *
 * 身份取值来源(原厂配置表 0x8067d6a0,16 字节/项,id 从 1 起):
 *   id 0xB4 = dev_groupid(8 字节)  ← 云/工程下发;本模块持久化在 addr.cfg
 *   id 0xB5 = dev_number(5 字节)   ← 本机号码;未配置时由工程配置 code 推导
 * 注:取值本身是**数据不是代码** —— 原厂机由云绑定下发,固件里能拿到的是机制与默认
 * (未绑定 = 全 0);要拿到本小区的真实 GroupId,只能靠抓一次真机发现交换或读已绑定机。
 *
 * 本模块把这四条路都实现出来,并把原始收发字节记进诊断,便于与真机核对迭代。
 */
#ifndef _IC_ADDR_H_
#define _IC_ADDR_H_

#include <stdint.h>

#define IC_ADDR_MAX      48    /* 2026-09-29:34 台门禁静态 IP 全进表,须 > IC_CAM_MAX */
#define IC_ADDR_NUM_LEN  20

/* 解析来源 */
#define IC_ADDR_SRC_NONE    0
#define IC_ADDR_SRC_STATIC  1   /* /usr/addrtable/addrtab.txt 或人工写入 */
#define IC_ADDR_SRC_GROUP   2   /* 组播 239.0.0.10:9876 应答 */
#define IC_ADDR_SRC_CLOUD   3   /* 云端 monitor sync info 的 deviceIp */
#define IC_ADDR_SRC_IOTQ    4   /* iot 查询(经云问)应答 */

typedef struct {
    char          num[IC_ADDR_NUM_LEN];  /* "0006-3001" */
    unsigned char nb[5];                 /* 原厂编码 */
    unsigned int  ip;                    /* 主机字节序;0=未解析 */
    int           dev_type;
    unsigned long long groupid;
    int           src;
    unsigned int  t_ms;                  /* 最近一次更新(ms) */
} ic_addr_ent_t;

/* 启动:读静态表 + 建组播 socket(不发包)。返回 0 成功 */
int  ic_addr_init(void);
void ic_addr_stop(void);

/* 原厂查询报文构造(返回报文长度,失败<0)。out 至少 64 字节 */
int  ic_addr_build_query(const char * num, unsigned char * out, int cap);

/* 构造任意发现报文(target_num = 被查/被答号码;msg_type 0x0101 查询 / 0x0102 应答 / 0x8102 通知;
 * payload 非空时按原厂做 AES-128-CBC 加密并写长度域)。返回报文长度,失败 <0。 */
int  ic_addr_build_msg(const char * target_num, unsigned short msg_type,
                       const unsigned char * payload, int payload_len,
                       unsigned char * out, int cap);

/* 组播发现:向 239.0.0.10:9876 发查询,等 wait_ms 收应答并解析进表。
 * num 传 NULL 时用本机号码(等价原厂"组查询");返回收到的应答数 */
int  ic_addr_discover(const char * num, int wait_ms);

/* 6789 明文发现(主路径,无需 GroupId):载荷 = ASCII 号码串 → 224.0.0.1:6789,
 * 门口机单播回 "IP?类型*型号_固件"。返回解析到的 IP(主机字节序,0=失败),成功写表。 */
unsigned int ic_addr_discover_plain(const char * num, int wait_ms);

/* 号码→IP 一站式:查表 → 6789 明文 → 9876 组播。监控/解锁/呼叫前的统一入口。 */
unsigned int ic_addr_resolve_now(const char * num, int wait_ms);

/* 号码 → IP(0=未知)。内部会先查表,命中直接返回 */
unsigned int ic_addr_ip(const char * num);

/* 写入/更新一条(静态配置或云端同步用)。ip 为主机字节序 */
int  ic_addr_set(const char * num, unsigned int ip, int src);

/* 号码编码:与 FUN_800ad10c 对齐("0006-3001" → FF 01 1E 06 00)。返回 0 成功 */
int  ic_addr_num_encode(const char * num, unsigned char nb[5]);

/* ---- 发现身份(原厂配置 0xB4/0xB5 + dev_type)----
 * 持久化在 /etc/config/intercom/addr.cfg(纯文本,十六进制,方便手工填):
 *   groupid=<16 hex>   devnum=<10 hex>   devtype=<4 hex> */

/* 组 ID(8 字节,按下发字节序原样上线)。返回 0 成功 */
int  ic_addr_set_groupid_hex(const char * hex16);
int  ic_addr_groupid_hex(char * out, int cap);      /* 未设置时输出 "0000000000000000" */
int  ic_addr_groupid_set(void);                     /* 1 = 已配置(非全 0) */

/* 本机号码编码(5 字节)。不设置时由工程配置 code 推导;返回 0 成功 */
int  ic_addr_set_devnum_hex(const char * hex10);
const unsigned char * ic_addr_devnum(void);

void ic_addr_set_devtype(int t);                    /* 默认 0x1002;0xFFFF=通配 */

/* 多网卡:指定发现出接口(组播 join/send 都用),并可追加一个定向广播地址 */
void ic_addr_set_mcast_if(const char * ip);
void ic_addr_add_bcast(const char * ip);
int  ic_addr_devtype(void);

int  ic_addr_cfg_save(void);                        /* 写 addr.cfg */
int  ic_addr_peer_gid_hex(char * out, int cap);     /* 观测到的对端 GroupId(诊断用) */

/* 诊断:表内容 + 最近一次收发报文(十六进制) */
int  ic_addr_stat(char * out, int cap);

#endif /* _IC_ADDR_H_ */