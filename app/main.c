/* 删 work/ 模板后,main.c 需要自己补齐依赖头:
 * base.h = stdint/ak_common/ak_thread + anyka_sdk_init/anyka_perror;
 * ak_vo/ak_tde = VO 图层/TDE 关停;lv_port_indev.h = touch_fd + lvgl.h。 */
#include "ak37e/base.h"
#include "ak_vo.h"
#include "ak_tde.h"
#include "lv_port_indev.h"
#include "lv_port_disp.h"        /* lv_port_disp_init 声明(此前靠隐含,补显式) */
#include "intercom/ic_main.h"
#include "intercom/ic_vdec.h"   /* 退出时关解码器(见 ic_app_exit) */
#include "intercom/ic_types.h"   /* CLR_BG + anyka_gui_info(启动底色) */
#include "intercom/ic_common.h"  /* IC_VERSION_STR:启动打印版本,一眼确认烧的是哪一版 */
#include <stdio.h>
#include <stdlib.h>
#include <dirent.h>
#include <sys/wait.h>
#include <unistd.h>
#include <signal.h>
#include <sys/ucontext.h>
#include <sys/syscall.h>
#include <stdarg.h>
#include <string.h>
#include <fcntl.h>
#include <sys/file.h>            /* flock:守卫重生前探单实例锁 */
#include <errno.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>

/* ---- 崩溃探针:把静默 SIGSEGV 变成串口行(sig/PC/模块/栈回溯),便于定位 ---- */
/* 崩溃记录落 flash(/data):/tmp 的日志随重启清空,只有这里能事后追因 */
static void fault_persist(const char * line)
{
    FILE * f = fopen("/data/ic_fault.log", "a");
    if (!f) return;
    fprintf(f, "%s\n", line);
    fclose(f);
}

static void fault_out(const char *fmt, ...)
{
    char buf[256];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (n > 0) write(2, buf, (size_t)n);
}

/* 查找 addr 所属内存映射:命中输出 "path+0xoff"(exec=1 才可作调用链)到 fb,
 * 返回 exec 标记(-1 未命中)。行如: b6f06000-b6f11000 r-xp 00000000 b3:02 123 /lib/xxx.so */
static int fault_find_map(unsigned addr, char *fb, int flen)
{
    char maps[8192];                     /* 缩:64K 栈缓冲会让 handler 自身溢栈二次崩 */
    int fd = open("/proc/self/maps", O_RDONLY);
    if (fd < 0) return -1;
    int n = (int)read(fd, maps, sizeof(maps) - 2);
    close(fd);
    if (n <= 0) return -1;
    maps[n] = 0;

    char *ln = maps;
    while (ln && *ln) {
        char *eol = strchr(ln, '\n');
        if (eol) *eol = 0;
        unsigned a = 0, b = 0, off = 0;
        char perms[8] = {0};
        if (sscanf(ln, "%x-%x %4s %x", &a, &b, perms, &off) == 4 &&
            addr >= a && addr < b) {
            const char *mn = strchr(ln, '/');
            if (!mn) mn = "[anon]";
            snprintf(fb, flen, "%s+0x%x", mn, addr - a);
            return perms[0] == 'x' ? 1 : 0;
        }
        ln = eol ? eol + 1 : NULL;
    }
    return -1;
}

/* 调试输出 exec 段内栈字(候选调用者返回地址),识别帧链 */
static void fault_find_stack(unsigned sp, unsigned top)
{
    char fb[192];
    for (unsigned a = sp & ~3u; a < top; a += 4) {
        unsigned w = *(volatile unsigned *)a;
        if (fault_find_map(w, fb, sizeof(fb)) == 1)
            fault_out("  stk@0x%x = 0x%x  %s\n", a, w, fb);
    }
}

/* 2026-09-19:判断 sp 落在哪个映射、离两端各剩多少 —— 决定"栈溢出"还是"堆破坏":
 * sp 贴近映射【低端】(再往下就是别的映射)→ 该线程栈耗尽(栈溢出);
 * sp 在【中段】→ 栈没满,是堆/内存被写坏。比调用链更早给出方向,且不读栈本身。 */
static unsigned s_sp_top = 0;   /* fault_stack_bounds 找到的映射顶端:裁剪栈扫描窗口用 */
static void fault_stack_bounds(unsigned sp)
{
    char maps[8192];
    int fd = open("/proc/self/maps", O_RDONLY);
    if (fd < 0) return;
    int n = (int)read(fd, maps, sizeof(maps) - 2);
    close(fd);
    if (n <= 0) return;
    maps[n] = 0;
    for (char * ln = maps; ln && *ln; ) {
        char * eol = strchr(ln, '\n');
        if (eol) *eol = 0;
        unsigned a = 0, b = 0, off = 0;
        char perms[8] = {0};
        if (sscanf(ln, "%x-%x %4s %x", &a, &b, perms, &off) == 4 && sp >= a && sp < b) {
            s_sp_top = b;
            fault_out("  sp 落在 %08x-%08x  低端余 %u B / 顶端余 %u B  %s\n",
                      a, b, sp - a, b - sp, ln);
            return;
        }
        ln = eol ? eol + 1 : NULL;
    }
    fault_out("  sp 0x%x 不在任何映射内\n", sp);
}

