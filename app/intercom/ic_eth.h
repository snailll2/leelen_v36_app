#ifndef IC_ETH_H
#define IC_ETH_H

/* =========================================================
 * ic_eth - 有线以太网(eth0)配置
 *
 * 与 ic_wifi 同套路:应用层通过 busybox 命令(ifconfig/udhcpc/
 * route)驱动,不写内核驱动。支持 DHCP 与静态 IP,配置持久化到
 * /etc/config/intercom/eth.conf(CONFIG 分区可写),上电可自动按配置拉起。
 *
 *   ic_eth_start()         拉起 eth0(按持久配置:静态或 dhcp)
 *   ic_eth_apply()         应用(并持久化)网络参数
 *   ic_eth_status()        状态文本(link/ip/mask/gw/mac/proto)
 * ========================================================= */

#define IC_ETH_IFACE   "eth0"
#define IC_ETH_CONF    "/etc/config/intercom/eth.conf"

/* 应用网络参数并持久化。
 * dhcp=1 : 忽略 ip/mask/gw/dns,走 udhcpc 自动获取;
 * dhcp=0 : 需 ip/mask;gw 可选(默认按 ip 网段 .1);dns 可选(默认写 gw)。
 * 返回 0 成功,<0 失败。真正生效需轮询 ic_eth_status。 */
int ic_eth_apply(int dhcp,
                 const char * ip, const char * mask,
                 const char * gw, const char * dns);

/* 读取上次持久化的网络参数。返回 0 有配置(否则 dhcp 置 1)。
 * 供设置界面回显当前值。 */
int ic_eth_cfg_get(int * dhcp,
                   char * ip, int ipcap, char * mask, int maskcap,
                   char * gw, int gwcap, char * dns, int dnscap);

/* 启动(按上次配置):无持久配置则默认 DHCP。返回 0 已发起。 */
int ic_eth_start(void);

/* 状态写入 out:形如
 *   "link=up ip=192.168.1.10 mask=255.255.255.0 gw=192.168.1.1 mac=AA:.. proto=dhcp"
 * 返回 0 有有效地址(link up 且取到 IP),1 无,<0 错误。 */
int ic_eth_status(char * out, int cap);

#endif /* IC_ETH_H */