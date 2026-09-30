#ifndef IC_LOG_H
#define IC_LOG_H

/* =========================================================
 *  事件日志:呼叫/报警记录,追加写入文件;记录屏读取显示。
 *  参照原厂 callrecord / alertrecd 概念(UI_DESIGN.md §2 IC_RECORD)。
 *  头部带时间戳 YYYY-MM-DD HH:MM:SS,读取按新->旧返回(最多 max_lines)。
 * ========================================================= */

#define IC_LOGPATH_CALL   "/etc/config/intercom/calllog"
#define IC_LOGPATH_ALARM  "/etc/config/intercom/alarmlog"
#define IC_LOG_MAXSIZE    (64 * 1024)   /* 超过则截断到后半段,避免无限增长 */

/* 追加一条呼叫记录(呼叫/接通/挂断等 detail) */
void ic_log_call(const char * detail);
/* 追加一条报警记录(布防/撤防/报警等 detail) */
void ic_log_alarm(const char * detail);

/* 通用:把 path 内最近 max_lines 行(新在前)拼进 out。返回写入长度。 */
int ic_log_read(const char * path, char * out, int cap, int max_lines);

#endif /* IC_LOG_H */