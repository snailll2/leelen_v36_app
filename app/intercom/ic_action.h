#ifndef IC_ACTION_H
#define IC_ACTION_H

/* 呼叫/对讲状态(上报 sensor.leelen_call_state) */
typedef enum {
    IC_CALL_IDLE = 0,   /* 空闲 */
    IC_CALL_RING,       /* 呼叫中(振铃) */
    IC_CALL_ACTIVE,     /* 通话中 */
} ic_call_state_t;

/* =========================================================
 *  动作层:对讲机可控面。UI 与 ic_ha(HA daemon) 的唯一汇口。
 *  参照 AqaraS1E standalone: 屏幕触摸 → ic_action; HA 事件 → ic_action;
 *  状态变更后打脏标记,由 ic_ha 在 100ms 扫描内 POST 回 HA(双向同步 <300ms)。
 * ========================================================= */

typedef enum {
    IC_SW_UNLOCK = 0,   /* 门锁开(switch.leelen_unlock) */
    IC_SW_DND,          /* 免扰   (switch.leelen_dnd)    */
    IC_SW_RING,         /* 振铃静音(switch.leelen_ring)  */
    IC_SW_COUNT
} ic_switch_id_t;

/* 当前三个开关/状态位(0=off 1=on) */
extern int ic_switch_val[IC_SW_COUNT];

/* 执行动作并刷新对应状态位(内部置脏)。who: 0=本机UI 1=HA远端 */
void ic_action_set(ic_switch_id_t id, int on, int who);
/* 触发瞬态命令(如开锁是脉冲,立刻回 0,但上报一次 on) */
void ic_action_pulse(ic_switch_id_t id, int who);

/* 状态脏标记:ic_ha 轮询调用,返回并清零是否有待上报 */
int ic_action_dirty_take(void);
/* 当前所有开关状态的字符串快照(用于构造上报 JSON) */
int ic_action_snapshot(char * out, int cap);

/* 初始化:清除脏标记 */
void ic_action_init(void);

/* 呼叫/对讲状态:UI/振铃写,ic_ha 上报(置脏)。 */
void ic_action_set_call_state(ic_call_state_t st);
ic_call_state_t ic_action_call_state(void);
const char * ic_action_call_state_str(void);

#endif /* IC_ACTION_H */