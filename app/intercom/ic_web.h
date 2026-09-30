#ifndef IC_WEB_H
#define IC_WEB_H

/* 内嵌轻量 HTTP 服务(端口 8080),对照参照项目 index.html + api.cgi 的骨架:
 *   GET  /            → 管理页(HA 配置 / 状态)
 *   GET  /api/ha_cfg  → 当前 HA 配置(JSON)
 *   POST /api/ha_cfg  → 写 HA 配置(JSON body)并热重载
 *   GET  /api/state   → 当前对讲机开关状态(JSON)
 * 完整可视化投屏/布局编辑器为 follow-on(参照项目 WYSIWYG)。 */
void ic_web_start(void);
void ic_web_arm_sigpipe(void);   /* SIGPIPE 防护:SIG_IGN 语义,防客户端断连杀进程 */

#define IC_WEB_PORT 8080

#endif /* IC_WEB_H */