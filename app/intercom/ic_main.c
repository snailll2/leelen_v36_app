#include "ic_main.h"
#include "ic_timesync.h"
#include "ic_addr.h"
#include "ic_aes.h"
#include "ic_ui.h"
#include "ic_action.h"
#include "ic_config.h"
#include "ic_entity.h"
#include "ic_web.h"
#include "ic_sdp.h"
#include "ic_sdp_server.h"
#include "ic_capture.h"
#include "ic_screen.h"
#include "ic_wifi.h"
#include "ic_eth.h"
#include "ic_common.h"
#include "ic_camera.h"
#include "ic_audio.h"
#include "ic_rtsp.h"
#include "ic_net_audio.h"

#include <stdio.h>
#include <string.h>
#include <time.h>
#include <pthread.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/file.h>
#include <netinet/in.h>
#include <arpa/inet.h>

/* 全局上下文(ic_common.h 声明,由本模块提供,供音视频 hook 预留) */
struct ic_context g_ic;

/* 单实例守卫:RAM 启动时 /etc/init.d/rc.local 的 GT911 自启块与 /etc/config/app.sh
 * (经 main.sh→service.sh)各会拉起一次 app,双实例抢 8080/capture,输家 web
 * 线程 bind EADDRINUSE 静默退出 → 留下一台"web 永远死"的哑机(2026-09-13 实测
 * 两实例并存:PID382 持 8080,PID428 bind 失败)。这里在 /tmp(tmpfs,每次开机
 * 清空,零 flash 写)上用 flock 保证全机仅一个实例存活,第二个拿不到锁即退出;
 * 进程崩溃/被杀时内核自动释放锁,不残留。
 *
 * ★ 调用时机很关键:必须由 **app 自己**拿锁,而不是让 supervisor 拿。
 *   2026-09-25 晚串口实证的死循环根因 = 拿错人:被淘汰的第二个实例**先 fork 了
 *   守卫、后撞锁退出** → 守卫成为孤儿(getppid()!=me 立刻成立)→ 它去重生 app
 *   → 新实例又撞锁退出 → 每隔几秒刷一次
 *     "[guardian] 主进程(pid N)已退出 → 重启 app" + "[app] another instance holds lock"
 *   直到真实例死亡为止(期间白烧 CPU、串口刷屏,看起来像"整机失联")。
 *   2026-09-26 起守护进程改成常驻 supervisor(main.c 的 ic_supervisor_run):它**不持**
 *   这把锁,只由它 fork 出的 app 子进程拿 —— main() 里 supervisor 那一支也刻意排在
 *   本调用之前。supervisor 要判断"是否已有实例在跑"时用 sup_app_lock_free() 探一下。 */
static int s_lock_fd = -1;

int ic_single_instance_guard(void)
{
    if (s_lock_fd >= 0) return 0;                /* 幂等:已持锁(早期调过一次) */
    int fd = open(IC_LOCK_PATH, O_CREAT | O_RDWR, 0666);
    if (fd < 0) return -1;                       /* 打不开锁文件不阻断启动 */
    if (flock(fd, LOCK_EX | LOCK_NB) != 0) {
        printf("[app] another instance holds lock, exiting\n");
        _exit(0);
    }
    /* 持锁到进程退出:不 close(fd)。
     * 但必须 FD_CLOEXEC:app 起 wifi 会 fork+exec wpa_supplicant/udhcpc,
     * 子进程继承本 fd 并代持 flock → 主 app 被杀/重起后锁被 wifi 子进程
     * 攥到死,后续所有重启都 "holds lock" 退出(2026-09-18 实机 19572/19596
     * 代持,重启 app 三次全败)。exec 时子进程自动释放,锁只随 app 本生命周期。 */
    fcntl(fd, F_SETFD, FD_CLOEXEC);
    s_lock_fd = fd;
    return 0;
}

void ic_single_instance_guard_child_cleanup(void)
{
    if (s_lock_fd >= 0) { close(s_lock_fd); s_lock_fd = -1; }
}