static volatile sig_atomic_t s_in_fault = 0;
static void ic_fault(int sig, siginfo_t * si, void * uc)
{
    if (s_in_fault) _exit(1);        /* 处理器内二次崩(如扫栈读到未映射页):立即退,别反复触发 */
    s_in_fault = 1;
    unsigned pc = 0xDEADBEEF, sp = 0, lr = 0, r0 = 0, r1 = 0, r2 = 0;
#if defined(__arm__)
    ucontext_t * u = (ucontext_t *)uc;
    if (u) {
        pc = (unsigned)u->uc_mcontext.arm_pc;   /* ARM(glibc/uClibc 通用) */
        sp = (unsigned)u->uc_mcontext.arm_sp;
        lr = (unsigned)u->uc_mcontext.arm_lr;
        r0 = (unsigned)u->uc_mcontext.arm_r0;
        r1 = (unsigned)u->uc_mcontext.arm_r1;
        r2 = (unsigned)u->uc_mcontext.arm_r2;
    }
#endif
#if defined(__arm__)
#define __IC_GETTID 224              /* __NR_gettid (ARM) */
#else
#define __IC_GETTID 96
#endif
    fault_out("[FAULT] sig=%d tid=%d pc=0x%x lr=0x%x sp=0x%x addr=%p r0=0x%x r1=0x%x r2=0x%x\n",
              sig, (int)syscall(__IC_GETTID, 0), pc, lr, sp,
              si ? (void *)si->si_addr : (void *)0, r0, r1, r2);
    char fb[192];
    if (fault_find_map(pc, fb, sizeof(fb)) >= 0) fault_out("  pc in %s\n", fb);
    if (fault_find_map(lr, fb, sizeof(fb)) >= 0) fault_out("  lr in %s\n", fb);
    if (fault_find_map(r0, fb, sizeof(fb)) >= 0) fault_out("  r0 in %s\n", fb);
    /* ★同时落 flash(/data):/tmp 的日志随重启清空,只有这里能事后追"为什么 web/整机失联" */
    {
        char pb[224];
        snprintf(pb, sizeof pb, "[FAULT] sig=%d pc=0x%x lr=0x%x", sig, pc, lr);
        fault_persist(pb);
        if (fault_find_map(pc, fb, sizeof(fb)) >= 0) {
            snprintf(pb, sizeof pb, "  pc in %s", fb);
            fault_persist(pb);
        }
    }
    /* 2026-09-19:先判 sp 落在哪个映射的什么位置 —— 决定"栈溢出"还是"堆破坏":
     * sp 贴近映射【低端】= 该线程栈已耗尽;sp 在【中段】= 栈没满,是内存被写坏。
     * 这一条比调用链更早给出方向,且不依赖读栈(读栈可能立刻撞到未映射页)。 */
    if (sp && sp < 0xFF000000u) fault_stack_bounds(sp);
    /* 原始栈字(前 32 个字):看清 sp 上方到底是"正常调用帧"还是被数据/零填满,
     * 以此区分"大局部缓冲写越界"与"堆越界" */
    if (sp && sp < 0xFF000000u) {
        fault_out("  stk raw:");
        for (int i = 0; i < 32; i++) {
            unsigned w = *(volatile unsigned *)(sp + (unsigned)i * 4);
            if (i % 8 == 0) fault_out("\n   ");
            fault_out(" %08x", w);
        }
        fault_out("\n");
    }
    /* 再扫栈找调用链。窗口 0x100 -> 0x1000:free()/draw 的崩是堆破坏的"爆点",
     * 要抓的是上层 app 帧。处理器有独立信号栈,扫到未映射页不会二次崩死。 */
    if (sp && sp < 0xFF000000u) {
        unsigned want = sp + 0x1000;
        unsigned top  = (s_sp_top && s_sp_top < want) ? s_sp_top : want;   /* 绝不读栈顶之外 */
        fault_find_stack(sp, top);
    }
    _exit(1);
}

/* ================= 2026-09-19 诊断:allocator mismatch 追踪 =================
 * 崩溃指纹:libc free() 收到一个落在 app BSS(含 LVGL 8MB 池,0x532000 起 13MB)里的
 * 指针 —— 即"lv_mem_alloc 分配、被 libc free 释放"。--wrap=free 只拦本程序编译单元
 * 的调用(正是要查的 app 侧),命中即打印调用者返回地址,addr2line 即可定位。
 * 查完可整段删除(含 CMakeLists 里的 --wrap=free)。 */
extern void __real_free(void *);
static unsigned s_pool_lo = 0, s_pool_hi = 0;
static int      s_pool_ready = 0;
/* 取"含本文件 .bss 变量的映射"的下一个映射 = .bss_large(LVGL 池所在) */
static void pool_range_init(void)
{
    s_pool_ready = 1;
    char maps[8192];
    int fd = open("/proc/self/maps", O_RDONLY);
    if (fd < 0) return;
    int n = (int)read(fd, maps, sizeof(maps) - 2);
    close(fd);
    if (n <= 0) return;
    maps[n] = 0;
    unsigned self = (unsigned)(uintptr_t)&s_pool_lo;
    for (char * ln = maps; ln && *ln; ) {
        char * eol = strchr(ln, '\n');
        if (eol) *eol = 0;
        unsigned a = 0, b = 0, off = 0;
        char perms[8] = {0};
        if (sscanf(ln, "%x-%x %4s %x", &a, &b, perms, &off) == 4) {
            if (self >= a && self < b) { s_pool_lo = a; s_pool_hi = b; return; }   /* 含 .bss 变量的映射即 BSS(LVGL 池在其内) */
        }
        ln = eol ? eol + 1 : NULL;
    }
}
void __wrap_free(void * p)
{
    if (!s_pool_ready) pool_range_init();
    unsigned v = (unsigned)(uintptr_t)p;
    if (p && s_pool_lo && v >= s_pool_lo && v < s_pool_hi)
        fault_out("[BADFREE] free(%p) 落在池/BSS %08x-%08x  调用者=%p\n",
                  p, s_pool_lo, s_pool_hi, __builtin_return_address(0));
    __real_free(p);
}

