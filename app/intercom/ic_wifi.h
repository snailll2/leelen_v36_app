#ifndef IC_WIFI_H
#define IC_WIFI_H

/* =========================================================
 * ic_wifi - WiFi 联网(屏上设置用)
 *
 * 基于 B 系统自带工具链:wifi_driver.sh(驱动 atbm6031)+
 * wpa_supplicant/wpa_cli + udhcpc。应用层通过 popen/system
 * 调用,不新写内核驱动。
 *
 *   ic_wifi_start()        上驱动 + 起 wpa_supplicant + dhcp
 *   ic_wifi_scan()         扫描列表(文本,可解析)
 *   ic_wifi_connect()      连接指定 SSID/密码(改写 conf + 重载)
 *   ic_wifi_status()       状态 + IP
 * ========================================================= */

/* 上电启动 WiFi(wifi_driver.sh sta,后台)。返回 0 已发起。 */
int ic_wifi_start(void);

/* 停止 WiFi。 */
int ic_wifi_stop(void);

/* 断开当前 Wi-Fi 关联(不删已存网络)。返回 0 已发起。 */
int ic_wifi_disconnect(void);

/* 忘记当前网络:清空已存 conf(删 network 段),此后不自动重连。返回 0 成功。 */
int ic_wifi_forget(void);

/* 扫描附近网络。写入 out(每行一个网络摘要)。返回网络数,<0 失败。 */
int ic_wifi_scan(char * out, int cap);

/* 连接指定网络。ssid 必填;psk 可空(开放网络)或 WPA 密码。
 * 返回 0 成功(已发起,真正连上需轮询 ic_wifi_status)。 */
int ic_wifi_connect(const char * ssid, const char * psk);

/* 取当前状态:写入 out 一行,形如
 *   "SSID=xx IP=1.2.3.4 state=COMPLETED band=5G sec=WPA2 rssi=-30"
 * band: 2.4G/5G(未关联为空);sec: WPA2/WPA2/WPA/Open…;rssi: -dBm。
 * 返回 0 已关联(COMPLETED),1 未关联,<0 错误。 */
int ic_wifi_status(char * out, int cap);

/* 同上,但输出结构化 JSON(Web /api/wifi/status):
 * {"ssid":"","ip":"","state":"","band":"","sec":"","rssi":"","connected":0|1} */
int ic_wifi_status_json(char * out, int cap);

#endif /* IC_WIFI_H */