/* ============================================================================
 * 内核日志降噪自愈 + 内存水位(2026-09-26,针对"跑一会儿整机 panic")
 *
 * 背景(真机实证):rc.local 里那两行降噪只在**开机执行一次**:
 *     echo 1 > /proc/sys/kernel/printk                      (console loglevel → KERN_ALERT)
 *     echo 0 > /sys/module/atbm6032/parameters/atbm_printk_mask
 * 但只要**重新 insmod / 重载 WiFi 驱动**(app 的 WiFi 路径就会),两者都会被复位 ⇒
 * `[atbm_log]`/ADC/解码 no_frame 打印洪水回来(实测 12 秒 30KB),这些 printk 走 115200
 * 串口控制台是**同步持锁**写,会拖慢 WiFi/I2C(触摸)时间敏感路径 —— 表现为"跑一会儿卡死".
 * 这里每 10s 核对一次并在被复位时立刻改回(自愈,不再依赖开机那一次)。
 *
 * 顺带把内核保留水位抬到 4MB:本机 39.5MB、ION 占 20MB,监控跑起来只剩 5~8MB,
 * 任何瞬时分配(抓拍 ~1MB/大关键帧)就能把 PID 1 的分配打失败 —— 而 **PID 1 不可杀**,
 * OOM killer 找不到受害者 ⇒ 内核直接 panic(串口原话:"init: page allocation failure" +
 * "out-of-memory" 且没有一行 "Killed process")。抬高水位让内核更早回收/更早拒绝用户态
 * 分配,把失败挡在不可杀的 PID 1 之外。
 * ========================================================================== */
static int file_read_long(const char * path, long * out)
{
    FILE * f = fopen(path, "r");
    if (!f) return -1;
    long v = -1;
    int ok = (fscanf(f, "%ld", &v) == 1);
    fclose(f);
    if (ok && out) *out = v;
    return ok ? 0 : -1;
}

static void file_write_str(const char * path, const char * val)
{
    FILE * f = fopen(path, "w");
    if (!f) return;
    fputs(val, f);
    fclose(f);
}

