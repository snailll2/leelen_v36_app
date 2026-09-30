#ifndef IC_MAIN_H
#define IC_MAIN_H

/* 单实例锁文件(tmpfs,开机即空,零 flash 写)。
 * main.c 的 supervisor 重生 app 前也要探它(sup_app_lock_free),故路径放这里共用。 */
#define IC_LOCK_PATH "/tmp/leelen_intercom.lock"

/* 全机单实例:拿不到 flock 即 _exit(0)。**只由 app 调用**(supervisor 不持锁,
 * main() 里 supervisor 那一支排在它之前)—— 理由见 ic_main.c 注释(若让"被淘汰的
 * 第二个实例"先 fork 守卫再撞锁退出,守卫会孤儿化并无限重生抢不到锁的实例)。
 * 幂等:同一进程内重复调用为空操作(flock 是 per-open-file-description,二次 open
 * 再 flock 会自锁失败,所以必须靠这个幂等位而不是重复调用)。 */
int ic_single_instance_guard(void);

/* ★守卫子进程必须调:关掉从父进程继承的**锁 fd**。
 * 为什么必须有:持锁被提前到 fork 守卫之前(见上),而 flock 挂在 open file description
 * 上 —— 子进程那份 fd 只要开着,父进程死了锁也不释放 ⇒ 守卫自己把锁攥住,再按
 * "已有实例持锁"拒绝重生 ⇒ 双死锁(app 被 OOM 杀掉后永远回不来)。
 * 关掉子进程这份 fd 不影响父进程持有;父进程一死锁即释放。 */
void ic_single_instance_guard_child_cleanup(void);

/* 对讲机应用装配入口(在 LVGL 显示/输入就绪后、主事件循环前调用)。 */
void ic_main_init(void);

#endif /* IC_MAIN_H */