static void ic_fault_arm(void)
{
    struct sigaction sa;
    sigemptyset(&sa.sa_mask);
    sa.sa_sigaction = ic_fault;
    sa.sa_flags = SA_SIGINFO | SA_ONSTACK;   /* 在独立信号栈上跑处理器,见 ic_fault_thread_setup */
    sigaction(SIGSEGV, &sa, NULL);
    sigaction(SIGBUS,  &sa, NULL);
    sigaction(SIGABRT, &sa, NULL);
    sigaction(SIGILL,  &sa, NULL);
}

/* 2026-09-19:每个线程都要给自己的信号处理器准备独立栈(sigaltstack 是 per-thread,
 * 不跨线程继承)。原因:崩点常在 free()/draw,那时线程栈可能已耗尽或被踩坏,而处理器
 * 自己要在栈上再开 maps[8192] 缓冲、还要扫 4KB 栈 → 二次崩把调用链信息一起带走
 * (实测:FAULT 行打出来了,stk@ 一行都没有,等于白崩)。线程入口调一次即可;
 * 缓冲故意不释放(生命周期=进程,且崩溃路径里不能再依赖 malloc)。 */
void ic_fault_thread_setup(void)
{
    char * stk = (char *)malloc(32 * 1024);
    if (!stk) return;
    stack_t ss;
    ss.ss_sp = stk; ss.ss_size = 32 * 1024; ss.ss_flags = 0;
    if (sigaltstack(&ss, NULL) != 0) free(stk);
}

uint8_t anyka_lvgl_run = 1;         //是否继续运行lvgl事件循环
const int anyka_lvgl_period_ms = 5; //lvgl的处理周期

/* ---- 优雅退出:把设备(音频/VO/SDK)还给驱动,否则热 killall 后
 * 下一实例 UI 初始化卡死(dmesg: capture device ... already open) ---- */
static void ic_app_exit(int code)
{
    anyka_lvgl_run = 0;
    if (touch_fd > 0) close(touch_fd);
    /* ★先关解码器(2026-09-26 补):厂商解码器持有 UIO 寄存器映射 + DMA/ION 缓冲,
     * 不关就退出会把内核侧资源留在脏状态 ⇒ 同一 boot 内**再启动 app 必 SIGSEGV**
     * (真机实证:flash 版与 /tmp 版都一样,只能断电;此前 ic_app_exit 漏了这一步)。*/
    ic_vdec_close();
    ak_vo_destroy_layer(AK_VO_LAYER_GUI_1);
    /* ★不要销毁 VIDEO 层:正常运行时我们从不建它,对不存在的层调厂商接口会让
     * 退出流程崩在半路(真机日志: "ak_vo_destroy_layer: the layer is NOT create"),
     * 后面的 ak_vo_close/ak_sdk_exit 全没执行 ⇒ SDK 留脏 ⇒ 下次启动 SIGSEGV。
     * 2026-09-26:我在 1.0.12 加的这句是自伤,已撤(1.0.11 的退出干净可用)。 */
    ak_vo_close(DEV_NUM);
    ak_tde_close();
    ak_sdk_exit();
    _exit(code);
}

/* killall 发 SIGTERM;热升级循环依赖它干净退出 */
static void ic_term(int sig)
{
    (void)sig;
    fprintf(stderr, "[main] SIGTERM clean exit\n");
    /* ★兜底期限(2026-09-27 真机教训):正在监视/对讲**会话中**收到 SIGTERM 时,
     * teardown 链(vdec → VO → SDK)可能卡住不返回。真机实证:部署脚本 killall 之后
     * app 三分钟都没退,单实例锁被它一直占着 ⇒ 新实例的 supervisor 永远停在
     * "已有 app 实例在跑,等它退出",设备进入"完全没有 app"的状态(web/telnet 全无响应),
     * 只能断电重启。
     * 进程卡在退出路径上是**不可自愈**的:唯一能保证锁被释放的办法就是给自己一个外部期限。
     * 正常 teardown 实测 < 1s,6s 还没走完就说明是真卡 —— 这时被 SIGALRM 砍掉(_exit 语义)
     * 至少能立刻释放锁、让 supervisor 立刻拉起重启循环,比挂着强。 */
    alarm(6);
    ic_app_exit(0);
}

//lvgl时钟线程相关
ak_pthread_t tick_tid;
void* tick_thread(void* arg)
{
    ic_fault_thread_setup();
    while(anyka_lvgl_run)
    {
        ak_sleep_ms(anyka_lvgl_period_ms);
        lv_tick_inc(anyka_lvgl_period_ms); //tick 提供时钟，一般为 5ms 即可
    }

    return NULL;
}