static void * ic_sysnoise_guard(void * arg)
{
    (void)arg;
    long fixed_pk = 0, fixed_mask = 0;
    for (;;) {
        static int tick = 0;
        long v = 0;
        int do_noise = ((tick++ % 5) == 0);   /* 降噪检查保持 ~10s 一次 */
        if (do_noise)
        /* 1) console loglevel:被复位(>1)就压回 1 */
        if (file_read_long("/proc/sys/kernel/printk", &v) == 0 && v > 1) {
            file_write_str("/proc/sys/kernel/printk", "1");
            if (fixed_pk++ < 3)
                printf("[sys] printk 被复位(%ld) → 压回 1(降噪自愈)\n", v);
        }
        /* 2) atbm 驱动日志掩码:非 0 就清零(驱动重载后会复位) */
        if (file_read_long("/sys/module/atbm6032/parameters/atbm_printk_mask", &v) == 0 && v != 0) {
            file_write_str("/sys/module/atbm6032/parameters/atbm_printk_mask", "0");
            if (fixed_mask++ < 3)
                printf("[sys] atbm_printk_mask 被复位(%ld) → 清 0(降噪自愈)\n", v);
        }
        /* ★内存看门狗(2026-09-26):本机 39.5MB、ION 占 20MB,一旦 MemFree 掉到 3MB 以下,
         * 内核 OOM 很可能把 app/getty/telnetd 成批杀掉(表象"web 卡死、整机失联"),而那时
         * 已经没有任何 shell 能读日志。所以这里**提前**把告警直写 /dev/console(write(),
         * 不用 fopen 免得阻塞)—— printk 被压到 1 时,这是唯一还能从串口读到的通道。 */
        {
            static int warned = 0;
            FILE * mf = fopen("/proc/meminfo", "r");
            if (mf) {
                char l[128]; long free_kb = -1, avail_kb = -1;
                while (fgets(l, sizeof l, mf)) {
                    if (free_kb < 0 && sscanf(l, "MemFree: %ld", &free_kb) == 1) continue;
                    if (avail_kb < 0 && sscanf(l, "MemAvailable: %ld", &avail_kb) == 1) break;
                }
                fclose(mf);
                /* ★主动回收(2026-09-27 OOM 缓解):内存一紧就先动手,别等 3MB。
                 * 门槛**双看** MemFree/MemAvailable —— 真机融化全程 MemFree≈10MB
                 * (min_free_kbytes 水位之上)而 MemAvailable 只有 2.7~4.2MB,只盯
                 * MemFree 的旧门槛**一次都没触发**。app RSS 稳定(无泄漏),死因是
                 * 分配尖峰/碎片(8KB order-1:内核线程栈每条都吃)在可用余量耗尽时
                 * 失败 → OOM killer 选中 oom_score_adj=+500 的 app(→ 连锁带走
                 * wpa_supplicant ⇒ 网络整机失联,只能断电)。compact_memory 把碎页
                 * 拍拢,drop_caches 收 pagecache(实测 cached≈10MB 可回收;/tmp 是
                 * tmpfs 不受影响,/usr 是 squashfs 重读代价可接受);30s 限频防抖。 */
                static time_t last_reclaim = 0;
                /* ⚠️节奏(2026-09-27 三次教训):**drop_caches 不能常开** —— 它把
                 * /usr(squashfs)的代码页一起丢掉,全进程随即陷入缺页风暴,真机实测
                 * web 请求被拖到 110s、s_heavy_mx 连环 503。而单纯高频 compact 也在
                 * 紧内存下与直接回收抢锁。最终策略:只 compact_memory(拍碎页,不动
                 * 代码页/缓存,专治 order-1 8KB 连续页拿不到),300s 限频、门槛压到
                 * avail<3584(常态 ~4MB,真吃紧才触发)。真正缓存饿死再人工
                 * drop_caches,不让它自动跑。 */
                if (free_kb >= 0 &&
                    (free_kb < 6144 || (avail_kb >= 0 && avail_kb < 3584)) &&
                    time(NULL) - last_reclaim >= 300) {
                    last_reclaim = time(NULL);
                    file_write_str("/proc/sys/vm/compact_memory", "1");
                    printf("[mem] MemFree=%ldkB MemAvail=%ldkB → compact_memory(碎片回收)\n",
                           free_kb, avail_kb);
                }
                if (free_kb >= 0 && (free_kb < 3072 || (avail_kb >= 0 && avail_kb < 2560))) {
                    long rss_pages = -1;
                    char sp[64]; snprintf(sp, sizeof sp, "/proc/%d/statm", (int)getpid());
                    FILE * sf = fopen(sp, "r");
                    if (sf) { if (fscanf(sf, "%ld", &rss_pages) != 1) rss_pages = -1; fclose(sf); }
                    char msg[224];
                    int n = snprintf(msg, sizeof msg,
                        "[memwarn] MemFree=%ldkB MemAvail=%ldkB app_rss=%ldkB ver=%s\n",
                        free_kb, avail_kb, rss_pages > 0 ? rss_pages * 4 : -1, IC_VERSION_STR);
                    int fd = open("/dev/console", O_WRONLY | O_NONBLOCK);
                    if (fd >= 0) {
                        ssize_t w = write(fd, msg, (size_t)n); (void)w;
                        /* 附 buddyinfo:死因线索是 order-1(8KB 连续页,内核线程栈)
                         * 拿不到 —— free/avail 看不出碎片,把伙伴分布钉在 console 上,
                         * 断电前这是唯一还在的证据通道(printk=1 时内核消息不进 console)。 */
                        FILE * bf = fopen("/proc/buddyinfo", "r");
                        if (bf) {
                            char bl[192];
                            if (fgets(bl, sizeof bl, bf)) {
                                ssize_t w2 = write(fd, bl, strlen(bl)); (void)w2;
                            }
                            fclose(bf);
                        }
                        close(fd);
                    }
                    if (warned++ < 5) printf("%s", msg);   /* 同时也进 /tmp/ic.log */
                }
            }
        }
        sleep(2);   /* 2026-09-26:10s 太粗 —— 预览的 malloc 尖峰是秒级的,抓不到;改 2s */
    }
    return NULL;
}

