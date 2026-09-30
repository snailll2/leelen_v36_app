#include "ic_action.h"
#include "ic_log.h"
#include <stdio.h>
#include <string.h>

/* 状态位 */
int ic_switch_val[IC_SW_COUNT] = {0, 0, 0};
/* 脏标记:置 1 表示有待 ic_ha 上报 HA */
static volatile int s_dirty = 0;
/* 呼叫/对讲状态 */
static ic_call_state_t s_call = IC_CALL_IDLE;

/* 开关对象的 HA entity_id(对应 UI_DESIGN.md §6.5 映射) */
static const char * const ic_entity_id[IC_SW_COUNT] = {
    "switch.leelen_unlock",
    "switch.leelen_dnd",
    "switch.leelen_ring",
};

void ic_action_init(void)
{
    for (int i = 0; i < IC_SW_COUNT; i++) ic_switch_val[i] = 0;
    s_dirty = 0;
}

void ic_action_set(ic_switch_id_t id, int on, int who)
{
    if (id >= IC_SW_COUNT) return;
    if (ic_switch_val[id] != (on ? 1 : 0)) {
        ic_switch_val[id] = on ? 1 : 0;
        s_dirty = 1;
    }
    (void)who;
    /* TODO(任务#12 ic_action): 落硬件/业务——
       IC_SW_UNLOCK → 触发门锁网络开锁(HA 侧 switch.leelen_unlock,非物理继电器);
       IC_SW_DND/RING → 切免扰/振铃电平。 */
}

void ic_action_pulse(ic_switch_id_t id, int who)
{
    if (id >= IC_SW_COUNT) return;
    ic_switch_val[id] = 1;   /* 短暂 on,便于 HA 看到一次 on */
    s_dirty = 1;
    (void)who;
    /* TODO(任务#12): 执行脉冲动作后回 0 */
    ic_switch_val[id] = 0;   /* 占位:脉冲即回 0,由业务决定时长 */
}

int ic_action_dirty_take(void)
{
    int d = s_dirty;
    s_dirty = 0;
    return d;
}

/* ---- 呼叫/对讲状态 ---- */
void ic_action_set_call_state(ic_call_state_t st)
{
    if (st > IC_CALL_ACTIVE) st = IC_CALL_ACTIVE;
    if (s_call != st) {
        /* 记录呼叫日志(振铃/接通/挂断),供记录屏「呼叫记录」视图 */
        switch (st) {
        case IC_CALL_RING:   ic_log_call("振铃 - 呼叫");  break;
        case IC_CALL_ACTIVE:
            ic_log_call(s_call == IC_CALL_RING ? "接通 - 应答" : "通话开始");
            break;
        case IC_CALL_IDLE:
            if (s_call == IC_CALL_ACTIVE) ic_log_call("挂断 - 结束通话");
            break;
        }
        s_call = st;
        s_dirty = 1;
    }
}

ic_call_state_t ic_action_call_state(void) { return s_call; }

const char * ic_action_call_state_str(void)
{
    switch (s_call) {
    case IC_CALL_RING:   return "ring";
    case IC_CALL_ACTIVE: return "talk";
    default:             return "idle";
    }
}

int ic_action_snapshot(char * out, int cap)
{
    int n = 0;
    for (int i = 0; i < IC_SW_COUNT; i++) {
        int l = snprintf(out + n, (size_t)(cap - n),
                         i ? ",\"%s\":%d" : "\"%s\":%d",
                         ic_entity_id[i], ic_switch_val[i]);
        if (l < 0 || n + l >= cap) break;
        n += l;
    }
    return n;
}