/* ============================================================================
 * 常驻 supervisor(2026-09-26 重写,起因 = 一次真机"永远不回来")
 *
 * 旧实现(已删)的致命缺陷:守卫用 execv(argv[0], argv) 把自己**变成**新 app。
 *   于是"守卫"这个身份只存在于**这一次重生**里 —— 只要这一次重生失败,设备就变成
 *   "没有 app、也没有看门狗"的永久哑机。2026-09-25 15:24 真机正是如此:app 被内核
 *   OOM SIGKILL 后守卫重生一次,而当时 MemFree≈0,exec 一个 5.5MB 程序当场又被 OOM
 *   打死(连一行输出都来不及)→ /tmp/ic.log 最后一行停在
 *   "[guardian] 主进程(pid 403)已退出 → 重启 app",ps 里连守卫都不在,device 挂 24 分钟。
 *
 * 新实现:supervisor 自己是一个**常驻循环**,每次为 app fork 一个**子进程**去 exec。
 *   守卫身份不随重生消失 ⇒ 重生失败可以重试、可以降级、可以复位硬件。
 *
 * 职责(仅"生命周期";降噪/内存自愈仍在 app 内的 ic_sysnoise_guard):
 *   ① 单 supervisor:flock /tmp/leelen_intercom.sup.lock —— rc.local 与
 *      /etc/config/app.sh 各拉一次时只留一个(第二个直接退);
 *   ② oom_score_adj=-1000:内核 OOM 时永远留一个"能杀 app 的人",避免
 *      "no killable processes" 直接 panic;
 *   ③ 运行期内存闸门:MemFree < 2.5MB 时由它 **SIGTERM** app 干净退出 —— 必须干净:
 *      被 SIGKILL 的 app 没法释放 vdec/VO,同一 boot 内再启动必 SIGSEGV(真机实证),
 *      只能断电;SIGTERM 走 ic_term→ic_app_exit 会释放 vdec/VO,重启就还能用;
 *   ④ 启动前内存闸门:MemFree 不足(<3.5MB)先 sync+丢页缓存再等,不往打满的堆里塞新 app;
 *   ⑤ 连续 2 次"启动即失败(信号杀/活不过 20s)" ⇒ sync + reboot -f。硬件状态已脏时
 *      复位是唯一可靠解法(实测断电 65s 起回 /api/version);宁可重启一次也不要哑机;
 *   ⑥ web 健康探针:app 活着但 8080 连续 180s 无应答 ⇒ 判卡死,**无条件** SIGTERM 重生
 *      (15s 不退 → SIGKILL)。2026-09-29 前只在内存紧张时动手、内存充足就"继续观察",
 *      结果 web 线程死锁型挂死(内存充足、进程活着)永远等不到自愈,只能人工断电。
 *      180s 的连续无应答本身就是充分判据(忙/长任务是秒级,不会 3 分钟全无应答)。
 * ========================================================================== */

#define SUP_LOCK_PATH      "/tmp/leelen_intercom.sup.lock"
#define SUP_MIN_FREE_KB    3072    /* < 此值:让 app 干净退出(好过被内核 SIGKILL) */
#define SUP_SPAWN_FREE_KB  3584    /* < 此值:不往堆里塞新 app,先丢页缓存等 */
#define SUP_SHORT_LIFE_MS  20000   /* 活不过 20s = "启动即失败" */
#define SUP_STRIKES_REBOOT 2       /* 连续几次 ⇒ reboot -f */
#define SUP_WEB_POLL_MS    15000   /* web 健康探针周期 */
#define SUP_WEB_BAD_MS     180000  /* 无应答持续多久算"卡死" ⇒ 无条件 SIGTERM 重生 */

static long long sup_now_ms(void)
{
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (long long)tv.tv_sec * 1000 + tv.tv_usec / 1000;
}

static long sup_memfree_kb(void)
{
    FILE * f = fopen("/proc/meminfo", "r");
    if (!f) return -1;
    char l[128];
    long v = -1;
    while (fgets(l, sizeof l, f)) {
        if (sscanf(l, "MemFree: %ld", &v) == 1) break;
    }
    fclose(f);
    return v;
}

/* supervisor 的话必须两条腿走路:stderr(→/tmp/ic.log,人能看)+ /dev/console
 * (app 内的降噪把 printk 压到 1 时,串口只剩 write() 到 console 这条路)。 */
static void sup_log(const char * fmt, ...)
{
    char buf[256];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    if (n <= 0) return;
    fprintf(stderr, "%s", buf);
    int fd = open("/dev/console", O_WRONLY | O_NONBLOCK);
    if (fd >= 0) { ssize_t w = write(fd, buf, (size_t)n); (void)w; close(fd); }
}

/* 关键生命周期事件落 flash:重启后仍能追"这台机器为什么重启过"(/tmp 会被清)。
 * /data 只有 2.7MB,超 64KB 就整份重来,不做无限追加。 */
static void sup_persist(const char * line)
{
    struct stat st;
    if (stat("/data/ic_sup.log", &st) == 0 && st.st_size > 65536) unlink("/data/ic_sup.log");
    FILE * f = fopen("/data/ic_sup.log", "a");
    if (!f) return;
    long long t = sup_now_ms();
    fprintf(f, "%lld %s\n", t, line);
    fclose(f);
}

/* 扫 /proc 找出 exe 指向我们这个二进制的进程(诊断"锁被谁占着")。
 * 为什么要它:真机出现过"锁一直被占、supervisor 干等、设备没有 app"这种状态,当时只能靠
 * 猜是谁占的;把 pid 打出来就能一眼看出是"老的 app 卡在退出里"还是别的进程代持。
 * 返回写入 pids 的个数。 */