static void ic_sysnoise_guard_start(void)
{
    static int started = 0;
    if (started) return;
    started = 1;
    pthread_t t;
    if (pthread_create(&t, NULL, ic_sysnoise_guard, NULL) == 0) pthread_detach(t);
    else started = 0;

    /* 内核保留水位 → 5MB(见上:避免失败落在不可杀的 PID 1 上)。
     * 2026-09-26 由 4MB 抬到 5MB:串口抓到的 panic 是"大块连续分配(squashfs 读页
     * 解压缓冲)在 MemFree 只剩 5.3MB 时失败 → OOM → 无受害者 → panic"。水位抬到 5MB
     * (≈low watermark)让内核更早回收,给这种大块分配留出连续空间。 */
    long cur = 0;
    if (file_read_long("/proc/sys/vm/min_free_kbytes", &cur) == 0 && cur < 5120) {
        file_write_str("/proc/sys/vm/min_free_kbytes", "5120");
        long now = 0;
        file_read_long("/proc/sys/vm/min_free_kbytes", &now);
        printf("[sys] min_free_kbytes %ld → %ld kB(抬高保留水位,防 PID1 分配失败→panic)\n", cur, now);
    }
}

/* 内存自愈哨兵(2026-10-07):真机连跑 7 天后 fork 全灭(errno=12),网络/串口彻底瘫痪
 * (疑似慢泄露,量级 ~20B/s,源待监控斜率定位)。防御 = MemAvailable 连续 3 次(间隔 60s)
 * 低于 4MB 时主动优雅退出,交看门狗重启整机 —— 把"瘫痪一周"变成"自愈 ~1 分钟"。
 * 3 次连续确认:躲开瞬时大分配(OTA 下载/抓拍)造成的误判。 */
static void * mem_guard_thread(void * arg)
{
    (void)arg;
    int low = 0;
    for (;;) {
        ak_sleep_ms(60000);
        FILE * f = fopen("/proc/meminfo", "r");
        if (!f) continue;
        char l[128];
        long avail = -1;
        while (fgets(l, sizeof l, f))
            if (sscanf(l, "MemAvailable: %ld kB", &avail) == 1) break;
        fclose(f);
        if (avail < 0) continue;
        if (avail < 4096) {
            low++;
            printf("[mem-guard] MemAvailable %ldkB 低水位(%d/3)%s\n", avail, low,
                   low >= 3 ? " → 优雅退出,看门狗重启自愈" : "");
            if (low >= 3) {
                printf("[mem-guard] 谁在泄露请看 /tmp/mem_watch.log 与 smaps 现场\n");
                sleep(2);
                _exit(0);              /* 看门狗喂食随之停止 → 整机重启 */
            }
        } else {
            if (low) printf("[mem-guard] 内存回升 %ldkB,计数清零\n", avail);
            low = 0;
        }
    }
    return NULL;
}

