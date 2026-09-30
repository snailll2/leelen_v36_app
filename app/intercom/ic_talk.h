#ifndef IC_TALK_H
#define IC_TALK_H
/* =========================================================
 * ic_talk - 对讲屏(IC_WIN_TALK):拨号/接听/挂断 控制
 *
 * 后台线程(ic_sdp_server 等)通过 *_notify_* 把"来电/通话/挂断"事件
 * 交到 UI 线程(常驻轮询定时器消费,切到对讲屏并刷新状态)。
 * ========================================================= */

/* 呼入通知:peer_num 为对端号码(可空)。后台线程可调,线程安全。 */
void ic_talk_notify_incoming(const char * peer_num);
/* 通话中/空闲状态通知(后台线程调;对讲屏轮询自行刷新,此处仅保一致) */
void ic_talk_notify_active(void);
void ic_talk_notify_idle(void);
/* 拨号后请求切到对讲屏显示"呼叫中..."(Web /api/sdp/call 用,UI 线程消费) */
void ic_talk_request_calling(void);

#endif /* IC_TALK_H */