static int sup_app_pids(int * pids, int max, const char * self_exe)
{
    int n = 0;
    DIR * d = opendir("/proc");
    if (!d) return 0;
    struct dirent * e;
    while (n < max && (e = readdir(d)) != NULL) {
        if (e->d_name[0] < '0' || e->d_name[0] > '9') continue;
        char p[64], link[256];
        snprintf(p, sizeof p, "/proc/%s/exe", e->d_name);
        ssize_t r = readlink(p, link, sizeof link - 1);
        if (r <= 0) continue;
        link[r] = 0;
        if (strcmp(link, self_exe) == 0) {
            int pid = atoi(e->d_name);
            if (pid != (int)getpid()) pids[n++] = pid;
        }
    }
    closedir(d);
    return n;
}

/* app 单实例锁是否空闲 = "现在没有实例在跑"(锁随进程死亡由内核释放)。
 * 拿到即立刻 close 放掉:supervisor 自己**不持** app 锁,锁只属于 app 子进程。 */
static int sup_app_lock_free(void)
{
    int fd = open(IC_LOCK_PATH, O_CREAT | O_RDWR, 0666);
    if (fd < 0) return 1;
    int free_lock = (flock(fd, LOCK_EX | LOCK_NB) == 0);
    close(fd);
    return free_lock;
}

/* web 健康探针:connect 成功≠有人应答(单线程 accept 忙时内核 backlog 会先接住),
 * 所以必须真发一个 GET 并等应答。用于区分"内存饥饿型卡死"(要救)与"忙"(别动)。 */
static int sup_web_alive(void)
{
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return 1;                      /* 连 socket 都开不了:别乱判死 */
    struct sockaddr_in a;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_port = htons(8080);
    a.sin_addr.s_addr = htonl(0x7F000001);     /* 127.0.0.1 */
    int ok = 0;
    if (connect(fd, (struct sockaddr *)&a, sizeof a) == 0) {
        const char * req = "GET /api/version HTTP/1.0\r\n\r\n";
        if (send(fd, req, strlen(req), 0) > 0) {
            struct timeval tv = { 2, 0 };
            fd_set rf;
            FD_ZERO(&rf); FD_SET(fd, &rf);
            if (select(fd + 1, &rf, NULL, NULL, &tv) > 0) {
                char b[64];
                ok = (recv(fd, b, sizeof b - 1, 0) > 0);
            }
        }
    }
    close(fd);
    return ok;
}

/* ★把 app 设成"内核 OOM 的首选受害者"(2026-09-26,实证得来的关键保护)。
 * 为什么需要:真机 panic 调用链已抓全 —— app 缺页(从 /usr squashfs 读代码/元数据)
 *   → squashfs_readpage_block 要一块**大且连续**的 kmalloc
 *   → __alloc_pages_nodemask 失败 → out_of_memory → **内核找不到可杀进程** → panic
 *     "Kernel panic - not syncing: Out of memory and no killable processes"
 * 找不到可杀者的原因正是我们自己造的:PID 1 不可杀,而 supervisor 为了"总能重生 app"
 * 被设成 oom_score_adj=-1000(免疫)。于是参与评分的只剩 app —— 而它一死,下一轮分配
 * 失败时评分表里就再没有可杀者 → 只能 panic(整机失联,只能等看门狗/断电)。
 * 解法:反过来标 —— app 设 **+500**(比任何系统进程都优先被杀),
 *   supervisor 保持 -1000(它必须活下来做重生)。
 *   ⇒ 内存打满时内核干掉的是 app(干净、可重生),而不是 panic。
 * 代价:app 会成为"最该杀的那个" —— 但它本来就是我们唯一愿意牺牲的进程。 */
static void sup_set_app_oom_adj(pid_t p)
{
    char path[64];
    snprintf(path, sizeof path, "/proc/%d/oom_score_adj", (int)p);
    FILE * f = fopen(path, "w");
    if (!f) return;
    fputs("500", f);
    fclose(f);
}

/* 取某进程的 VmRSS(kB);失败 -1。 */
static long sup_rss_kb(pid_t p)
{
    char path[64];
    snprintf(path, sizeof path, "/proc/%d/status", (int)p);
    FILE * f = fopen(path, "r");
    if (!f) return -1;
    char l[160];
    long v = -1;
    while (fgets(l, sizeof l, f)) {
        if (sscanf(l, "VmRSS: %ld", &v) == 1) break;
    }
    fclose(f);
    return v;
}

/* 内存压力快照 → flash(/data/ic_sup.log)。
 * 这是"整机失联后唯一还能拿到的事后证据":OOM 会把 telnetd/getty 成批杀掉,
 * /tmp 里的日志与 web/telnet 通道一起消失。故意只写**判方向**必需的几项:
 *   MemFree 在掉 + app_rss 平 ⇒ 内核/slab/DMA 侧在吃内存(往驱动/ION 查);
 *   app_rss 也在涨            ⇒ 应用侧(往缓冲/泄漏查)。 */
static void sup_press_snapshot(pid_t app, const char * tag)
{
    long mf = sup_memfree_kb(), rss = sup_rss_kb(app);
    long slab = -1, sun = -1, kstk = -1;
    FILE * f = fopen("/proc/meminfo", "r");
    if (f) {
        char l[160];
        while (fgets(l, sizeof l, f)) {
            if (sscanf(l, "Slab: %ld", &slab) == 1) continue;
            if (sscanf(l, "SUnreclaim: %ld", &sun) == 1) continue;
            if (sscanf(l, "KernelStack: %ld", &kstk) == 1) continue;
        }
        fclose(f);
    }
    char ln[224];
    snprintf(ln, sizeof ln,
             "[%s] MemFree=%ldkB app_rss=%ldkB Slab=%ldkB SUnreclaim=%ldkB KStack=%ldkB",
             tag, mf, rss, slab, sun, kstk);
    sup_log("[sup] %s\n", ln);
    sup_persist(ln);
}