/* 统一装配:UI/HA/Web 控制面 + Anyka 音视频后端全开。 */
void ic_main_init(void)
{
    ic_single_instance_guard();   /* 全机单实例:杜绝双进程抢 8080/capture */
    ic_sysnoise_guard_start();    /* 日志降噪自愈 + 抬高内核保留水位(见上) */
    ic_action_init();     /* 状态位/脏标记清零 */
    ic_screen_init();     /* 屏幕状态(默认开),背光驱动由外部注册(须在 cfg_load 前,否则亮度被重置) */
    ic_cfg_load();        /* 读 HA 配置 + 工程/应用配置;装载亮度推给背光 */
    {                     /* 内存自愈哨兵(见 mem_guard_thread 注释) */
        pthread_t t;
        if (pthread_create(&t, NULL, mem_guard_thread, NULL) == 0) pthread_detach(t);
    }

    /* 把持久化的交互状态同步进动作层(开机保持免扰/亮度) */
    ic_action_set(IC_SW_DND, ic_cfg_app()->dnd ? 1 : 0, 0);

    memset(&g_ic, 0, sizeof(g_ic));
    g_ic.video_w  = IC_DEF_WIDTH;
    g_ic.video_h  = IC_DEF_HEIGHT;
    g_ic.video_fps = IC_DEF_FPS;
    g_ic.disturb_mask = 0;

    /* Anyka 音视频后端(B 方案核心,参照 BSP intercom 样例时序):
     * RTSP 服务 → 双工音频 → 采集编码线程往 RTSP 喂帧。 */
    ic_rtsp_server_start(IC_RTSP_PORT, IC_DEF_USER, IC_DEF_PASS);
    /* IC_NO_AUDIO=1 时不启音频(VQE/AEC) —— 诊断用:H.264 硬解与音频 VQE 并发疑似冲突 */
    if (getenv("IC_NO_AUDIO") == NULL) {
        ic_audio_start(IC_DEF_SAMPLE_RATE, IC_DEF_SAMPLE_BIT, IC_DEF_AUDIO_CHN);
        ic_net_audio_start(IC_NET_AUDIO_PORT);   /* UDP 网络对讲(通话时才收发) */
    } else {
        printf("[main] IC_NO_AUDIO=1: 跳过音频/VQE(诊断)\n");
    }
    ic_camera_start(NULL, g_ic.video_w, g_ic.video_h, g_ic.video_fps);

    ic_wifi_start();      /* 上 WiFi 驱动 + wpa + dhcp(连网) */
    ic_eth_start();       /* 有线 eth0:按持久配置(DHCP/静态)拉起 */

    ic_entity_sync_init();/* 装配:建实体注册表(cards + 本机 leelen 实体) */
    ic_entity_start();    /* 起通用 HA 实体引擎后台线程(未配则空转,配置后自动连 WS) */
    ic_addr_init();        /* 原厂 addr_tab:号码→IP(静态表 + 组播 239.0.0.10:9876) */
    ic_cfg_cam_addr_apply(); /* 门禁配置里存的 IP 压过 addrtab(用户配置优先) */
    /* 现场网门禁发现必须走 eth0:默认路由在 wlan0,不指定出接口会把组播/广播从 WiFi 发出,
     * 现场网门禁收不到查询(实测只听到自己 WiFi 回环 → 门禁全部"未解析")。
     * 从持久 eth 配置取现场网 IP+掩码,设组播出接口 + 定向广播到网段末地址。 */
    {
        int dhcp = 1; char eip[32]="", emask[32]="", egw[32]="", edns[32]="";
        if (ic_eth_cfg_get(&dhcp, eip, sizeof eip, emask, sizeof emask,
                           egw, sizeof egw, edns, sizeof edns) == 0 &&
            !dhcp && eip[0] && emask[0]) {
            ic_addr_set_mcast_if(eip);
            unsigned int ipn = ntohl(inet_addr(eip));
            unsigned int mkn = ntohl(inet_addr(emask));
            struct in_addr bia; bia.s_addr = htonl(ipn | (~mkn));
            char bs[24]; snprintf(bs, sizeof bs, "%s", inet_ntoa(bia));
            ic_addr_add_bcast(bs);
            printf("[main] 现场网发现出接口=%s 定向广播=%s\n", eip, bs);
        }
    }
    ic_aes_selftest();     /* AES-128 自测(FIPS-197/NIST 向量):发现报文载荷解密用 */
    ic_timesync_start();  /* 日期时间自动同步(HA HTTP Date 头 → settimeofday → hwclock -w) */
    ic_capture_init();    /* 屏显抓帧 + PNG(Web 远程投屏 /api/frame /api/snap) */
    ic_web_start();       /* 起 8080 管理页(HA 配置/实体发现/卡片管理/远程投屏) */
    ic_ui_init();         /* 建主题 + 切屏状态机,默认进主页 */

    /* 现场网监控/对讲/解锁协议核心自检(真机样本逐字节复现;失败打一行但不起会话)。
     * 会话由 Web POST /api/sdp/start 按需拉起。 */
    printf("[sdp] selftest rc=%d\n", ic_sdp_selftest());

    /* 被叫监听:空闲时监听 5060 呼入 INVITE(来电振铃/应答)。
     * 与 ic_sdp_client 互斥:主叫 start 会停它,stop 后自动恢复。 */
    ic_sdp_server_start();
}