/* app 子进程退出后的分类:该记一笔"启动即失败"吗?
 *   崩溃信号(SEGV/BUS/ABRT/ILL)/ 被 SIGKILL(OOM 或强杀)/ 活不过 20s → 记;
 *   自己 SIGTERM 平静退出(内存闸门/人工 killall)或正常 code=0 → 清零。 */
static int sup_strike(int sig, int code, long long ran_ms)
{
    /* 判据只有两种算"启动即失败":
     *   ① 活不过 20 秒(启动路径/硬件状态有问题);
     *   ② 崩在崩溃信号上(SEGV/BUS/ABRT/ILL —— 内存/硬件被写坏)。
     * ★**SIGKILL 不算**,前提是它活了一阵子(2026-09-26 真机教训):跑了几百秒之后
     *   被杀,一定是**内核 OOM 挑中了它**(我们故意把 app 设成 oom_score_adj=+500,
     *   就是为了让内核杀 app 而不是 panic)。那是"内存不够"的正常代价,正确答案是
     *   **马上重生**,而不是把整机复位 —— 我第一版把 SIGKILL 一律计成失败,导致
     *   两次 OOM 就 reboot -f,设备变成"跑几分钟自己重启"(被误当成新故障)。 */
    if (ran_ms < SUP_SHORT_LIFE_MS) return 1;
    if (sig == SIGSEGV || sig == SIGBUS || sig == SIGABRT || sig == SIGILL) return 1;
    return 0;
}

/* 本进程变常驻 supervisor,永不返回。 */
static void ic_supervisor_run(int argc, char ** argv)
{
    (void)argc;
    int lfd = open(SUP_LOCK_PATH, O_CREAT | O_RDWR, 0666);
    if (lfd >= 0 && flock(lfd, LOCK_EX | LOCK_NB) != 0) {
        fprintf(stderr, "[sup] 已有 supervisor 在跑(要单实例调试请 IC_NO_GUARD=1)\n");
        _exit(0);
    }
    if (lfd >= 0) fcntl(lfd, F_SETFD, FD_CLOEXEC);   /* app 子进程别代持 supervisor 锁 */
    setsid();                                        /* 脱离会话:不跟着 app 的进程组被杀 */
    ic_single_instance_guard_child_cleanup();        /* 万一继承了 app 锁 fd,先放掉 */
    { FILE * f = fopen("/proc/self/oom_score_adj", "w");
      if (f) { fputs("-1000", f); fclose(f); } }
    sup_log("[sup] supervisor 启动 pid=%d ver=%s\n", (int)getpid(), IC_VERSION_STR);
    sup_persist("supervisor 启动");

    char self_exe[256];
    { ssize_t r = readlink("/proc/self/exe", self_exe, sizeof self_exe - 1);
      self_exe[r > 0 ? r : 0] = 0; }

    int strikes = 0;
    for (;;) {
        /* ① 有实例在跑就等(手动拉的实例也算):绝不并存两个 app。 */
        int said = 0, waited_s = 0;
        while (!sup_app_lock_free()) {
            if (!said) { said = 1; sup_log("[sup] 已有 app 实例在跑,等它退出\n"); }
            sleep(3); waited_s += 3;
            /* 每 15s 把"谁在占锁"打出来:干等而无线索是最坏的情况(2026-09-27 真机踩过) */
            if (waited_s % 15 == 0) {
                int pids[8];
                int n = sup_app_pids(pids, 8, self_exe);
                if (n > 0) {
                    char b[128]; int o = 0;
                    for (int i = 0; i < n && o < (int)sizeof b - 12; i++)
                        o += snprintf(b + o, sizeof b - o, "%s%d", i ? "," : "", pids[i]);
                    sup_log("[sup] 已等 %ds,app 锁仍被占(exe 命中我们的进程 pid=%s)\n", waited_s, b);
                } else {
                    sup_log("[sup] 已等 %ds,app 锁仍被占,但**没有**我们的进程存活 → 锁是别的进程代持(继承 fd)\n",
                            waited_s);
                }
            }
        }

        /* ② 启动前内存闸门:不往打满的堆里塞新 app(塞了也是被 OOM 秒杀 → 空转) */
        long mf = sup_memfree_kb();
        if (mf >= 0 && mf < SUP_SPAWN_FREE_KB) {
            sup_log("[sup] MemFree=%ldkB(<%d) → sync+丢页缓存后再起\n", mf, SUP_SPAWN_FREE_KB);
            sync();
            { FILE * f = fopen("/proc/sys/vm/drop_caches", "w"); if (f) { fputs("3", f); fclose(f); } }
            sleep(2);
            mf = sup_memfree_kb();
            if (mf >= 0 && mf < SUP_SPAWN_FREE_KB) continue;   /* 还没回来:下一轮再等 */
            sup_log("[sup] 丢页缓存后 MemFree=%ldkB,继续启动\n", mf);
        }

        /* ③ 起 app:fork 一个子进程去 exec —— 本进程(supervisor)留在原地看护。
         *    IC_GUARDED=1 让 app 知道"看门狗已在外面",别再自建守卫(否则一代套一代)。*/
        long long t0 = sup_now_ms();
        pid_t p = fork();
        if (p == 0) {
            setenv("IC_GUARDED", "1", 1);
            execv(argv[0], argv);
            execv("/usr/bin/leelen_intercom", argv);
            fprintf(stderr, "[sup] exec 失败 errno=%d 路径=%s\n", errno, argv[0]);
            _exit(127);
        }
        if (p < 0) { sup_log("[sup] fork 失败 errno=%d → 5s 后重试\n", errno); sleep(5); continue; }
        sup_set_app_oom_adj(p);          /* 让内核 OOM 时先杀 app 而不是 panic(见上) */
        sup_log("[sup] 拉起 app pid=%d(oom_score_adj=+500:OOM 首选受害者)\n", (int)p);
        /* 记一笔启动时刻:断电重启后 /data/ic_bootcheck 仍能看出"上次启动活多久" */
        {
            FILE * f = fopen("/data/ic_bootcheck", "w");
            if (f) { fprintf(f, "%lld %d\n", t0, strikes); fclose(f); }
        }

        /* ④ 看护循环:内存闸门 + web 健康探针,直到子进程退出 */
        int st = 0, killed_by_gate = 0;
        long long web_bad_since = 0, last_probe = sup_now_ms(), last_press = 0;
        for (;;) {
            pid_t w = waitpid(p, &st, WNOHANG);
            if (w == p) break;
            if (w < 0) { if (errno == EINTR) continue; break; }   /* ECHILD 等:当已退出 */

            long m = sup_memfree_kb();
            if (m >= 0 && m < SUP_MIN_FREE_KB) {
                sup_log("[sup] MemFree=%ldkB(<%d) → SIGTERM app 干净退出(保硬件状态可重启)\n",
                        m, SUP_MIN_FREE_KB);
                sup_press_snapshot(p, "闸门");     /* 先留证据,再动手 */
                sup_persist("内存闸门: SIGTERM app");
                killed_by_gate = 1;
                kill(p, SIGTERM);
                int i;
                for (i = 0; i < 15; i++) {           /* 给 15s 走完 ic_app_exit */
                    if (waitpid(p, &st, WNOHANG) == p) break;
                    sleep(1);
                }
                if (i >= 15) {
                    sup_log("[sup] app 15s 内没退出 → SIGKILL(硬件状态可能变脏)\n");
                    sup_persist("内存闸门: SIGKILL app(SIGTERM 无效)");
                    killed_by_gate = 2;
                    kill(p, SIGKILL);
                }
                continue;
            }

            long long now = sup_now_ms();
            /* 近压追踪:MemFree < 6MB 时每 60s 落一行到 flash —— 内存紧到出事时,
             * /tmp 与 web/telnet 都会消失,只有 flash 上这份能事后看趋势。 */
            if (m >= 0 && m < 6144 && now - last_press >= 60000) {
                last_press = now;
                sup_press_snapshot(p, "近压");
            }
            if (now - last_probe >= SUP_WEB_POLL_MS) {
                last_probe = now;
                if (!sup_web_alive()) {
                    if (!web_bad_since) {
                        web_bad_since = now;
                        sup_log("[sup] web 8080 无应答 → 开始观察(不马上动)\n");
                    } else if (now - web_bad_since >= SUP_WEB_BAD_MS) {
                        long mm = sup_memfree_kb();
                        /* 2026-09-29 真机挂死实证:web 连续 180s 无应答 = 必然卡死
                         * (web 线程在会话锁上死锁),与内存无关。以前只在内存紧张时动手,
                         * 内存充足就"继续观察" ⇒ 死锁型挂死永远等不到自愈,只能人工断电。
                         * 现在:无条件 SIGTERM 重生(15s 不退 → SIGKILL),内存只影响日志措辞。 */
                        if (mm >= 0 && mm < SUP_SPAWN_FREE_KB)
                            sup_log("[sup] web 卡死 %llds 且 MemFree=%ldkB → 判内存饥饿,SIGTERM 重生\n",
                                    (now - web_bad_since) / 1000, mm);
                        else
                            sup_log("[sup] web 卡死 %llds(MemFree=%ldkB,内存充足仍卡)→ 判线程死锁,SIGTERM 重生\n",
                                    (now - web_bad_since) / 1000, mm);
                        sup_persist("web 卡死: SIGTERM app");
                        killed_by_gate = 1;
                        kill(p, SIGTERM);
                        {
                            int wi;
                            for (wi = 0; wi < 15; wi++) {   /* 同内存闸门:给 ic_app_exit 时间 */
                                if (waitpid(p, &st, WNOHANG) == p) break;
                                sleep(1);
                            }
                            if (wi >= 15) {
                                sup_log("[sup] app 15s 内没退出 → SIGKILL\n");
                                sup_persist("web 卡死: SIGKILL app(SIGTERM 无效)");
                                killed_by_gate = 2;
                                kill(p, SIGKILL);
                            }
                        }
                        web_bad_since = 0;
                    }
                } else if (web_bad_since) {
                    sup_log("[sup] web 已恢复应答\n");
                    web_bad_since = 0;
                }
            }
            sleep(1);
        }

        long long ran = sup_now_ms() - t0;
        int sig  = WIFSIGNALED(st) ? WTERMSIG(st) : 0;
        int code = WIFEXITED(st)   ? WEXITSTATUS(st) : -1;
        char line[224];
        const char * why = killed_by_gate ? "(内存闸门)" : (sig == SIGKILL ? "(被内核 OOM 杀→按设计重生)" : (sig ? "(崩溃信号)" : ""));
        snprintf(line, sizeof line, "app pid=%d 退出 sig=%d code=%d 活了 %llds%s",
                 (int)p, sig, code, (ran + 500) / 1000, why);
        sup_log("[sup] %s\n", line);
        sup_persist(line);

        /* ⑤ 连崩 → 复位。硬件状态脏了(被 SIGKILL 的 app 没释放 vdec/VO)时,
         *    任何重生都会 SIGSEGV 在 main 之前 —— 此时 reboot -f 是唯一出路。 */
        if (killed_by_gate == 2) strikes++;
        else if (sup_strike(sig, code, ran)) {
            strikes++;
            sup_log("[sup] 启动即失败(第 %d 次)→ 再试一次\n", strikes);
        } else if (sig == 0 && code == 0) strikes = 0;

        if (strikes >= SUP_STRIKES_REBOOT) {
            sup_log("[sup] 连续 %d 次启动即失败(硬件状态脏)→ reboot -f 复位\n", strikes);
            sup_persist("连续失败 → reboot -f");
            strikes = 0;
            sync();
            if (system("reboot -f") == 0) { /* 正常情况走不到 */ }
            sleep(10);                       /* reboot 没生效就继续看护,别在这里死掉 */
        }
        sleep(3);                            /* 别"崩→立刻重生→再崩"空转 */
    }
}

int main(int argc , char* argv[])
{
    /* 诊断:stdout 重定向到 /tmp/ic.log 后是块缓冲,崩溃时最后 ~4KB printf
     * (如 rebuild 日志)会随进程消失而丢,掩盖崩溃前现场(2026-09-13 UAF 根因
     * 即被块缓冲吞掉的 rebuild 行)。必须在任何 printf 前改无缓冲——放 ic_main_init
     * 里 setvbuf 实测失效(在 anyka_sdk_init/lv_init 之后调用,uclibc 静默丢弃后续
     * stdout 输出)。setbuf(stdout,NULL) 置于 main 最顶端,每行 printf 立即落盘。 */
    setbuf(stdout, NULL);

    /* ★本进程先当"常驻 supervisor"(看门狗),由它 fork 出真正的 app 子进程。
     *   为什么必须这样(2026-09-26 真机教训):旧实现是"守卫 execv 成新 app",
     *   守卫身份只活在一次重生里 —— 那一次重生失败(内存打满时 exec 必然被 OOM 秒杀)
     *   设备就永久哑掉(实测挂了 24 分钟)。详见 ic_supervisor_run 的注释。
     *   IC_GUARDED=1 由 supervisor 设给 app 子进程,防"一代套一代";
     *   IC_NO_GUARD=1 用于单实例调试(直接跑 app,不常驻看护)。
     *
     * ★这一支必须排在**拿单实例锁之前**:app 锁只属于 app 子进程。supervisor 若先持锁,
     *   它 fork 出的 app 就撞锁自退(旧实现踩过这个死循环,见 ic_main.c 注释)。 */
    if (getenv("IC_NO_GUARD") == NULL && getenv("IC_GUARDED") == NULL)
        ic_supervisor_run(argc, argv);      /* 不返回 */

    /* ★ 单实例锁:挡掉"第二个 app 实例"(rc.local 与 /etc/config/app.sh 各拉一次、
     * 或人工再跑一次)。拿不到锁即自退,不残留(进程死时内核自动释放)。 */
    ic_single_instance_guard();
    ic_fault_arm();
    ic_fault_thread_setup();          /* 主线程的独立信号栈 */
    signal(SIGTERM, ic_term);
    signal(SIGINT,  ic_term);
    signal(SIGHUP,  ic_term);
    anyka_sdk_init();

    printf("[main] app start, ver=%s\n", IC_VERSION_STR);

	lv_init();
    lv_port_disp_init();        // 显示器初始化
    lv_port_indev_init();       // 触摸屏初始化

    /* 启动即铺主页底色:ak_vo_open(param.init_mode=AK_VO_INIT_WHIHE) 会让 LCD 先整屏
     * 纯白,而 UI 要到 ic_main_init 末尾(ic_ui_init)才首次刷帧 —— 中间 RTSP/摄像头/
     * WiFi 连网那几秒全是白屏。这里在联网前按 LVGL 字节序 [B,G,R] 填满 GUI 图层并刷新,
     * 把白色硬件帧换成主页同色深蓝,启动无白屏。 */
    {
        lv_color_t c = CLR_BG;   /* 0x070A10 → LE 字节 [B,G,R,A]=[0x10,0x0A,0x07,0x00] */
        const uint8_t rgb[3] = { ((const uint8_t *)&c)[0],
                                 ((const uint8_t *)&c)[1],
                                 ((const uint8_t *)&c)[2] };
        uint8_t *g = (uint8_t *)anyka_gui_info.vir_addr;
        for (size_t i = 0, n = (size_t)ANYKA_LCD_W * ANYKA_LCD_H; i < n; i++)
            memcpy(g + i * 3, rgb, 3);
        ak_vo_refresh_screen(AK_VO_REFRESH_GUI_GROUP);
        printf("[main] startup bg fill done (deep-blue)\n");
    }

    //创建时钟线程
    int r = ak_thread_create(&tick_tid , tick_thread , NULL , ANYKA_THREAD_MIN_STACK_SIZE , ANYKA_THREAD_PRIO_HIGH);
    if(0 != r)
    {
        anyka_perror("[ create tick thread failed ]" , r);
        return -1;
    }
    ak_thread_detach(tick_tid);

    ic_main_init();

	while(anyka_lvgl_run)
    {
        ak_sleep_ms(anyka_lvgl_period_ms);
        lv_timer_handler(); //运行所有lvgl的timer，调用之前先lv_tick_inc
    }

    ic_app_exit(0);
    return 0;   /* 不可达 */
}
