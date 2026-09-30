#include "ic_monitor.h"                  /* 本模块对外原型(此前漏包含 → ic_monitor_stop_file 隐式声明告警) */
#include "ic_ui.h"
#include "ic_win.h"
#include "ic_preview.h"
#include "ic_config.h"
#include "ic_addr.h"
#include "ic_sdp_client.h"               /* 门禁监控:现场网 SDP */

/* lv_img 尺寸(与 ic_vdec 输出一致);不随远端源分辨率变化 */
/* 监控视频缓冲/窗口尺寸。★ 必须是**标准尺寸**且与解码源同尺寸,理由(2026-09-25 探针实测定论):
 *   ① 厂商 MJPEG 解码器只认**标准 sc**,而 sc=源尺寸(640x480)是它唯一稳定认的档
 *      (sc=640x360 ✗ send 被拒永不吐帧;sc=0 ✗ open 直接失败);
 *   ② 1:1 快速转换要求"解码输出尺寸 == 显示缓冲尺寸" ⇒ 显示缓冲就用 640x480,
 *      于是 sc=源尺寸 ✓ 与显示尺寸相等 ✓ → 我们的 YUV→ARGB 走 1:1(免采样除法),
 *      实测每帧 750ms → 244ms(约 3 倍)。
 *   ③ 屏 1024x600,视频窗 (196,90) 640x440 ⇒ 196+640=836 ≤ 1024、90+440=530 ≤ 600,放得下。
 * 不再别名 IC_PREV_W/H:那套 640x360 是 preview/录像/对讲共用的,别动全局。 */
#define MON_X  196                /* 视频窗左上角(2026-09-29 布局:视频窗/左列表/右按钮列 上下沿都对齐) */
#define MON_Y  90
#define MON_W  640
/* 高 440:窗底 530,下方 70px 放状态行(名字/编码/速率);左列表与右侧按钮列同为 y=90..530。
 * 垂直只把 480 行源压 8%,观感几乎无差。改布局只动本组宏 + ic_build_monitor 的控件坐标。 */
#define MON_H  440
#include "ic_entity.h"
#include "ic_vdec.h"
#include "ic_rtspc.h"
#include "ic_sps.h"
#include "ic_jpeg.h"
#include "ic_mjpeg.h"
#include "ic_capture.h"                  /* H.264 预览补帧:ic_capture_jpeg_rect(区域 VENC) */
#include "ic_config.h"
#ifdef IC_PLATFORM_AK
#include "../ak37e/vo.h"                 /* anyka_gui_info.vir_addr(诊断采样) */
#endif

#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <time.h>
#include <sys/time.h>                    /* gettimeofday:算显示帧率 */
#include <sys/stat.h>
#include <pthread.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <sys/types.h>
#include <netinet/in.h>
#include <arpa/inet.h>

/* =========================================================
 *  监控屏(IC_WIN_MONITOR)—— 门口机(门禁)监控
 *
 *  本设备无摄像头 → 监控 = 现场网门口机 SDP 监控。
 *  左侧一列门禁按钮(来自 cameras.json 的门口机号码),点击切换该路:
 *    号码 → ic_addr 解析 IP → ic_sdp_client_start(监视 INVITE)
 *         → 门口机推 JPEG → ic_monitor_feed_jpeg 软解上屏
 *  底部操作:解锁(0x0216)/挂断(0x0214)/抓拍。
 *  旧 rtsp/http/camera 源代码保留(兼容,但设备无摄像头实际不会配)。
 * ========================================================= */

static lv_obj_t * g_img = NULL;
static lv_obj_t * g_mode_lbl = NULL;     /* 左下状态文本 */
static lv_obj_t * g_snap_btn = NULL;     /* 抓拍 */
static lv_obj_t * g_snap_lbl = NULL;
static lv_obj_t * g_unlock_btn = NULL;   /* 解锁 */
static lv_obj_t * g_hangup_btn = NULL;   /* 挂断 */
static lv_obj_t * g_door_list = NULL;    /* 左侧门禁按钮列容器 */
static lv_timer_t * g_timer = NULL;
static int g_active = 1;                 /* 是否显示实时画面 */
static int g_lens = 0;                   /* 当前门禁:0..count-1 */
static lv_img_dsc_t g_dsc;               /* 32bit 真彩图源,指向当前帧缓冲 */

static int g_remote = 0;                 /* 当前镜头是 rtsp:// 远端 */
static int g_filemode = 0;               /* 诊断:正在回放本地裸流文件 */
static volatile int s_dsc_dirty = 0;     /* 解码缓冲已就绪,等 UI 线程换图源(等价 s_disp_req=1) */
static volatile int s_frun = 0;
static pthread_t s_ftid;
static int s_ftid_ok = 0;
static unsigned char * s_fbuf = NULL;
static int s_fbuflen = 0, s_ffps = 15, s_fbcap = 0;
static int s_fpref_out = -1;
/* sc 默认 2 = 让 VPU 缩放到显示尺寸(与 ic_vdec 的默认一致)。若这里留 -1,回放前
 * ic_vdec_set_pref() 会把它覆盖成"sc=源尺寸",于是又回到我们软件采样缩放(每帧 ~750ms)。 */
static int s_fpref_sc  = -1;  /* 透传给 ic_vdec_set_pref;-1=sc 用源尺寸(原始行为;非标准 sc 会让解码器不吐帧,见 ic_vdec.c) */
static int s_src_hint_w = 0, s_src_hint_h = 0;  /* 源分辨率提示(文件回放用;RTSP 走 ic_rtspc 查询) */

/* 外部摄像头(MJPEG)的显示缓冲:软解结果直接落这里,不碰 VPU */
static unsigned char * s_jbuf = NULL;
static unsigned char * s_scratch = NULL;   /* 软解中转(原为函数内 static,提到文件作用域以便硬解时释放) */
static unsigned char * s_lastjpg = NULL;   /* 最近一帧原始 JPEG(Web /api/door/stream) */
static int s_lastjpg_cap = 0;
static volatile int s_lastjpg_len = 0;
static volatile long s_lastjpg_seq = 0;    /* 帧序号:Web MJPEG 流据此只发新帧 */
static volatile long long s_lastjpg_ms = 0;/* 最近一帧到达时刻:判"门禁画面是否在流"(见 video_rect) */

/* 保护 s_lastjpg 缓冲/容量。为什么要锁:生产者(收流线程)在大帧到来时 realloc 换缓冲,
 * 而 Web 线程正在读它发出去 —— 直接把指针交出去就是 use-after-free;同缓冲 memcpy
 * 也会撕裂帧(半旧半新)。有了这把锁,Web 侧统一走 ic_monitor_copy_last_jpeg()。 */
static pthread_mutex_t s_jpg_mx = PTHREAD_MUTEX_INITIALIZER;
/* ★监控图源的**唯一**入口(2026-09-26)。
 * 为什么必须集中:g_dsc 声明的是 MON_W×MON_H×4(=1.1MB),LVGL 完全信任这个声明去读
 * data。历史上这里把 640x360 的本地预览缓冲(ic_preview_buf,900KB)当图源指进来 ——
 * 于是 LVGL 按 640x440 读了 300KB 越界。以前那块是**静态 BSS 数组**,越界只是读到
 * 别的 BSS(不崩,顶多花屏),所以这个坑一直没暴露;2026-09-26 把预览缓冲改成
 * malloc(省 900KB 常驻)后,越界正好落在映射末尾 ⇒ 一开监控就 SIGSEGV
 * (真机:pc 落在 lv_draw_span+0x388 ← lv_draw_label,addr 恰好是缓冲映射末尾)。
 * 规矩:这里只接受 MON 同尺寸缓冲(s_jbuf / ic_vdec_buf);要"没有画面"就传 NULL
 * (lv_img_set_src(...,NULL) = 不画,而不是指一块尺寸不对的缓冲)。 */
static void mon_set_src(const unsigned char * buf)
{
    if (!g_img) return;
    if (!buf) { lv_img_set_src(g_img, NULL); return; }
    g_dsc.data = buf;
    lv_img_set_src(g_img, &g_dsc);
}

static volatile int s_disp_req = -1;            /* 请求 UI 线程切显示缓冲:0 本地 1 vdec 2 jpeg */
static int s_jdec_ms = 0, s_jdec_w = 0, s_jdec_h = 0;
/* ★2026-09-26 起默认**开**(0=允许 H.264 硬解)。
 * 历史:当年 H.264 硬解会让内核崩(设备重启),所以默认禁、文件回放甚至直接拒收 H.264。
 * 但根因已查清并修掉(ION DMA 与内核内存重叠 → DTB 缩 ION 到 12M 且撤销 no-map;
 * 内存被打满 → 内存阀门 + supervisor/m 首选受害者),今天真机实测复现不了:
 *   真 720p H.264 文件(949KB/57AU)回放 → 出 52 帧;连跑 4 轮,设备全程健康
 *   (RSS 10.5MB / MemFree 15.7MB),放完自动回 JPEG 会话。
 * 仍保留运行期开关:POST /api/monitor {"hw":0} 可退回禁用(排查/异常时用)。*/
static volatile int s_hw_h264_disabled = 0;     /* H264 硬解在本 BSP 会崩内核 → **默认禁用**(POST /api/monitor {"hw":1} 可开) */
static int s_mj_codec_jpeg = 0;                 /* 当前远端源是 JPEG/MJPEG(走软解) */
#define DISP_LOCAL 0
#define DISP_VDEC  1
#define DISP_JPEG  2
/* 远程控制请求(HTTP 线程只写标志;由常驻 lv_timer 在 UI 线程消费,避免跨线程碰 LVGL) */
static volatile int s_req_open = 0;      /* 1 = 请打开监控屏 */
static volatile int s_req_lens = -1;     /* >=0 = 请切到该镜头 */
static volatile int s_req_file = 0;      /* 1 = 请回放 s_req_path */
static char s_req_path[160] = "";
static int  s_req_fps = 15;
static volatile int s_sdp_on = 0;        /* 1 = SDP 现场网监控激活(不切镜头,保持硬解) */
static volatile int s_req_sdp_on = 0;    /* 1 = 请开 SDP 监控屏 */
static volatile int s_req_wipe = 0;      /* 1 = 请全屏重绘(抹掉 VO 硬写残留的视频像素) */
static lv_timer_t * g_req_timer = NULL;
static void mon_req_timer_cb(lv_timer_t * tm);   /* 前向:init 里先注册 */

/* 显示/源状态(原本的全局在早前一次改写里被误删,这里补回) */
static int g_vdec_codec = -1;            /* 已打开解码器的编码类型 */
static char g_cur_url[160];              /* 当前拉流地址(重入屏时复用) */

/* 前向声明:文件回放要用到远端停止(定义在后面) */
static void remote_stop(void);
static void door_list_refresh(void);
static void cur_door_num(char * out, int cap);
static void refresh_source(void);        /* 前向:会话自愈重启要用(定义在门禁切换段) */
/* 前向:硬解帧是否走 VO 硬转上屏(feed_get 用;定义见 mj_hw_enabled 之后) */
static void sync_vdec_gui_target(void);
/* 前向:H.264/H265 专属取帧线程(定义见 mon_frame_cb 之后) */
static void h264_get_start(void);
static void h264_get_stop(void);
/* 前向:显示帧率计数(定义见 mj_hw_enabled 之后;mon_jpeg_cb 里要用) */
static void disp_frame_tick(void);

/* ★VO 硬写 GUI 层的总门(2026-09-28 用户实测"退回首页,监控画面没有消失,还叠在首页上"):
 * VO 是把解码帧直接写进 GUI 图层缓冲(= LVGL 自己的 framebuffer),**绕过 LVGL 对象树** ——
 * 屏切走后只要还有人写,画面就永远叠在新屏上,LVGL 怎么重绘都盖不住后续的写。
 * 所以所有硬写点(取帧线程/mon_timer/feed_get 的目标)都必须过这道门:只有监控屏
 * 可见时才许硬写;monitor_pause 里再清目标 + 延时全屏重绘抹掉残留像素。 */
static int mon_blit_on(void)
{
    return g_active && ic_ui_active() == IC_WIN_MONITOR;
}

/* 当前有没有屏要这份解码画面:监控屏(VO 硬写或软转 s_buf)或对讲屏(软转 s_buf,
 * ic_monitor_sdp_poll 读)。都没有(如对讲中回了首页)就**别喂解码器**:实时流丢帧
 * 正好,省下的是软转 CPU 与 MJPEG 单张模式的厂商库调用。喂得少不等于看门狗可以
 * 误判"显示停滞"把在跑的会话自愈重启掉,所以丢帧时照样 tick(见调用点)。 */
static int mon_show_video(void)
{
    return mon_blit_on() || ic_ui_active() == IC_WIN_TALK;
}

/* 外部摄像头 JPEG 帧回调(在 mjpeg/rtsp 收流线程里跑)。
 * 优先走**硬件** MJPEG 解码(2026-09-19 修正用法后实测可出帧:编码器给的
 * YUV420SP + sc=源尺寸 + 有限输入 end_stream);硬解打不开时回落软件解码(tjpgd)。
 * 全程只置显示请求,不碰 LVGL。 */
static int mon_jpeg_cb(void * ctx, const unsigned char * jpg, int len, unsigned long long ts_ms)
{
    (void)ctx; (void)ts_ms;
    if (!g_remote && !g_filemode) return 1;          /* 已切走 → 让会话结束 */

    if (!ic_vdec_is_open() || g_vdec_codec != IC_VDEC_MJPEG) {
        int jw = 0, jh = 0;
        ic_jpeg_size(jpg, len, &jw, &jh);
        ic_vdec_set_out(MON_W, MON_H);
        if (ic_vdec_open(jw, jh, IC_VDEC_MJPEG) == 0) {
            g_vdec_codec = IC_VDEC_MJPEG;
            printf("[monitor] 硬解 MJPEG 打开(源 %dx%d)\n", jw, jh);
            s_dsc_dirty = 1;
            s_disp_req = DISP_VDEC;
        } else {
            /* 软解兜底 */
            if (!s_jbuf) s_jbuf = (unsigned char *)malloc((size_t)MON_W * MON_H * 4);
            if (!s_jbuf) return 1;
            if (ic_jpeg_decode(jpg, len, s_jbuf, MON_W, MON_H) == 0) {
                s_jdec_ms = ic_jpeg_last_ms();
                ic_jpeg_last_size(&s_jdec_w, &s_jdec_h);
                s_disp_req = DISP_JPEG;
            }
            return 0;
        }
    }
    sync_vdec_gui_target();
    if (ic_vdec_feed_get(jpg, len) == 1) disp_frame_tick();   /* 同线程喂+取(见注释) */
    return 0;
}

/* SDP JPEG 是否走 VDEC 硬解。**2026-09-25 起默认开**(可用 IC_MJ_HW=0 关)。
 *
 * 历史(为什么曾默认关):2026-09-24 真机实测开着会崩 —— [FAULT] sig=4 pc=PPSetupHW
 * lr=Img_SetCallbackFuns(厂商 VDEC 预编译库内部 SIGILL),崩后 /tmp 里那份二进制内容
 * 被写坏,之后任何 app 都起不来,只能断电重启。原因是非标准色度采样(门禁回 Resolution=3
 * 时常见 SOF 0x34/0x17)喂给了只认标准采样的厂商解码器。
 *
 * 改判依据(2026-09-25 真机):
 *   · 实测门禁 0006-0001/2/3 发的 JPEG 都是 **SOF0 基线 640x480、Y h=2 v=2(标准 4:2:0)**
 *     —— 正是硬解需要的采样格式(用 /api/door/stream 抓一帧解 SOF 确认);
 *   · 三个门禁逐个实测:画面正确、CPU 5-13%、**4 分钟长测 0 崩溃 0 SIGSEGV**、内存稳定;
 *   · 打开失败会自动回落软解(见下),OOM/异常死亡有守卫自动拉起(见 main.c)。
 * 另:硬解现在配合 VO 硬转(见 s_vo_gui)才有意义 —— 单开硬解只是把"软解 JPEG"换成
 * "硬解 JPEG + 我们软转 YUV→ARGB",CPU 仍高。 */
static volatile int s_mj_hw = -1;      /* -1=未初始化(用 env 初值);0/1=运行期开关 */

/* ---- 显示帧率(用户要求:监控页显示 fps) ----
 * 口径 = **每次"确实解出一帧并送显示"就 +1**(三条路径都算:VO 硬转、VDEC 硬解软转、
 * 软件 JPEG 解码),UI 定时器里按 ~1s 窗口算 fps×10,状态行每秒刷新一次。
 * 为什么不直接读解码器的帧计数:软解 JPEG 那条路不经过 ic_vdec,拿不到统一计数。 */
static volatile unsigned long s_disp_frames = 0;
/* 解码器复位连续失败次数(见自愈分支:救不回来就主动退出让 supervisor 重启) */
static int s_vdec_wedge = 0;
/* ⚠️采样时间戳必须用 long long:本机是 32 位 ARM,unsigned long 只有 32 位,
 * 毫秒级 wall-clock(≈1.7e12)会被截断 ⇒ 间隔算成 4e9 量级 ⇒ fps 恒显示 0.0
 * (2026-09-25 真机踩到:帧在动、fps 却是 0.0,就是这里)。 */
static unsigned long s_fps_mark_frames = 0;     /* 上次采样时的帧数 */
static long long     s_fps_mark_ms = 0;         /* 上次采样时刻(ms) */
static int s_fps_x10 = -1;                      /* fps×10;-1=还没量到 */
static void disp_frame_tick(void) { s_disp_frames++; }

/* ---- 收包速率(2026-09-29 用户要求:状态行不显累加包数,只显每秒量) ----
 * 与 fps 同一 1s 窗口做差:ic_sdp_client_pkts/bytes 是会话内累加计数,
 * 会话重启会清零 ⇒ 增量为负就按"从 0 起步"重定基线。 */
static long       s_pkts_mark = 0;             /* 上次采样时的收包数 */
static long       s_bytes_mark = 0;            /* 上次采样时的收包字节 */
static int        s_pkts_ps = -1;              /* pkt/s;-1=还没量到 */
static int        s_kbps = -1;                 /* KB/s */

/* ---- 硬解/VO 模式下释放软解缓冲(2026-09-26,针对内存不足) ----
 * s_jbuf(显示)与 s_scratch(中转)各 640*440*4≈1.1MB,只在**软件解码**路径用。
 * 走 VDEC 硬解 + VO 硬转时它们完全用不到,却常驻 2.2MB —— 本机 39.5MB、ION 占 20MB,
 * 监控跑起来只剩 5~8MB,任何瞬时分配都能把 PID 1 打失败 ⇒ 内核 panic(串口实证)。
 * 这里在确认走硬解时释放;若以后真需要软解,原路径仍是惰性 malloc,会自己再分配。
 * (绝不释放正在被显示引用的缓冲:仅当当前图源不是它时才放。) */
/* ============================================================================
 * 帧停滞看门狗(2026-09-26):解码器"开着、喂着、永不出帧"是实测状态
 * 证据(1.0.4 真机 4 分钟长跑):帧数卡在 726 不动,同时 send_stream 无失败、无 stall、
 * re-arm=0 —— 说明解码器收下了数据却不再吐帧(厂商库内 no_frame 轮询刷屏即其症状)。
 * 处理:连续 15s 显示帧数不涨且会话仍在 → 用 trylock 把解码器**复位关闭**;
 * 下一帧 JPEG 到来时 ic_vdec 会自行重开(见 ic_monitor_feed_jpeg 的硬解分支),
 * 等于把厂商库的状态清一遍 —— 不重启 app 就能自愈。
 * ========================================================================== */
/* 会话自愈重启的**重活部分** —— 由看门狗线程直接调用,绝不在 UI 线程做。
 * 为什么拆开(2026-09-26 用户反馈"触摸很卡顿"):整段 refresh_source() 原先交给 UI 线程跑,
 * 里面 ic_sdp_client_stop/start + 地址解析(查表失败还会做 800ms 组播发现)全是重活,
 * 每 1~2 分钟自愈一次就把 UI 线程按住一次 ⇒ 触摸跟着顿。这里只保留不碰 LVGL 的部分:
 * 停旧 SDP + 号码→IP + 重发 INVITE;状态文字/定时器交给 UI 线程下次刷新时自然更新。 */
static void mon_session_restart_worker(void)
{
    char num[IC_CAM_NUM_LEN] = "";
    cur_door_num(num, sizeof(num));

    /* ★幂等保护(2026-09-26 真机复现):**在活动会话上再 start 会挂死 web 线程**
     * (memory 里最早记的已知坑)。而"进门禁页/切镜头/点预览"都会走到这里 → stop+start
     * ⇒ 表象就是用户报的"打开 Web、点预览就挂"(实测:该请求超时,随后全部 Connection refused)。
     * 这里做同一门禁的幂等:会话已在跑且是同一门禁 ⇒ 直接返回,不动会话。 */
    {
        /* ★判据 = **会话真实在对哪台**(ic_sdp_client_peer_num),不是"上次请求过谁"。
         * 2026-09-26 用户实测"切换监控还是显示之前那个":旧判据把请求过的号码记下来,
         * 那次 start 一旦没成功(地址解析失败/被顶掉),running 的仍是对端 A 而记录已是 B
         * ⇒ 再请求 B 被判"已在跑"直接跳过(UI 显示 B、屏上是 A);看门狗自愈也被它挡住
         * (日志原文 "[monitor] 会话已在跑(0006-0001),跳过重启")。 */
        const char * peer = ic_sdp_client_peer_num();
        if (num[0] && peer[0] && strcmp(num, peer) == 0) {
            printf("[monitor] 会话已在跑(%s),跳过重启\n", num);
            return;
        }
        if (num[0] && peer[0]) {          /* 切到别的门禁:丢掉上一台残留画面 */
            printf("[monitor] 切换门禁 %s -> %s:清上一台残留画面\n", peer, num);
            ic_monitor_forget_cached_frame();
        }
    }
    if (!num[0]) return;

    if (ic_sdp_client_running()) ic_sdp_client_stop();
    if (ic_rtspc_active())  ic_rtspc_stop();
    if (ic_mjpeg_active())  ic_mjpeg_stop();
    ic_preview_set_enable(0);
    g_remote = 0;

    unsigned int ip = ic_addr_resolve_now(num, 800);   /* 表 → 6789 明文 → 9876 */
    if (!ip) { printf("[monitor] 自愈重启:门禁 %s 地址解析失败\n", num); return; }

    char ips[24]; struct in_addr ia; ia.s_addr = htonl(ip);
    snprintf(ips, sizeof(ips), "%s", inet_ntoa(ia));
    const ic_eng_cfg_t * eng = ic_cfg_eng();
    printf("[monitor] 自愈重启会话: %s -> %s\n", num, ips);
    if (ic_sdp_client_start(ips, num, eng ? eng->code : "0006-3001",
                            IC_SDP_KIND_MONITOR, NULL) != 0)
        printf("[monitor] 自愈重启 sdp start fail\n");
}

/* UI 线程只需要重新渲染状态文字(轻活) */
static volatile int s_req_restart = 0;

static void * mon_stall_watchdog(void * arg)
{
    (void)arg;
    unsigned long last = 0;
    int idle = 0;
    for (;;) {
        sleep(5);
        /* ★判"有源在跑"要算上 ic_sdp_client_running()(2026-09-27):/api/monitor 那条
         * 起会话的路**不置 s_sdp_on**,解码器卡死时看门狗以为没源在跑 → 自愈从不触发,
         * 进程一直卡着(实测 /api/exec 都被连坐 503)。 */
        if (!(s_sdp_on || g_remote || g_filemode || ic_sdp_client_running()) || !ic_vdec_is_open()) {
            last = s_disp_frames; idle = 0; continue;
        }
        if (s_disp_frames == last) {
            if (++idle >= 3) {
                printf("[monitor] 显示帧停滞 15s → 自愈:关解码器 + 重启会话\n");
                if (ic_vdec_trylock_reopen()) { printf("[monitor] 解码器已复位\n"); s_vdec_wedge = 0; }
                else {
                    /* ★厂商解码器被"卡住的线程"永久占着 ⇒ 任何复位/重开都会失败,而它连坐的
                     * **不只是 H.264**:JPEG 显示走的是同一个解码器。真机实测(2026-09-27):
                     * 一次 H.264 会话之后,JPEG 会话虽然收到 26MB/21552 包、重组也正常
                     * (`[sdp] frame#1801 size=40861 codec=1`),屏上却一直是 "No data / 0.0fps",
                     * 日志反复"解码器复位失败(线程卡着)"。
                     * 这把锁在**进程内**没有任何解除办法:持有者卡在闭源 ak_vdec_send_stream
                     * 里(厂商头文件自己写着 "only support block(0) mode now"),我们既不能杀线程
                     * 也不能抢锁。唯一能真正复位的手段就是**重启进程**。
                     * 所以连续两次救不回来就主动退出 —— 外面的 supervisor 会立刻拉起一个
                     * 干净解码器的实例(约 5s)。这比"屏幕一直 No data 直到用户断电"好得多,
                     * 也正是本轮用户反馈"打开监控就卡死"的兜底。 */
                    printf("[monitor] 解码器复位失败(线程卡着),仍重启会话\n");
                    if (++s_vdec_wedge >= 2) {
                        printf("[monitor] 解码器锁被厂商调用永久占住(连坐 JPEG)→ 主动退出让 supervisor 重启\n");
                        fflush(NULL);
                        _exit(0);
                    }
                }
                mon_session_restart_worker();   /* 重活在**本线程**做,UI 线程不受影响(触摸不顿) */
                s_req_restart = 1;              /* 只让 UI 线程刷一下状态文字 */
                idle = 0;
            }
        } else {
            idle = 0;
        }
        last = s_disp_frames;
    }
    return NULL;
}

/* ------------------------------------------------- 内存阀门(硬解路线的保命闸) ----
 * 为什么需要:用户要的默认路线是**硬解**(CPU 轻、画面顺),而真机实测硬解会慢慢吃内存
 * (3~4 分钟 MemFree 13.6MB → 0,随后内核 OOM 把 telnetd/getty/app 一起杀 ⇒ 整机失联)。
 * 关掉硬解不是选项,所以这里在**内存还没见底时**主动停掉门禁会话:ic_sdp_client_stop()
 * 会让 ic_vdec 关掉厂商解码器、把 DMA/ION 缓冲还回去,内存立刻回收;等回收到位再自动
 * 重新拉起会话。用户看到的是"画面停几秒又回来",而不是"设备失联、只能断电"。
 * 滞回:MemFree < 4MB 停、> 8MB 才恢复(避免在阈值上反复开关,每次开关都要重发 INVITE)。*/
static volatile int s_valve_off = 0;

static void * mon_mem_valve(void * arg)
{
    (void)arg;
    for (;;) {
        long free_kb = -1;
        FILE * mf = fopen("/proc/meminfo", "r");
        if (mf) {
            char l[128];
            while (fgets(l, sizeof l, mf)) {
                if (sscanf(l, "MemFree: %ld", &free_kb) == 1) break;
            }
            fclose(mf);
        }
        if (free_kb >= 0) {
            if (!s_valve_off && free_kb < 4096 && ic_sdp_client_running()) {
                s_valve_off = 1;
                printf("[monitor] 内存阀门: MemFree=%ldkB(<4MB) → 停门禁会话保命"
                       "(先把解码器/DMA 缓冲还回去,比被内核 OOM 杀掉好)\n", free_kb);
                ic_sdp_client_stop();
                /* ★1.0.96:内存阀停会话时把解码器一起真关 —— 否则上面那个"停会话回收
                 * DMA/ION"的前提不成立,MemFree 不会回升,阀就再也恢复不了(实测停会话
                 * 后 vdec open=1 照旧)。trylock 拿不到锁(解码线程卡着)就不动,保持非阻塞。 */
                ic_vdec_trylock_reopen();
                s_req_restart = 1;
            } else if (s_valve_off && free_kb > 8192) {
                s_valve_off = 0;
                printf("[monitor] 内存阀门: MemFree=%ldkB 已恢复 → 自动重新拉起门禁会话\n", free_kb);
                mon_session_restart_worker();
                s_req_restart = 1;
            }
        }
        sleep(2);
    }
}

static void mon_mem_valve_start(void)
{
    static int started = 0;
    if (started) return;
    started = 1;
    pthread_t t;
    if (pthread_create(&t, NULL, mon_mem_valve, NULL) == 0) pthread_detach(t);
    else started = 0;
}

static void mon_stall_watchdog_start(void)
{
    static int started = 0;
    if (started) return;
    started = 1;
    pthread_t t;
    if (pthread_create(&t, NULL, mon_stall_watchdog, NULL) == 0) pthread_detach(t);
    else started = 0;
}

static void mon_free_soft_bufs(void)
{
    if (s_jbuf && g_dsc.data != s_jbuf) { free(s_jbuf); s_jbuf = NULL; printf("[monitor] 释放软解显示缓冲 1.1MB\n"); }
    if (s_scratch) { free(s_scratch); s_scratch = NULL; }
}

static long long mon_ms(void)
{
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (long long)tv.tv_sec * 1000 + tv.tv_usec / 1000;
}

/* 每秒算一次 fps / pkt/s / KB/s(在 UI 线程调用) */
static void mon_fps_tick(void)
{
    long long now = mon_ms();
    if (s_fps_mark_ms == 0) {
        s_fps_mark_ms = now;
        s_fps_mark_frames = s_disp_frames;
        s_pkts_mark = ic_sdp_client_pkts();
        s_bytes_mark = ic_sdp_client_bytes();
        return;
    }
    long long dt = now - s_fps_mark_ms;
    if (dt < 1000) return;
    unsigned long df = s_disp_frames - s_fps_mark_frames;
    s_fps_x10 = (int)((df * 10000ull) / (unsigned long long)dt);
    if (s_fps_x10 > 999) s_fps_x10 = 999;
    /* 收包速率:同一窗口做差。计数是会话内累加、会话重启清零 ⇒
     * 增量为负按"从 0 起步"重定基线(当窗口内重新起流)。 */
    {
        long pk = ic_sdp_client_pkts();
        long by = ic_sdp_client_bytes();
        long dp = pk - s_pkts_mark;
        long db = by - s_bytes_mark;
        if (dp < 0) dp = pk;
        if (db < 0) db = by;
        s_pkts_ps = (int)((dp * 1000ll) / dt);
        s_kbps    = (int)((db / 1024ll * 1000ll) / dt);
        if (s_pkts_ps > 99999) s_pkts_ps = 99999;
        if (s_kbps > 99999) s_kbps = 99999;
        s_pkts_mark = pk;
        s_bytes_mark = by;
    }
    s_fps_mark_frames = s_disp_frames;
    s_fps_mark_ms = now;
}

/* ★硬件上屏通路开关(vo_gui):1 = 解码帧交给 VO 做 YUV→RGB888+缩放直接写进 GUI 层
 * (省掉我们软转+软缩放那 300-800ms/帧),0 = 老路径(软转 ARGB 再塞 LVGL 画布)。
 * 默认开(IC_VO_GUI=0 关),运行期可 POST /api/monitor {"vogui":0|1} 切。
 * 2026-09-25 真机验收:门禁实时画面正确落进视频窗(196,90 640x440)、CPU 100%→5%、
 * 4 分钟长测稳定、UI 无损(/api/snap 直接能看到画面,因为写的就是 LVGL 那块图层缓冲)。 */
static int s_vo_gui = -1;
static int vo_gui_enabled(void)
{
    if (s_vo_gui < 0) {
        const char * e = getenv("IC_VO_GUI");
        s_vo_gui = !(e && e[0] == '0');        /* 默认开;IC_VO_GUI=0 关 */
        printf("[monitor] VO 硬转上屏:%s(IC_VO_GUI=0 可关)\n",
               s_vo_gui ? "开(默认)" : "关(软转)");
    }
    return s_vo_gui;
}
void ic_monitor_set_vogui(int on)
{
    if (on) { s_vo_gui = 1; printf("[monitor] VO 硬转上屏 -> 开\n"); }
    else    { s_vo_gui = 0; printf("[monitor] VO 硬转上屏 -> 关(软转)\n"); }
}

/* SDP 门禁 JPEG 帧是否走硬件 MJPEG 解码。
 * ★默认**开**(用户明确要求:硬解是想要的默认路线)—— CPU 只留给 UI/web,画面也顺
 *   (软解实测 640x480 每帧 814ms ≈1.2fps,单核还会把 web 挤到超时)。
 * 代价:真机实测硬解路线会慢慢吃内存(IO N/DMA),开着跑 3~4 分钟 MemFree 会从 13.6MB
 *   掉到 0 → 内核 OOM 杀光用户态(整机失联)。**这个代价由内存阀门兜**(见 mon_mem_valve:
 *   内存见底前主动停会话、回收后再自动拉起),不再靠关硬解来回避。
 * IC_MJ_HW=0 可临时关成软解(排查用)。 */
static int mj_hw_enabled(void)
{
    if (s_mj_hw < 0) {
        const char * e = getenv("IC_MJ_HW");
        s_mj_hw = (e && e[0] == '0') ? 0 : 1;  /* 默认开硬解;IC_MJ_HW=0 退软解 */
        printf("[mon] SDP MJPEG 硬解:%s(IC_MJ_HW=0 可退软解)\n", s_mj_hw ? "开(默认)" : "关(纯软解)");
    }
    return s_mj_hw;
}

static void sync_vdec_gui_target(void)
{
    /* 目标跟着"监控屏可见"走(mon_blit_on 注释):屏不在监控上时**必须**撤目标,
     * 否则 feed_get 每帧都会把画面硬写到 GUI 层 —— 即便 LVGL 已切到别的屏。 */
    if (mon_blit_on() && mj_hw_enabled() && vo_gui_enabled())
        ic_vdec_set_gui_target(1, MON_X, MON_Y, MON_W, MON_H);
    else
        ic_vdec_set_gui_target(0, 0, 0, 0, 0);
}

/* 运行期切换 SDP 的 MJPEG 硬解(实验用:POST /api/monitor {"mjhw":0|1})。
 * 切换时必须把已开的解码器关掉,否则下次判断 ic_vdec_is_open() 为真会继续走老路径。 */
void ic_monitor_set_mjhw(int on)
{
    s_mj_hw = on ? 1 : 0;
    if (!on) ic_vdec_close();
    printf("[mon] MJPEG 硬解运行期切换 -> %s\n", on ? "开" : "关");
}

/* 外部(如 ic_sdp_client 现场网监控)喂一帧 JPEG,软解到显示缓冲并请求刷新。
 * 只走软解(MJPEG 硬解在部分 BSP 有风险;ic_jpeg_decode 纯 CPU 已够 640x480@~25fps)。
 * 全程只置显示请求,不碰 LVGL —— 与 mon_jpeg_cb 同线程约束,由 UI 定时器消费。 */
/* ============================================================================
 * ★收流 → 解码 解耦(2026-09-26 根治"监控跑一会儿就不走")
 *
 * 原设计把 JPEG 解码**内联在收流线程**里做(ic_monitor_feed_jpeg → ic_vdec_feed_get,
 * 单次最长 500ms,厂商库还可能久等)。真机证据:SDP 循环里每 5 秒的心跳日志
 * "[sdp] Ns: video ..." 会**停住**,且 re-arm 计数恒为 0 —— 说明循环卡在
 * handle_video→解码里出不来 ⇒ 收帧/RTCP/re-arm 全停 ⇒ 会话静默死亡(表象:"跑一会儿画面
 * 就不走"),只能靠看门狗重启会话救回来(而那次重启又曾在 UI 线程里做,顺带把触摸搞顿)。
 *
 * 现在:收流线程只把 JPEG **拷进 1 槽邮箱**(满了丢旧帧 —— 实时流的正确策略)就返回,
 * 专职解码线程取走做真正的解码。收流线程从此**永不阻塞** ⇒ 门禁停流 3s 后 re-arm 照常
 * 触发 ⇒ 会话自己续上,不需要频繁自愈。
 * ========================================================================== */
static pthread_mutex_t s_mbx_mx = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t  s_mbx_cv = PTHREAD_COND_INITIALIZER;
static unsigned char * s_mbx_buf = NULL;      /* 单槽(覆盖式,天然丢旧帧) */
static int s_mbx_cap = 0, s_mbx_len = 0, s_mbx_go = 0;
static volatile unsigned long s_mbx_drop = 0;
static volatile int s_dec_thread_on = 0;

/* 真正干活的解码(硬解优先/软解兜底)——由解码线程调用,与收流线程无关 */
static void mon_decode_jpeg(const unsigned char * jpg, int len)
{
    static int s_ent = 0;
    int dbg = ((s_ent % 20) == 0);
    s_ent++;

    /* 没屏在显示就别喂解码器(mon_show_video);丢帧照 tick,防看门狗把在跑的会话
     * 当"显示停滞"自愈重启。媒体判别/强关那套等有屏要看了再做(下一帧就有)。 */
    if (!mon_show_video()) { disp_frame_tick(); return; }

    /* ★媒体从 H.264 变回 JPEG 时,必须**强制关掉重开**(2026-09-27 用户实测:画面白屏):
     * 解码器还挂在 H.264 上,而 JPEG 的码流 H.264 解码器解不了 ⇒ 一帧不出、屏是空的。
     * 原来只判 `g_vdec_codec != IC_VDEC_MJPEG` 就去 open,但 ic_vdec 内部还开着旧句柄,
     * 重开未必生效(真机实测就卡住了)。这里显式 close + 复位状态,再走下面的正常打开。
     * ★强关的前提=**这真是 JPEG**(FF D8 FF 头,2026-09-28):被误路由进来的杂块
     * (如 H.264 攒块的 IDR 后半截)绝不允许借这条路关掉在跑的 H.264 解码器。 */
    if (len >= 3 && jpg[0] == 0xFF && jpg[1] == 0xD8 && jpg[2] == 0xFF &&
        mj_hw_enabled() && ic_vdec_is_open() && g_vdec_codec != IC_VDEC_MJPEG) {
        printf("[monitor] 解码器残留 codec=%d → 强制关闭重开(媒体已变 JPEG)\n", g_vdec_codec);
        ic_vdec_close();
        g_vdec_codec = -1;
        s_dsc_dirty = 0;
        s_disp_req = -1;
    }

    /* MJPEG 硬解(官方"单张模式" send+end_stream+get) */
    if (mj_hw_enabled() && (!ic_vdec_is_open() || g_vdec_codec != IC_VDEC_MJPEG)) {
        int jw = 0, jh = 0;
        ic_jpeg_size(jpg, len, &jw, &jh);
        if (jw > 0 && jh > 0) {
            ic_vdec_set_out(MON_W, MON_H);
            if (ic_vdec_open(jw, jh, IC_VDEC_MJPEG) == 0) {
                g_vdec_codec = IC_VDEC_MJPEG;
                printf("[mon] SDP MJPEG 硬解打开 %dx%d (单张模式)\n", jw, jh);
                s_dsc_dirty = 1;
                s_disp_req = DISP_VDEC;
            }
        }
    }
    if (mj_hw_enabled() && ic_vdec_is_open() && g_vdec_codec == IC_VDEC_MJPEG) {
        mon_free_soft_bufs();                /* 硬解路线:把软解那 2.2MB 还回去 */
        sync_vdec_gui_target();
        if (ic_vdec_feed_get(jpg, len) == 1) disp_frame_tick();
        return;
    }

    /* 软解兜底(硬解打开失败/未就绪) */
    if (!s_jbuf) s_jbuf = (unsigned char *)malloc((size_t)MON_W * MON_H * 4);
    if (!s_jbuf) return;
    if (!s_scratch) s_scratch = (unsigned char *)malloc((size_t)MON_W * MON_H * 4);
    if (!s_scratch) { if (dbg) printf("[mon] scratch malloc fail\n"); return; }

    int rc = ic_jpeg_decode_min_scale(jpg, len, s_scratch, MON_W, MON_H, 1);
    if (rc == 0) {
        memcpy(s_jbuf, s_scratch, (size_t)MON_W * MON_H * 4);
        disp_frame_tick();
        s_jdec_ms = ic_jpeg_last_ms();
        ic_jpeg_last_size(&s_jdec_w, &s_jdec_h);
        s_disp_req = DISP_JPEG;
    }
    if (dbg) printf("[mon] feed len=%d rc=%d\n", len, rc);
}

/* 解码线程私有缓冲:取帧时在**锁内**拷一份再解码 —— 否则生产者遇到更大帧时
 * realloc(s_mbx_buf) 会让这里读悬垂指针(use-after-free,实测把 app 弄死过)。 */
static unsigned char * s_dec_buf = NULL;
static int s_dec_cap = 0;

/* 邮箱里这帧是 H.264 还是 JPEG:1=H.264(交给 mon_decode_h264),0=JPEG */
static volatile int s_mbx_h264 = 0;

/* 返回 1=解码器已就绪、调用方接着 ic_vdec_push 这块;0=这块已被处理/丢弃,**不要 push**
 * (误判成 JPEG 的块、开解码器失败的块都归 0 —— 旧版调用方无条件 push,会把 H.264 字节
 * 喂进刚被强关重开的 MJPEG 解码器,或往没开的解码器里喂)。 */
static int mon_decode_h264(const unsigned char * au, int len, int own_get);   /* 前向:定义在 feed 段 */

static void * mon_decode_thread(void * arg)
{
    (void)arg;
    for (;;) {
        pthread_mutex_lock(&s_mbx_mx);
        while (!s_mbx_go && s_dec_thread_on) pthread_cond_wait(&s_mbx_cv, &s_mbx_mx);
        if (!s_dec_thread_on) { pthread_mutex_unlock(&s_mbx_mx); break; }
        int len = s_mbx_len;
        if (len > s_dec_cap) {               /* 私有缓冲只增不减(锁内 realloc 自己的) */
            unsigned char * nb = (unsigned char *)realloc(s_dec_buf, (size_t)len);
            if (nb) { s_dec_buf = nb; s_dec_cap = len; }
        }
        if (s_dec_buf && len <= s_dec_cap && s_mbx_buf && len <= s_mbx_cap)
            memcpy(s_dec_buf, s_mbx_buf, (size_t)len);   /* ★锁内拷贝 */
        else
            len = 0;
        int h264 = s_mbx_h264;
        s_mbx_go = 0;                        /* 取出即清:期间新帧会覆盖 */
        pthread_mutex_unlock(&s_mbx_mx);
        /* ★H.264 也走这条解耦路(2026-09-26):以前 H.264 是**收流线程里同步喂解码器**
         * (ic_vdec_push → 厂商库),一旦厂商调用卡住,整个会话线程停摆 —— 真机现象就是
         * "只出 1 帧,之后包数冻住、连 re-arm 日志都没有"(线程死了自然没人重发)。
         * 现在和 JPEG 一样:收流线程只投邮箱,H.264 的解码/开解码器都在本线程做。 */
        if (len > 0) {
            if (h264) { if (mon_decode_h264(s_dec_buf, len, 0) == 1) ic_vdec_push(s_dec_buf, len); }
            else      mon_decode_jpeg(s_dec_buf, len);
        }
    }
    return NULL;
}

static void mon_decode_thread_start(void)
{
    if (s_dec_thread_on) return;
    s_dec_thread_on = 1;
    pthread_t t;
    if (pthread_create(&t, NULL, mon_decode_thread, NULL) != 0) { s_dec_thread_on = 0; return; }
    pthread_detach(t);
    printf("[monitor] 解码线程已启动(收流/解码解耦)\n");
}

/* 缓存最近一帧"门口机画面"JPEG(供 Web 预览/抓拍/投屏复用)。
 * 两个生产者:① ic_monitor_feed_jpeg(收流线程,门口机原始 JPEG 帧,**零编码**);
 * ② ic_monitor_preview_capture(H.264 会话按需 VENC 抓视频窗补帧)。
 * 必须更新 seq/ms:MJPEG 流据此只发新帧、video_rect 据 ms 判"画面是否在流"。 */
static void mon_lastjpg_store(const unsigned char * jpg, int len)
{
    if (!jpg || len <= 0) return;
    pthread_mutex_lock(&s_jpg_mx);
    if (len > s_lastjpg_cap) {
        unsigned char * np = (unsigned char *)realloc(s_lastjpg, (size_t)len + 16);
        if (np) { s_lastjpg = np; s_lastjpg_cap = len + 16; }
    }
    if (s_lastjpg && len <= s_lastjpg_cap) {
        memcpy(s_lastjpg, jpg, (size_t)len);
        s_lastjpg_len = len;
        s_lastjpg_seq++;
        s_lastjpg_ms = mon_ms();
    }
    pthread_mutex_unlock(&s_jpg_mx);
}

void ic_monitor_feed_jpeg(const unsigned char * jpg, int len)
{
    static int s_ent = 0;
    int dbg = ((s_ent % 20) == 0);
    s_ent++;
    if (!jpg || len < 4) return;

    /* 缓存最近一帧原始 JPEG(见 mon_lastjpg_store;这里的帧是门口机直推的原始压缩帧,
     * 复用=零编码,不必再跑 VENC) */
    mon_lastjpg_store(jpg, len);

    /* ★投递到 1 槽邮箱(不在这里解码:见文件上方"收流→解码解耦"注释)。
     * 本函数在收流线程里跑,必须尽快返回,否则会把收帧/RTCP/re-arm 一起堵死。 */
    (void)dbg;
    mon_decode_thread_start();
    pthread_mutex_lock(&s_mbx_mx);
    if (len > s_mbx_cap) {
        unsigned char * nb = (unsigned char *)realloc(s_mbx_buf, (size_t)len);
        if (nb) { s_mbx_buf = nb; s_mbx_cap = len; }
    }
    if (s_mbx_buf && len <= s_mbx_cap) {
        if (s_mbx_go) s_mbx_drop++;          /* 上一帧还没解完 → 丢它(实时流优先最新) */
        memcpy(s_mbx_buf, jpg, (size_t)len);
        s_mbx_len = len;
        s_mbx_h264 = 0;              /* 这是 JPEG:别让解码线程按 H.264 解 */
        s_mbx_go = 1;
        pthread_cond_signal(&s_mbx_cv);
    }
    pthread_mutex_unlock(&s_mbx_mx);
}

/* SDP 现场网 H.264 帧(完整 AU,Annex-B)喂入:**硬解上屏**。
 * 喂送与取帧分线程(官方样例流式解码结构):喂流侧只 ic_vdec_push,取帧在
 * h264_get_thread(持续 ak_vdec_get_frame);UI 线程不参与取帧,只刷状态。
 * 源分辨率从 AU 里的 SPS 解出(官方样例要求 sc=源尺寸),解不出回落 1280x720。 */
/* own_get=1:调用方**自己**用 ic_vdec_push 喂(队列消费者那条路);=0:本函数只开解码器。
 * 两种情况取帧都归**专属取帧线程**(h264_get_thread,样例 vdec_get_frame_th 同款)——
 * 流式 H.264 必须"喂线程只喂、取帧线程持续取"并发跑:输出帧池没人抽干,send_stream
 * 就会堵死(真机 2026-09-27:同线程 feed_get 每 100KB 只取 1 帧,720p25 一块解出十几帧,
 * 池满后第二块直接卡死在 ak_vdec_send_stream,fed=1 后计数冻结、wchan=futex)。
 * ("喂+取必须同线程"是 **MJPEG 单张模式**(feed_get)的规矩,只适用 JPEG;
 *   连续 H.264 流还套它会触发 end_stream-per-chunk 的致命路径,见 h264_q_thread。) */
static int mon_decode_h264(const unsigned char * au, int len, int own_get)
{
    (void)own_get;                 /* 喂送方式已统一(调用方 push;见上方注释),形参保留兼容 */
    if (!au || len < 4) return 0;
    /* ★放行条件补上"会话在跑"(2026-09-26 真机定位):原来只认 s_sdp_on —— 那是被叫/
     * ic_monitor_sdp_start 那条路置的,而**监控页那条路(/api/monitor → refresh_source)
     * 不置它** ⇒ H.264 的 AU 全被这里丢掉(真机表现:frames=0 noframe=0,压根没喂进去),
     * JPEG 没这道门所以一直正常。判据改成"任一视频源在跑"即可。 */
    if (!s_sdp_on && !g_remote && !g_filemode && !ic_sdp_client_running()) return 0;

    /* 同 mon_decode_jpeg:没屏显示就不喂(喂了就得有人取+转,纯浪费;实时流丢帧正好)。
     * tick 一下让看门狗知道会话活着 —— 在跑的对讲会话不能被当停滞重启掉。 */
    if (!mon_show_video()) { disp_frame_tick(); return 0; }

    /* ★护栏:媒体实际不是 H.264 时,**绝不去开/喂 H.264 解码器**(2026-09-27 真机定因)。
     * 真机事实:门禁**对 H.264 请求也回 JPEG** —— `/api/door/stream` 取到的就是 640x480
     * 的明亮白天画面(MJPEG,~1200 包/s),`vdec: au=271 bytes=10.9MB frames=270` 也证明
     * 它一路是 MJPEG 在解。可我们按**协商结果**(codec=H264)去开 H.264 硬解:那台解码器随后
     * 会卡在闭源 `ak_vdec_send_stream` 里(厂商头文件自己写着 "only support block(0) mode"),
     * 而它持着全局 VDEC_LOCK ⇒ **MJPEG 硬解一起被连坐**,屏上只剩 "No data / 0.0fps"
     * (用户反馈的"打开监控就卡死/白屏/帧数不动"就是这个),直到重启进程。
     * 判据只看数据本身:JPEG(FF D8 FF)→ 交给 JPEG 解码路。
     * ★"整段无起始码"**不再**一律判 JPEG(2026-09-28 真机定因):H.264 按 100KB 攒块喂
     * (见 h264_q_thread),而门口机 IDR ~117KB —— 块边界会切在 IDR **中间**,后半块整块
     * 没有起始码。旧判据把它当 JPEG → mon_decode_jpeg 强关正跑着的 H.264 解码器(真机日志
     * 两次"解码器残留 codec=0 → 强制关闭重开(媒体已变 JPEG)"),帧数随即冻在 ~98。
     * 现在:H.264 解码器开着就当**续块**直接 push(字节流解码器不在乎块边界);只有解码器
     * 没开时才回落 JPEG 判定 —— 那种情况(handle_video 的 IDR/SPS 卫生闸保证)只可能是
     * 会话开头媒体真是 JPEG。 */
    if (len >= 3 && au[0] == 0xFF && au[1] == 0xD8 && au[2] == 0xFF) { mon_decode_jpeg(au, len); return 0; }
    {
        int k = 0, has_sc = 0;
        while (k + 3 < len) {
            if (au[k] == 0 && au[k+1] == 0 && au[k+2] == 1) { has_sc = 1; break; }
            k++;
        }
        if (!has_sc && !(ic_vdec_is_open() && g_vdec_codec == IC_VDEC_H264)) {
            mon_decode_jpeg(au, len);
            return 0;
        }
    }

    if (!ic_vdec_is_open() || g_vdec_codec != IC_VDEC_H264) {
        int sw = 1280, sh = 720, w = 0, h = 0;
        if (ic_sps_h264_scan(au, len, &w, &h) == 0 && w > 0 && h > 0) { sw = w; sh = h; }
        ic_vdec_set_out(MON_W, MON_H);
        if (ic_vdec_open(sw, sh, IC_VDEC_H264) == 0) {
            g_vdec_codec = IC_VDEC_H264;
            printf("[monitor] SDP H264 硬解打开 源=%dx%d\n", sw, sh);
            s_dsc_dirty = 1;
            s_disp_req = DISP_VDEC;
            h264_get_start();   /* 专属取帧线程 = 取帧唯一入口(见 own_get 说明) */
        } else {
            static int s_warned = 0;
            if (s_warned++ == 0)
                printf("[monitor] SDP H264 硬解打开失败(可切 JPEG codec 回落)\n");
            return 0;
        }
    }
    /* push 由调用方做(ic_vdec_push);取帧**只**在专属取帧线程 —— 见 h264_q_thread 注释 */
    return 1;
}

/* ---- H.264 专用多槽队列(见 ic_monitor_feed_h264 注释) ---- */
#define IC_H264_QN 512   /* ★512 槽:门禁一段突发可达 2600+ 包(≈3.4MB),64 槽塞不下会丢包把码流打洞 */
static struct { unsigned char * p; int len; } s_h264_q[IC_H264_QN];
static int s_h264_qh = 0;        /* 消费者取数位置 */
static int s_h264_qh2 = 0;       /* 生产者入队位置(注意:与 qh 分开,读起来清楚) */
static int s_h264_qn = 0, s_h264_qdrop = 0, s_h264_run = 1;
/* 诊断计数(见 ic_monitor_h264_stat):喂了几块/几字节、空闲了多久、调了几次 end_stream。
 * 这几个数字是"包在收但屏不动"这类问题的唯一线索 —— 真机上只能通过 /api/monitor 看到，
 * 而 telnet 通道时好时坏,靠日志排查不可靠。 */
static long s_q_fed = 0, s_q_fed_bytes = 0;
static int  s_q_idle_ms = 0, s_q_ends = 0, s_q_ended = 0;
/* ★消费者"现在在哪一步" + 心跳(2026-09-27 定位"喂了 1 块就再也不动"):
 * 真机上只能通过 /api/monitor 观察,而"卡在队列锁 / 卡在 VDEC_LOCK / 卡在厂商调用"这三种
 * 情况的修法完全不同 —— 用一个阶段号把它们区分开,比靠猜快得多。
 *   stage: 1=等队列(cond)  2=取包  3=攒缓冲  4=mon_decode_h264(开解码器)  5=ic_vdec_push(喂)
 *          7=空闲冲余量  8=锁队列  (取帧在 h264_get_thread,不占本表)
 * 心跳推进 = 线程活着;心跳停住 + stage 固定 = 卡在该阶段。 */
static volatile int s_q_stage = 0;
static volatile long long s_q_hb = 0;
#define IC_H264_END_IDLE_MS 2000      /* (已不用:end_stream 对直播流全程不调,见 h264_q_thread) */
static pthread_mutex_t s_h264_mx = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t  s_h264_cv = PTHREAD_COND_INITIALIZER;

static void * h264_q_thread(void * a)
{
    (void)a;
    /* ★按**官方 sample 的节奏**喂厂商解码器(2026-09-27 白屏根因):
     * ak_vdec_sample.c 是 `RECORD_READ_LEN = 100KB` 分块 + 每块 10ms 间隔送流;
     * 我们原来**逐包(1.2KB)**调 send_stream,真机实测厂商库会**阻塞**
     * (日志:"解码器复位失败(线程卡着)"、视频区 mean=0 全黑),而同一个解码器用文件
     * (100KB 块)回放能出 52 帧 —— 差别就在喂法。这里凑够 ~100KB 才送一次,
     * 队列空超过 20ms 就把余量送出去(不攒着不发)。 */
    unsigned char * acc = NULL;
    int acclen = 0, acccap = 0;
    for (;;) {
        s_q_stage = 8; s_q_hb++;
        pthread_mutex_lock(&s_h264_mx);
        s_q_stage = 1; s_q_hb++;
        struct timespec dl; clock_gettime(CLOCK_REALTIME, &dl);
        dl.tv_nsec += 20 * 1000 * 1000;
        if (dl.tv_nsec >= 1000000000) { dl.tv_sec++; dl.tv_nsec -= 1000000000; }
        while (s_h264_qn == 0 && s_h264_run) {
            if (pthread_cond_timedwait(&s_h264_cv, &s_h264_mx, &dl) != 0) break;   /* 超时:可能要冲余量 */
        }
        if (!s_h264_run) { pthread_mutex_unlock(&s_h264_mx); break; }
        if (s_h264_qn == 0) {                    /* 队列空:把攒下的余量送出去 */
            pthread_mutex_unlock(&s_h264_mx);
            s_q_stage = 7; s_q_hb++;
            if (acclen > 0) {
                s_q_stage = 4; s_q_hb++;
                /* 与下面 100KB 分支同款:只在返回 1(解码器就绪)时才 push —— 旧版这里
                 * 无视返回值无条件 push,把"误判 JPEG 的块/开解码器失败的块/没屏显示
                 * 不喂的块"也喂了进去(见 mon_decode_h264 返回值契约)。 */
                if (mon_decode_h264(acc, acclen, 1) == 1) {
                    s_q_stage = 5; s_q_hb++;
                    ic_vdec_push(acc, acclen);     /* 只喂;取帧在专属线程(样例结构) */
                    s_q_fed++; s_q_fed_bytes += acclen;
                }
                acclen = 0;
                s_q_idle_ms = 0;
                s_q_ended = 0;                   /* 有新数据进来:输入段重新开始 */
            } else {
                /* ★连续 H.264 流**全程不调 end_stream**(2026-09-27 真机致命 bug):
                 * end_stream 是"输入到此为止"的语义 —— MJPEG 单张模式每图都要调,
                 * 流式样例只在**文件末尾**调一次。此前 feed_get 每块内部都调它、这里
                 * 空闲也调,门禁一有停顿就跟解码器说"输入结束"⇒ 后续块被忽略或
                 * send_stream 直接堵死(实测 au=2/fed=1/frames=1 后计数永久冻结)。
                 * 直播流没有"段末":停 3s 由 re-arm 续上,码流自带 SPS/PPS/IDR;
                 * 会话结束时 ic_vdec_close 整体回收,不需要 end_stream。 */
                if (s_q_idle_ms < 0x7fffffff) s_q_idle_ms += 10;
                s_q_ended = 1;
            }
            usleep(10 * 1000);
            continue;
        }
        s_q_stage = 2; s_q_hb++;
        unsigned char * p = s_h264_q[s_h264_qh].p;
        int len = s_h264_q[s_h264_qh].len;
        s_h264_q[s_h264_qh].p = NULL;
        s_h264_qh = (s_h264_qh + 1) % IC_H264_QN;
        s_h264_qn--;
        pthread_cond_signal(&s_h264_cv);
        pthread_mutex_unlock(&s_h264_mx);
        if (!p) continue;
        if (acclen + len > acccap) {
            int nc = acclen + len + 65536;
            unsigned char * nb = (unsigned char *)realloc(acc, (size_t)nc);
            if (nb) { acc = nb; acccap = nc; }
        }
        s_q_stage = 3; s_q_hb++;
        if (acc && acclen + len <= acccap) { memcpy(acc + acclen, p, (size_t)len); acclen += len; }
        s_q_idle_ms = 0; s_q_ended = 0;       /* 有新数据:空闲计时与"段结束"标志一起清 */
        free(p);
        if (acclen >= 100 * 1024) {              /* 一块 ~100KB(官方 sample 同款) */
            /* ★喂和取**分线程**(2026-09-27 真机定位):官方样例流式解码就是
             * "喂流线程 decode_stream(只 send)+ 取帧线程 vdec_get_frame_th(持续 get)"
             * 并发跑;我们曾用 ic_vdec_feed_get 同线程"喂一块取一帧"—— 720p25 一块
             * 100KB 解出十几帧,输出帧池抽不干,第二块直接堵死在 ak_vdec_send_stream
             * (实测 fed=1 后计数冻结、wchan=futex)。现在本线程**只 push**,
             * 取帧全交 h264_get_thread;也不 end_stream(见空闲分支注释)。 */
            s_q_stage = 4; s_q_hb++;
            if (mon_decode_h264(acc, acclen, 1) == 1) {   /* 1=解码器就绪,这块该 push */
                s_q_stage = 5; s_q_hb++;
                ic_vdec_push(acc, acclen);
                s_q_fed++; s_q_fed_bytes += acclen;
            }
            acclen = 0;
            s_q_idle_ms = 0; s_q_ended = 0;
            usleep(10 * 1000);
        }
    }
    free(acc);
    return NULL;
}
/* H.264 队列/喂送诊断(给 /api/monitor 用)。
 * 为什么必须可观测:真机只能靠 HTTP 看状态(telnet 时好时坏),而"包在收、屏不动"这类
 * 故障的全部区别都在这一行里 —— 队列积压 vs 压根没入队 vs 喂了但解码器不吐帧。 */
int ic_monitor_h264_stat(char * out, int cap)
{
    if (!out || cap <= 0) return 0;
    return snprintf(out, (size_t)cap,
                    "queued=%d drop=%ld fed=%ld fedKB=%ld idle=%dms ends=%d ended=%d "
                    "stage=%d hb=%lld",
                    s_h264_qn, s_h264_qdrop, s_q_fed,
                    s_q_fed_bytes / 1024, s_q_idle_ms, s_q_ends, s_q_ended,
                    s_q_stage, s_q_hb);
}

static void h264_q_start(void)
{
    static int started = 0;
    if (started) return;
    started = 1;
    pthread_t t;
    if (pthread_create(&t, NULL, h264_q_thread, NULL) != 0) {
        started = 0;
        printf("[monitor] H.264 队列线程创建失败,回退同步喂\n");
    } else pthread_detach(t);
}

/* SDP 现场网 H.264 帧入口(**收流线程调**):只投 1 槽邮箱就返回,绝不在收流线程里
 * 碰厂商解码器(见 mon_decode_thread 里的说明)。 */
void ic_monitor_feed_h264(const unsigned char * au, int len)
{
    if (!au || len < 4) return;
    if (!s_sdp_on && !g_remote && !g_filemode && !ic_sdp_client_running()) return;  /* 同 mon_decode_h264 的说明 */
    h264_q_start();
    /* ★H.264 专用**多槽队列**(2026-09-27):两侧需求互斥,只能这样做 ——
     *   ① 过 JPEG 那条 1 槽邮箱:逐包送达时丢包,丢一个 IDR 就永远出不了帧(实测白屏);
     *   ② 同步直喂:厂商 send_stream 会阻塞,收流线程一堵,RTCP/秒级重发/计数全停
     *      (实测 re-arm=0、包数冻住)。
     * 队列:收流线程只入队就返回(不阻塞、不丢帧),解码线程按序取出喂厂商解码器。 */
    pthread_mutex_lock(&s_h264_mx);
    if (s_h264_qn >= IC_H264_QN) {
        /* ★满了**先等**再丢(2026-09-27 白屏根因):H.264 丢一个包就把码流打洞,解码器
         * 拼不出帧(实测 2646 包只喂进 108 个 → frames 恒为 3、白屏)。阻塞上限 300ms ——
         * 收流线程被短暂拖住(<0.3s)不影响 RTCP/重发,但足以让解码线程把队列吃下去;
         * 真等不到才丢(只丢当前这包,不动已排队的),并计数便于诊断。 */
        struct timespec dl; clock_gettime(CLOCK_REALTIME, &dl);
        dl.tv_nsec += 300 * 1000 * 1000;
        if (dl.tv_nsec >= 1000000000) { dl.tv_sec++; dl.tv_nsec -= 1000000000; }
        while (s_h264_qn >= IC_H264_QN && s_h264_run) {
            if (pthread_cond_timedwait(&s_h264_cv, &s_h264_mx, &dl) != 0) break;
        }
    }
    if (s_h264_qn >= IC_H264_QN) {
        s_h264_qdrop++;                       /* 等了 300ms 仍满:丢当前包并计数 */
    } else {
        unsigned char * cp = (unsigned char *)malloc((size_t)len);
        if (cp) {
            memcpy(cp, au, (size_t)len);
            s_h264_q[s_h264_qh2].p = cp; s_h264_q[s_h264_qh2].len = len;
            s_h264_qh2 = (s_h264_qh2 + 1) % IC_H264_QN; s_h264_qn++;
            pthread_cond_signal(&s_h264_cv);
        }
    }
    pthread_mutex_unlock(&s_h264_mx);
}

/* Web /api/door/stream 用:最近一帧原始 JPEG 缓冲。返回指针;len 经 len_out 带出。
 * ⚠️仅用于"同一把锁内立刻用完"的场合已不再存在 —— Web 侧请改用下面的 copy 版:
 * 生产者 realloc 换缓冲时本指针随时变野(use-after-free)。保留它只为兼容旧调用。 */
const unsigned char * ic_monitor_last_jpeg(int * len_out)
{
    if (len_out) *len_out = s_lastjpg_len;
    return s_lastjpg;
}

/* Web 侧安全取帧:锁内 malloc+拷贝一份出来(调用方 free)。返回 0 成功,-1 无帧/内存不足。
 * 门禁预览流、/api/snap、投屏的"复用原始帧"三条路都走这里。 */
/* 丢掉缓存的原始帧(切门禁/停会话时):否则 Web 预览/投屏还会拿上一台门禁的画面 */
void ic_monitor_forget_cached_frame(void)
{
    pthread_mutex_lock(&s_jpg_mx);
    s_lastjpg_len = 0;
    s_lastjpg_ms = 0;
    pthread_mutex_unlock(&s_jpg_mx);
}

int ic_monitor_copy_last_jpeg(unsigned char ** out, int * len_out)
{
    if (out) *out = NULL;
    if (len_out) *len_out = 0;
    unsigned char * buf = NULL;
    int n = 0;
    pthread_mutex_lock(&s_jpg_mx);
    n = s_lastjpg_len;
    if (n > 0 && s_lastjpg) {
        buf = (unsigned char *)malloc((size_t)n);
        if (buf) memcpy(buf, s_lastjpg, (size_t)n);
        else n = 0;
    } else n = 0;
    pthread_mutex_unlock(&s_jpg_mx);
    if (n <= 0) { free(buf); return -1; }
    if (out) *out = buf; else free(buf);
    if (len_out) *len_out = n;
    return 0;
}

/* Web MJPEG 多帧流用:最近一帧的单调序号(帧到就 +1,流据此只发新帧)。 */
long ic_monitor_last_jpeg_seq(void)
{
    return s_lastjpg_seq;
}

/* 现在是否是"H.264 硬解直显"的活会话(门口机 H.264 → VDEC → VO/GUI)。
 * 用途:Web 预览补帧的开关 —— 只有这条路没有门口机原始 JPEG 可复用。 */
int ic_monitor_hw_preview_active(void)
{
    return (s_sdp_on || g_remote || g_filemode || ic_sdp_client_running())
        && ic_vdec_is_open() && g_vdec_codec == IC_VDEC_H264;
}

/* H.264 会话预览补帧:VENC 抓屏上视频窗区域 → JPEG。
 * 为什么需要:门禁预览(/api/door/stream)复用 s_lastjpg 缓存帧,而它的唯一写入者
 * 是门口机**原始 JPEG** 帧 —— H.264 会话根本没有这种帧,预览就永远 204/空流。
 * 这里按需用硬件 JPEG 编码把"视频窗此刻的屏显"编码成一帧(VO 硬件已把解码结果
 * 写进 GUI 层帧缓冲,抓窗口即可拿到画面;整屏 /api/snap 早就在这么干,安全)。
 * 矩形优先取硬解直写 GUI 的落点(ic_vdec_gui_rect),拿不到用固定视频窗。
 * 帧同时缓存进 s_lastjpg(seq/ms 都更新):MJPEG 流的发新帧判据、video_rect 的
 * "画面在流"判据一起生效。返回 malloc 缓冲(调用方 free),失败 NULL。
 * ★并发:与其它抓屏/VENC 用户共用 s_rgba/VENC 句柄,调用方须持 s_heavy_mx。 */
unsigned char * ic_monitor_preview_capture(int * outlen)
{
    if (outlen) *outlen = 0;
    if (!ic_monitor_hw_preview_active()) return NULL;
    int x = MON_X, y = MON_Y, w = MON_W, h = MON_H;
    (void)ic_vdec_gui_rect(&x, &y, &w, &h);   /* 权威落点;返回 0 时保留固定窗 */
    unsigned char * jp = NULL;
    size_t jl = 0;
    if (ic_capture_jpeg_rect(x, y, w, h, &jp, &jl) != 0 || !jp || jl == 0)
        return NULL;
    mon_lastjpg_store(jp, (int)jl);
    if (outlen) *outlen = (int)jl;
    return jp;
}

/* RTSP / 文件喂流的帧回调(收流或喂流线程里跑)。
 * MJPEG 帧直接交给 mon_jpeg_cb(硬解优先);H264/H265 走硬解(默认禁用:本 BSP 会崩内核)。
 * 官方样例要求:sc_width/height 传**源分辨率**。 */
static int mon_frame_cb(void * ctx, const unsigned char * au, int len,
                        int is_key, int codec, unsigned long long ts_ms)
{
    (void)ctx; (void)ts_ms;
    if (!g_remote && !g_filemode) return 1;        /* 已切走 → 让会话结束 */

    if (codec == IC_VDEC_MJPEG)
        return mon_jpeg_cb(NULL, au, len, ts_ms);

    if (s_hw_h264_disabled) {
        static int warned = 0;
        if (warned++ == 0)
            printf("[monitor] 该源是 %s:本 BSP 的硬件解码器会让内核崩(实测设备重启),已禁用;"
                   "请让摄像头改出 MJPEG(HTTP-MJPEG / JPEG/90000),或在修好 VDEC 驱动后用 "
                   "POST /api/monitor {\"hw\":1} 打开硬解\n",
                   codec == IC_VDEC_H264 ? "H264" : "H265");
        return 1;                                  /* 结束本次会话 */
    }

    if (!ic_vdec_is_open() || g_vdec_codec != codec) {
        int sw = s_src_hint_w, sh = s_src_hint_h;
        if (g_remote) {
            int rw = 0, rh = 0;
            if (ic_rtspc_video_size(&rw, &rh) == 0) { sw = rw; sh = rh; }
        }
        ic_vdec_set_out(MON_W, MON_H);
        if (ic_vdec_open(sw, sh, codec) == 0) {
            g_vdec_codec = codec;
            printf("[monitor] 硬解打开 codec=%d 源提示=%dx%d\n", codec, sw, sh);
            s_dsc_dirty = 1;
            s_disp_req = DISP_VDEC;
            if (codec != IC_VDEC_MJPEG)
                h264_get_start();                  /* H.264/H265:起专属取帧线程(样例同款;VO 关时
                                                    * 线程内自己走软转,消费职责统一在它身上) */
            mon_free_soft_bufs();                  /* 硬解已打开:软解缓冲用不到了 */
        } else if (g_vdec_codec != -2) {
            g_vdec_codec = -2;                     /* 打开失败只报一次 */
            printf("[monitor] 硬解打开失败(codec=%d)\n", codec);
        }
    }
    if (ic_vdec_is_open()) ic_vdec_push(au, len);
    return 0;
}

/* ============================================================================
 * H.264/H265 专属取帧线程 —— 对齐官方样例 vdec_get_frame_th
 *
 * 样例对 h264/h265 用的是**两条线程**:喂流线程(vdec_send_decode_th)+取帧线程
 * (vdec_get_frame_th:每 10ms 轮询 ak_vdec_get_frame,连续 500 次失败才退)。
 * 我们原先靠 UI 定时器取帧(≈30-40ms 且页面忙/空闲时不取) —— 真机实测:
 * H.264 文件回放只出 **1 帧**就不再出,而同一份流官方样例能解完(status[1])。
 * 解码器输出缓冲没人持续消费就会堵住,喂流那侧随之卡死(独立探针的"首次 send 卡住"
 * 就是这个机理:探针压根没有取帧者)。
 *
 * 线程内**只做"取帧 + 上屏"**(监控屏可见且 VO 开:ic_vdec_pull_to_gui 走 vdec 互斥 +
 * VO ioctl;否则 ic_vdec_pull 软转进 s_buf —— 硬写 GUI 层只许发生在监控屏上,
 * 见 mon_blit_on)。不碰 LVGL 状态渲染;帧推进 disp_frame_tick()
 * 供看门狗判活。这是**取帧的唯一入口**(喂流侧只 push,见 h264_q_thread)。
 * 退出:解码器关闭(pull 返回 -1)或连续 500 次(5s)取不到帧。
 * ========================================================================== */
static volatile int s_get_run = 0;      /* 1=请求线程运行 */
static volatile int s_get_live = 0;     /* 1=线程确实在跑(用于 start 前等待旧线程退干净) */
static pthread_t s_get_tid;

static void * h264_get_thread(void * arg)
{
    (void)arg;
    int idle = 0;
    s_get_live = 1;
    while (s_get_run) {
        int r = (mon_blit_on() && vo_gui_enabled()) ? ic_vdec_pull_to_gui(MON_X, MON_Y, MON_W, MON_H)
                                 : ic_vdec_pull();      /* 不在监控屏(或 IC_VO_GUI=0):软转进 s_buf
                                                         * (对讲屏 sdp_poll 读;没屏显示时输入侧
                                                         * 已停喂,这里只是把残留帧排掉) */
        if (r == 1) { idle = 0; disp_frame_tick(); usleep(2 * 1000); continue; }   /* 有帧就紧密取 */
        if (r == -1) break;                                     /* 解码器已关 → 退出 */
        if (r == -2) {                                          /* VO 拒绝该帧 → 永久回落软转 */
            printf("[monitor] 取帧线程:VO 硬转不可用 → 回落软转\n");
            ic_monitor_set_vogui(0);
            continue;
        }
        /* ★直播流下**不放弃**(2026-09-26):官方 sample 的 500×10ms 超时是给"有限文件"
         * 用的(发完 end_stream、超时即收工)。我们这是不断推的直播流,空转 5 秒就退出
         * 会导致"复位→重开→再空转"反复重启解码器,永远等不到首帧吐出来
         * (真机日志:取帧线程空转 5s 退出 / 解码器已复位关闭(等下一帧重开),累计帧=0)。
         * 现在只每 ~5 秒报一次进度,继续等;解码器被关(r==-1)或会话结束才退出。 */
        if (++idle == 500 || (idle % 1000) == 0) {
            printf("[monitor] 取帧空转 %d 次仍在等帧\n", idle);
        }
        /* ★1.0.96 退避:硬解慢泄漏场景下解码器长期开着空转(实机 20 分钟 36 万次
         * 空 get_frame)。前 50 次(≈0.5s)维持 10ms 抢首帧,之后放大到 50ms:
         * 空转从 ~100 次/s 降到 ~20 次/s,有帧回来时最多晚 50ms 取到(25fps 无感)。 */
        usleep((idle < 50) ? (10 * 1000) : (50 * 1000));
    }
    s_get_live = 0;
    return NULL;
}

static void h264_get_stop(void)
{
    s_get_run = 0;
    for (int i = 0; i < 100 && s_get_live; i++) usleep(5 * 1000);   /* 最多等 0.5s */
}

static void h264_get_start(void)
{
    if (s_get_run && s_get_live) return;        /* 已在跑 */
    h264_get_stop();
    s_get_run = 1;
    if (pthread_create(&s_get_tid, NULL, h264_get_thread, NULL) != 0) {
        s_get_run = 0;
        printf("[monitor] 取帧线程创建失败\n");
        return;
    }
    pthread_detach(s_get_tid);
    printf("[monitor] H.264 取帧线程已启动(样例 vdec_get_frame_th 同款)\n");
}

static void remote_start(const char * url)
{
    remote_stop();                                 /* 会清 g_remote/g_filemode */
    g_remote = 1;                                  /* 关键:标记"正在远端",否则回调判定已切走→反复重连 */
    g_filemode = 0;
    ic_preview_set_enable(0);                      /* 远端时不采本地预览,省 CPU */
    ic_preview_clear();
    snprintf(g_cur_url, sizeof(g_cur_url), "%s", url);

    /* 三种源:
     *   camera.xxx      → HA 相机代理流(MJPEG,带 Long-Lived Token)
     *   http(s)://...   → 摄像头自带的 MJPEG over HTTP
     *   rtsp://...      → RTSP(JPEG/90000 走软解;H264/H265 需硬件解码) */
    if (!strncmp(url, "camera.", 7)) {
        const ic_ha_cfg_t * ha = ic_cfg_ha();
        if (!ha || !ha->host[0] || !ha->port) {
            printf("[monitor] HA 未配置,无法拉 %s\n", url);
            s_mj_codec_jpeg = 1;
            return;
        }
        char u[320], hdr[320];
        snprintf(u, sizeof(u), "http://%s:%d/api/camera_proxy_stream/%s", ha->host, ha->port, url);
        snprintf(hdr, sizeof(hdr), "Authorization: Bearer %s", ha->token);
        s_mj_codec_jpeg = 1;
        printf("[monitor] HA 相机流: %s\n", u);
        ic_mjpeg_start(u, hdr, mon_jpeg_cb, NULL);
        return;
    }
    if (!strncmp(url, "http://", 7)) {
        s_mj_codec_jpeg = 1;
        ic_mjpeg_start(url, NULL, mon_jpeg_cb, NULL);
        return;
    }
    /* 原厂方式:填**设备号码**(xxxx-xxxx),由 addr_tab 解析出 IP 再取流。
     * 语法: num:0006-2902             → 解析后用默认 RTSP 路径 rtsp://<ip>/
     *       num:0006-2902|rtsp://admin:pw@%s:554/cam/realmonitor?channel=1&subtype=1
     *                                → %s 处填解析出的 IP(适配大华等 IPC 的路径) */
    if (!strncmp(url, "num:", 4)) {
        char num[IC_ADDR_NUM_LEN] = "";
        char tpl[192] = "";
        const char * p1 = url + 4;
        const char * bar = strchr(p1, '|');
        if (bar) {
            int n = (int)(bar - p1); if (n > (int)sizeof(num) - 1) n = (int)sizeof(num) - 1;
            memcpy(num, p1, (size_t)n); num[n] = 0;
            snprintf(tpl, sizeof(tpl), "%s", bar + 1);
        } else {
            snprintf(num, sizeof(num), "%s", p1);
        }
        unsigned int ip = ic_addr_resolve_now(num, 800);   /* 表 → 6789 明文 → 9876 */
        if (!ip) {
            printf("[monitor] 号码 %s 解析失败:本网段无人应答,且静态表无此号码\n", num);
            s_mj_codec_jpeg = 1;
            return;
        }
        char ips[24]; struct in_addr ia; ia.s_addr = htonl(ip);
        snprintf(ips, sizeof(ips), "%s", inet_ntoa(ia));
        char u[256];
        if (tpl[0]) {
            const char * sp = strstr(tpl, "%s");
            if (sp) {
                int pre = (int)(sp - tpl);
                snprintf(u, sizeof(u), "%.*s%s%s", pre, tpl, ips, sp + 2);
            } else snprintf(u, sizeof(u), "rtsp://%s%s", ips, tpl);
        } else snprintf(u, sizeof(u), "rtsp://%s/", ips);
        printf("[monitor] 号码 %s -> %s,取流 %s\n", num, ips, u);
        s_mj_codec_jpeg = 0;
        if (ic_rtspc_start(u, NULL, NULL, mon_frame_cb, NULL) != 0)
            printf("[monitor] rtspc start fail: %s\n", u);
        return;
    }
    if (!strncmp(url, "rtsp://", 7) || !strncmp(url, "rtsp:", 5)) {
        s_mj_codec_jpeg = 0;                       /* 等 SDP 定了 codec 再定 */
        if (ic_rtspc_start(url, NULL, NULL, mon_frame_cb, NULL) != 0)
            printf("[monitor] rtspc start fail: %s\n", url);
        return;
    }
    printf("[monitor] 不支持的源: %s(camera.xxx / http:// / rtsp://)\n", url);
}

/* ------------------------------------------------------- 状态文本 */

/* ------------------------------------------------------- 相册目录 */

/* 抓拍落盘目录 = 录像/记录屏同一目录(/data/intercom/snap,无 /data 时退 CONFIG)。
 * **放 /data(flash)而不是 /tmp** —— /tmp 是 tmpfs,吃 RAM(见 PLATFORM.md 第 7 条)。 */
static void mon_snap_dir(char * out, int cap)
{
    const char * dir = ic_record_dir();
    snprintf(out, (size_t)cap, "%s", dir);
    char parent[96];
    snprintf(parent, sizeof(parent), "%s", dir);
    char * sl = strrchr(parent, '/');
    if (sl) { *sl = 0; mkdir(parent, 0755); }
    struct stat st;
    if (stat(out, &st) != 0) mkdir(out, 0755);
}

/* ------------------------------------------------------- 文件喂流(诊断) */

static int nal_type(const unsigned char * p, int len, int codec)
{
    if (len < 1) return -1;
    if (codec == 1) return (len < 2) ? -1 : ((p[0] >> 1) & 0x3F);
    return p[0] & 0x1F;
}

static int is_vcl(int t, int codec)
{
    if (codec == 1) return (t >= 0 && t <= 31);        /* H265 VCL */
    return (t == 1 || t == 5);                         /* H264 slice / IDR */
}

static int is_prefix(int t, int codec)
{
    if (codec == 1) return (t == 32 || t == 33 || t == 34 || t == 35 || t == 39);
    return (t == 6 || t == 7 || t == 8 || t == 9);
}

/* 把本地 Annex-B 裸流按访问单元喂给解码通路(与 RTSP 完全同一条 mon_frame_cb)。
 * 有限输入:喂完调 ic_vdec_end_input()(官方 sample 的顺序)。 */
static void * file_feed_thread(void * arg)
{
    (void)arg;
    int codec = IC_VDEC_H264;
    int is_jpeg = (s_fbuflen > 3 && s_fbuf[0] == 0xFF && s_fbuf[1] == 0xD8);

    if (is_jpeg) {
        codec = IC_VDEC_MJPEG;
        printf("[monitor] JPEG 文件回放(codec=MJPEG) %d B %d fps\n", s_fbuflen, s_ffps);
        mon_frame_cb(NULL, s_fbuf, s_fbuflen, 1, IC_VDEC_MJPEG, 0);
        s_frun = 0;
        return NULL;
    }

    for (int i = 0; i + 5 < s_fbuflen && i < 65536; i++) {
        if (s_fbuf[i] == 0 && s_fbuf[i+1] == 0 && s_fbuf[i+2] == 1) {
            int t = s_fbuf[i+3] & 0x1F;
            if (t == 0 || (s_fbuf[i+3] & 0x80)) codec = IC_VDEC_H265;
            break;
        }
    }
    printf("[monitor] 文件喂流 codec=%s len=%d fps=%d\n",
           codec == 1 ? "H265" : "H264", s_fbuflen, s_ffps);

    int au_start = -1, au_has_vcl = 0, emitted = 0, i = 0;
    while (s_frun) {
        int sc = -1, sclen = 0;
        for (int k = i; k + 3 < s_fbuflen; k++) {
            if (s_fbuf[k] == 0 && s_fbuf[k+1] == 0 && s_fbuf[k+2] == 1) { sc = k; sclen = 3; break; }
            if (k + 4 < s_fbuflen && s_fbuf[k] == 0 && s_fbuf[k+1] == 0 && s_fbuf[k+2] == 0 && s_fbuf[k+3] == 1) { sc = k; sclen = 4; break; }
        }
        if (sc < 0) {
            if (au_start >= 0 && au_has_vcl) {
                mon_frame_cb(NULL, s_fbuf + au_start, s_fbuflen - au_start, 1, codec, 0);
                emitted++;
            }
            break;
        }
        if (au_start >= 0) {
            int t = nal_type(s_fbuf + sc + sclen, s_fbuflen - sc - sclen, codec);
            int boundary = ((is_prefix(t, codec) || is_vcl(t, codec)) && au_has_vcl) ||
                           (sc - au_start > 400 * 1024);
            if (boundary) {
                int key = 0;
                for (int k = au_start; k + 4 < sc; k++)
                    if (s_fbuf[k]==0 && s_fbuf[k+1]==0 && s_fbuf[k+2]==1) {
                        int tt = nal_type(s_fbuf + k + 3, sc - k - 3, codec);
                        if (codec == 1 ? (tt >= 16 && tt <= 21) : (tt == 5)) { key = 1; break; }
                    }
                mon_frame_cb(NULL, s_fbuf + au_start, sc - au_start, key, codec, 0);
                emitted++;
                usleep(s_ffps > 0 ? (unsigned)(1000000 / s_ffps) : 66000);
                au_start = -1; au_has_vcl = 0;
                if (!s_frun) break;
            }
        }
        if (au_start < 0) au_start = sc;
        if (is_vcl(nal_type(s_fbuf + sc + sclen, s_fbuflen - sc - sclen, codec), codec)) au_has_vcl = 1;
        i = sc + sclen + 1;
    }

    printf("[monitor] 喂流完成,共 %d 个访问单元\n", emitted);
    s_frun = 0;
    return NULL;
}

static void remote_stop(void)
{
    ic_monitor_stop_file();
    if (ic_mjpeg_active()) ic_mjpeg_stop();
    if (ic_rtspc_active()) ic_rtspc_stop();
    if (ic_vdec_is_open()) ic_vdec_close();
    g_vdec_codec = -1;
    g_cur_url[0] = '\0';
    g_remote = 0; g_filemode = 0;
    s_disp_req = DISP_LOCAL;
}

void ic_monitor_stop_file(void)
{
    if (s_ftid_ok) {
        s_frun = 0;
        pthread_join(s_ftid, NULL);
        s_ftid_ok = 0;
    }
    g_filemode = 0;
}

/* 诊断入口:把本地裸流/JPEG 当监视画面回放(须在 UI 线程调用) */
int ic_monitor_play_file(const char * path, int fps)
{
    ic_monitor_stop_file();
    if (g_remote) remote_stop();
    /* ★必须**同时停掉门禁 SDP 会话**:打开监控页会自动起它(refresh_source→sdp client start),
     * 而它会不停重发 INVITE、反复重开 MJPEG 解码器 —— 真机实测把文件回放整个挤掉:
     * 日志里 codec=2(门禁 MJPEG)与 codec=0(回放 H264)交替重开,回放请求甚至拿不到解码器
     * (解码器仍按上一个文件的尺寸打开),H.264 一帧不出。回放=诊断源,应独占显示通路。 */
    if (ic_sdp_client_running()) ic_sdp_client_stop();
    if (ic_rtspc_active()) ic_rtspc_stop();
    if (ic_mjpeg_active()) ic_mjpeg_stop();
    s_sdp_on = 0;
    g_remote = 0;

    int fd = open(path, O_RDONLY);
    if (fd < 0) { printf("[monitor] file open fail: %s (errno=%d)\n", path, errno); return -1; }
    off_t sz = lseek(fd, 0, SEEK_END);
    lseek(fd, 0, SEEK_SET);
    if (sz <= 0 || sz > 8 * 1024 * 1024) {
        close(fd); printf("[monitor] file size bad %ld\n", (long)sz); return -2;
    }
    if (s_fbcap < (int)sz) {
        unsigned char * nb = (unsigned char *)realloc(s_fbuf, (size_t)sz);
        if (!nb) { close(fd); printf("[monitor] file buf alloc fail %ld\n", (long)sz); return -3; }
        s_fbuf = nb; s_fbcap = (int)sz;
    }
    s_fbuflen = (int)read(fd, s_fbuf, (size_t)sz);
    close(fd);
    if (s_fbuflen <= 0) return -4;

    s_ffps = (fps > 0 && fps <= 60) ? fps : 15;
    ic_vdec_set_pref(s_fpref_out, s_fpref_sc);
    s_src_hint_w = s_src_hint_h = 0;
    if (s_fbuf[0] == 0xFF && s_fbuf[1] == 0xD8)
        ic_jpeg_size(s_fbuf, s_fbuflen, &s_src_hint_w, &s_src_hint_h);
    else
        ic_sps_h264_scan(s_fbuf, s_fbuflen, &s_src_hint_w, &s_src_hint_h);
    printf("[monitor] 源尺寸提示=%dx%d\n", s_src_hint_w, s_src_hint_h);

    g_filemode = 1; g_remote = 0;
    ic_preview_set_enable(0);
    ic_preview_clear();
    s_disp_req = DISP_LOCAL;
    g_active = 1;
    if (g_timer) lv_timer_resume(g_timer);

    s_frun = 1;
    if (pthread_create(&s_ftid, NULL, file_feed_thread, NULL) != 0) {
        s_frun = 0; g_filemode = 0;
        return -5;
    }
    s_ftid_ok = 1;
    printf("[monitor] 文件回放启动: %s (%d B, %d fps)\n", path, s_fbuflen, s_ffps);
    return 0;
}

static int cam_total(void) { return ic_cfg_cam_count(); }

/* 按索引取门禁号码(不动 g_lens):给"切镜头前先看目标是谁"用 */
static void cur_door_num_by(int lens, char * out, int cap)
{
    if (out && cap > 0) out[0] = 0;
    if (out && cap > 0 && lens >= 0 && lens < ic_cfg_cam_count())
        ic_cfg_cam_get(lens, out, cap, NULL, 0, NULL, 0);
}

/* 当前门禁的号码(0..count-1);越界返回空串 */
static void cur_door_num(char * out, int cap)
{
    out[0] = 0;
    if (g_lens >= 0 && g_lens < ic_cfg_cam_count())
        ic_cfg_cam_get(g_lens, out, cap, NULL, 0, NULL, 0);
}

static void cam_status_render(void)
{
    char num[IC_CAM_NUM_LEN] = "";
    char name[IC_CAM_NAME_LEN] = "";
    char who[IC_CAM_NUM_LEN + IC_CAM_NAME_LEN + 8] = "";
    /* fps 后缀:量到才显示(否则留空,避免"0.0fps"看着像故障) */
    char fps[16] = "";
    if (s_fps_x10 >= 0)
        snprintf(fps, sizeof(fps), " %d.%dfps", s_fps_x10 / 10, s_fps_x10 % 10);
    if (g_lens >= 0 && g_lens < ic_cfg_cam_count())
        ic_cfg_cam_get(g_lens, num, sizeof(num), name, sizeof(name), NULL, 0);
    /* 名字+号码都显示(2026-09-29 用户要求"监控名字也要能显示"):名字空/同号只显号码 */
    if (num[0]) {
        if (name[0] && strcmp(name, num) != 0)
            snprintf(who, sizeof(who), "%s %s", name, num);
        else
            snprintf(who, sizeof(who), "%s", num);
    }
    if (g_filemode) {
        int c = g_vdec_codec;
        lv_label_set_text_fmt(g_mode_lbl, "文件回放 %s%s",
                             ic_vdec_is_open() ? (c == 0 ? "H264" : (c == 1 ? "H265" : "MJPEG")) : "起解中",
                             fps);
        lv_obj_set_style_text_color(g_mode_lbl, CLR_ACCENT, 0);
        return;
    }
    if (who[0]) {
        /* 门口机 SDP 监控:名字(号码) + 编码(H264/MJPEG) + 硬解/软解 + 每秒速率 */
        char st[96] = "未开始";
        lv_color_t col = CLR_TEXT_OFF;
        if (ic_sdp_client_running()) {
            /* 屏上直接标出解码方式:硬解/软解一眼可辨(排查时不用去翻日志) */
            const char * how = mj_hw_enabled() ? (ic_vdec_is_open() ? "硬解" : "硬解待开") : "软解";
            int cv = ic_sdp_client_codec();
            const char * codec = (cv == IC_SDP_CODEC_H264) ? "H264"
                               : (cv == IC_SDP_CODEC_JPEG) ? "MJPEG" : "起流中";
            char rate[32] = "";
            if (s_pkts_ps >= 0)
                snprintf(rate, sizeof(rate), " %dpkt/s %dKB/s", s_pkts_ps, s_kbps);
            snprintf(st, sizeof(st), "监视中 %s %s%s%s", codec, how, rate, fps);
            col = CLR_OK;
        }
        lv_label_set_text_fmt(g_mode_lbl, "%s  %s", who, st);
        lv_obj_set_style_text_color(g_mode_lbl, col, 0);
        return;
    }
    lv_label_set_text(g_mode_lbl, "未选门禁");
    lv_obj_set_style_text_color(g_mode_lbl, CLR_TEXT_OFF, 0);
}

/* ------------------------------------------------------- 定时器 */

static void mon_timer_cb(lv_timer_t * tm)
{
    (void)tm;
    if (!g_active || !g_img) return;

    /* 显示帧率:每秒算一次并把状态行(含 fps)重画一次 */
    {
        int prev = s_fps_x10;
        mon_fps_tick();
        if (s_fps_x10 != prev) cam_status_render();
    }

    /* 看门狗请求重启会话(门禁):在这里执行才碰得到 LVGL/定时器 */
    if (s_req_restart) {        /* 自愈重启已在看门狗线程做完 → 这里只刷状态 */
        s_req_restart = 0;
        cam_status_render();
    }
    if (s_dsc_dirty) { s_dsc_dirty = 0; if (s_disp_req < 0) s_disp_req = DISP_VDEC; }
    if (s_disp_req >= 0) {                          /* UI 线程换图源 */
        int req = s_disp_req; s_disp_req = -1;
        /* 只接受**与 MON 同尺寸**的缓冲:本地预览缓冲(ic_preview_buf,640x360)与现在的
         * DSC(640x480)不一致,若指过去 LVGL 会越界读 300KB(本机已无"本机镜头"功能,该分支
         * 实际上不会走到);JSETP/VDEC 两条活路径的缓冲都由 MON_W/H 分配,尺寸天然一致。 */
        unsigned char * want = (req == DISP_JPEG) ? s_jbuf
                             : (req == DISP_VDEC) ? ic_vdec_buf()
                             : NULL;
        if (want && g_img && g_dsc.data != want) {
            mon_set_src(want);
            printf("[monitor] 图源切到 %s 缓冲\n",
                   req == DISP_JPEG ? "JPEG" : (req == DISP_VDEC ? "VDEC" : "本地预览"));
        }
    }
    if ((s_sdp_on || g_remote || g_filemode) && ic_vdec_is_open()) {
        /* ★硬件上屏(s_vo_gui=1 时):把解码器的 DMA YUV 帧直接交给 VO 做
         * YUV→RGB888 + 缩放,写进 GUI 图层缓冲 —— 省掉软转+软缩放(真机实测这两步
         * 是 CPU 100% 的主因)。此时**不 invalidate 画布**:LVGL 不重绘那块,
         * 硬件写进去的像素才留得住(/api/snap 里能直接看到)。 */
        int r = 0;
        int use_vo = vo_gui_enabled();
        if (s_get_run && s_get_live) {
            /* H.264/H265:取帧交给专属线程(样例 vdec_get_frame_th 同款),
             * UI 线程只刷状态,避免两处抢帧/抢层。软转模式补个重绘(取帧线程不碰 LVGL)。 */
            if (!use_vo) lv_obj_invalidate(g_img);
            cam_status_render();
        } else if (use_vo && mon_blit_on()) {
            r = ic_vdec_pull_to_gui(MON_X, MON_Y, MON_W, MON_H);
            if (r == -2) {                     /* 非 YUV 帧或硬件拒绝 → 永久回落软转 */
                printf("[monitor] VO 硬转不可用 → 回落软件转换\n");
                s_vo_gui = 0; use_vo = 0;
            }
        }
        if (r == 1) {
            disp_frame_tick();
            cam_status_render();               /* 帧数/状态跟着走 */
        } else if (r == 0 && !use_vo && !(s_get_run && s_get_live)) {
            /* 软转路径:默认,以及 VO 回落之后(有专属取帧线程时不在这里抢帧) */
            if (ic_vdec_pull() == 1) {
                disp_frame_tick();
                lv_obj_invalidate(g_img);
                cam_status_render();
            }
        }
    } else {
        lv_obj_invalidate(g_img);                  /* 本地/软解:有帧一直在刷 */
    }

    /* 诊断:每 ~1s 采样 framebuffer 视频区(192,112 起 640x360),看视频是否真写进屏层 */
#ifdef IC_PLATFORM_AK
    {
        static int s_tick = 0;
        if ((s_tick++ % 25) == 0) {
            const unsigned char * fb = (const unsigned char *)(uintptr_t)anyka_gui_info.vir_addr;
            if (fb) {
                long sum = 0, nonblk = 0; int n = 0;
                for (int yy = 112; yy < 472; yy += 8)
                    for (int xx = 192; xx < 832; xx += 8) {
                        const unsigned char * p = fb + (size_t)yy * ANYKA_LCD_W * 3 + (size_t)xx * 3;
                        sum += p[0] + p[1] + p[2]; n++;
                        if (p[0] > 10 || p[1] > 10 || p[2] > 10) nonblk++;
                    }
                printf("[mon] fb 视频区 mean=%ld nonblk=%ld/%d\n", sum / (n * 3), nonblk, n);
            }
        }
    }
#endif
}

/* ------------------------------------------------------- 门禁切换 */

static void refresh_source(void)
{
    char num[IC_CAM_NUM_LEN] = "";
    cur_door_num(num, sizeof(num));

    /* 本设备无摄像头 → 门禁 = 现场网 SDP 监控。
     * 旧 rtsp/http/camera 源在配置里不会出现(ic_cfg_cam 只存号码),不再分发。 */
    if (num[0]) {
        /* 停旧源(若 SDP 会话在跑) */
        if (ic_sdp_client_running()) ic_sdp_client_stop();
        if (ic_rtspc_active()) ic_rtspc_stop();
        if (ic_mjpeg_active()) ic_mjpeg_stop();
        ic_preview_set_enable(0);
        g_remote = 0;
        g_active = 1;
        if (g_timer) lv_timer_resume(g_timer);

        /* ★切门禁:把**上一台的解码器与显示缓冲**一起交出去(2026-09-26 用户实测
         * "信号切了、画面没切"):ic_sdp_client_stop() 只断流,解码器还开着、屏上那块
         * 缓冲里还是上一台解出来的最后一帧 ⇒ 画面停在旧门禁(且新门禁的帧可能因为
         * 编码/参数不同被拒,真机观察到 err 增长)。
         * 这里沿用"帧停滞自愈"里已验证的非阻塞复位(trylock,_reopen 不阻塞 UI):
         *   ① 先断图源(mon_set_src(NULL))—— 免得随后 close 让 LVGL 指着悬垂缓冲;
         *   ② 复位解码器 + g_vdec_codec=-1 → 新会话首帧会让 feed 路径重新打开;
         *   ③ 显示缓冲铺黑,明确"正在切换",而不是留着上一台那帧。 */
        printf("[monitor] 切门禁:交还解码器/显示缓冲(open=%d codec=%d)\n",
               ic_vdec_is_open(), g_vdec_codec);
        mon_set_src(NULL);
        ic_monitor_forget_cached_frame();
        if (ic_vdec_trylock_reopen()) printf("[monitor] 解码器已复位\n");
        g_vdec_codec = -1;
        s_dsc_dirty = 0;
        s_disp_req = -1;
        if (s_jbuf) {
            memset(s_jbuf, 0, (size_t)MON_W * MON_H * 4);
            mon_set_src(s_jbuf);
        }

        /* 号码 → IP(查表,失败组播发现) */
        unsigned int ip = ic_addr_resolve_now(num, 800);   /* 表 → 6789 明文 → 9876 */
        if (!ip) {
            printf("[monitor] 门禁 %s 解析失败\n", num);
            lv_label_set_text_fmt(g_mode_lbl, "门禁 %s 离线", num);
            lv_obj_set_style_text_color(g_mode_lbl, CLR_DANGER, 0);
            cam_status_render();
            return;
        }
        char ips[24]; struct in_addr ia; ia.s_addr = htonl(ip);
        snprintf(ips, sizeof(ips), "%s", inet_ntoa(ia));
        const ic_eng_cfg_t * eng = ic_cfg_eng();
        printf("[monitor] 门禁 %s -> %s,起 SDP 监控\n", num, ips);
        if (ic_sdp_client_start(ips, num, eng ? eng->code : "0006-3001",
                                IC_SDP_KIND_MONITOR, NULL) != 0)
            printf("[monitor] sdp start fail\n");
        cam_status_render();
        return;
    }

    /* 未选/空列表:停源,留黑 */
    if (ic_sdp_client_running()) ic_sdp_client_stop();
    if (ic_rtspc_active()) ic_rtspc_stop();
    if (ic_mjpeg_active()) ic_mjpeg_stop();
    ic_preview_set_enable(0);
    g_active = 0;
    mon_set_src(NULL);               /* 无源:清图源(本地预览是 640x360,不能当 640x440 图源) */
    if (g_timer) lv_timer_pause(g_timer);
    cam_status_render();
}

/* 左侧门禁按钮点击:切到该路 */
static void door_btn_cb(lv_event_t * e)
{
    int idx = (int)(intptr_t)lv_obj_get_user_data(lv_event_get_target(e));
    if (idx < 0 || idx >= ic_cfg_cam_count()) return;
    g_lens = idx;
    refresh_source();
    /* 高亮当前选中 */
    if (g_door_list) {
        uint32_t cnt = lv_obj_get_child_cnt(g_door_list);
        for (uint32_t i = 0; i < cnt; i++) {
            lv_obj_t * child = lv_obj_get_child(g_door_list, i);
            int is_sel = (i == (uint32_t)g_lens);
            lv_obj_set_style_bg_color(child, is_sel ? CLR_PRIMARY : CLR_SURFACE2, 0);
            if (lv_obj_get_child_cnt(child) > 0) {
                lv_obj_t * c0 = lv_obj_get_child(child, 0);
                lv_obj_set_style_text_color(c0, CLR_TEXT_ON, 0);
            }
        }
    }
}

/* 底部解锁:当前会话(或临时会话)发 0x0216 */
static void unlock_cb(lv_event_t * e)
{
    (void)e;
    char num[IC_CAM_NUM_LEN] = "";
    cur_door_num(num, sizeof(num));
    if (!num[0]) return;
    unsigned int ip = ic_addr_resolve_now(num, 800);   /* 表 → 6789 明文 → 9876 */
    if (!ip) { printf("[monitor] 解锁 %s:解析失败\n", num); return; }
    char ips[24]; struct in_addr ia; ia.s_addr = htonl(ip);
    snprintf(ips, sizeof(ips), "%s", inet_ntoa(ia));
    const ic_eng_cfg_t * eng = ic_cfg_eng();
    printf("[monitor] 解锁门禁 %s (%s)\n", num, ips);
    ic_sdp_client_unlock_num(ips, num, eng ? eng->code : "0006-3001");
}

/* 底部挂断:当前 SDP 会话发 0x0214 并停 */
static void hangup_cb(lv_event_t * e)
{
    (void)e;
    printf("[monitor] 挂断\n");
    if (ic_sdp_client_running()) ic_sdp_client_stop();
    lv_label_set_text(g_mode_lbl, "已挂断");
    lv_obj_set_style_text_color(g_mode_lbl, CLR_TEXT_OFF, 0);
}

/* 解锁/挂断 二次确认(2026-09-29 用户要求)。确认条放视频窗下方空带(196,532,640,64):
 * 视频窗区域被硬件视频层占着,弹窗画上去可能被盖住,不能居中。 */
static void unlock_ask_cb(lv_event_t * e)
{
    (void)e;
    char num[IC_CAM_NUM_LEN] = "";
    static char msg[64];
    cur_door_num(num, sizeof(num));
    if (!num[0]) return;
    snprintf(msg, sizeof(msg), "确认解锁门禁 %s ?", num);
    ic_win_confirm(196, 532, 640, 64, msg, "确认解锁", CLR_DANGER, unlock_cb);
}

static void hangup_ask_cb(lv_event_t * e)
{
    (void)e;
    ic_win_confirm(196, 532, 640, 64, "确认挂断当前会话?", "确认挂断", CLR_DANGER, hangup_cb);
}

/* 底部对讲:呼叫当前选中门禁(主叫 INVITE + 双向 PCMA),切对讲屏 */
static void monitor_call_cb(lv_event_t * e)
{
    (void)e;
    char num[IC_CAM_NUM_LEN] = "";
    cur_door_num(num, sizeof(num));
    if (!num[0]) return;
    unsigned int ip = ic_addr_resolve_now(num, 800);   /* 表 → 6789 明文 → 9876 */
    if (!ip) { printf("[monitor] 呼叫 %s:解析失败\n", num); return; }
    char ips[24]; struct in_addr ia; ia.s_addr = htonl(ip);
    snprintf(ips, sizeof(ips), "%s", inet_ntoa(ia));
    const ic_eng_cfg_t * eng = ic_cfg_eng();
    printf("[monitor] 呼叫门禁 %s (%s)\n", num, ips);
    if (ic_sdp_client_start(ips, num, eng ? eng->code : "0006-3001",
                            IC_SDP_KIND_CALL, NULL) == 0)
        ic_ui_push(IC_WIN_TALK);     /* 进对讲屏,状态"呼叫中..." */
    else
        printf("[monitor] 呼叫启动失败\n");
}

/* 抓拍留影(监视):本机走 preview 缓冲,远端走解码缓冲 —— 同一落盘格式。
 * 返回 0 成功;成功时 path 里是落地文件(供 Web 侧回报)。 */
int ic_monitor_snap_now(char * path_out, int cap)
{
    char dir[128], path[256], ts[64];
    mon_snap_dir(dir, sizeof(dir));

    time_t now = time(NULL);
    struct tm tmv;
    localtime_r(&now, &tmv);
    strftime(ts, sizeof(ts), "mon_%Y%m%d_%H%M%S", &tmv);
    snprintf(path, sizeof(path), "%s/%s.bmp", dir, ts);

    int rc = -1;
    if (g_remote || g_filemode) {
        /* 远端/文件回放:解码缓冲(纯 CPU 写盘,不碰 VENC —— 与 VDEC 并发会崩) */
        unsigned char * b = ic_vdec_buf();
        if (b && ic_vdec_is_open()) rc = ic_preview_save_bmp_ex(path, b, MON_W, MON_H);
        else if (s_jbuf) rc = ic_preview_save_bmp_ex(path, s_jbuf, MON_W, MON_H);
    } else {
        if (ic_preview_is_on()) rc = ic_preview_save_bmp(path);
    }
    if (rc == 0 && path_out && cap > 0) snprintf(path_out, (size_t)cap, "%s", path);
    printf("[monitor] snap lens=%d remote=%d rc=%d %s\n", g_lens, g_remote, rc, path);
    return rc;
}

static void snap_cb(lv_event_t * e)
{
    (void)e;
    char path[256] = "";
    int rc = ic_monitor_snap_now(path, sizeof(path));
    if (g_snap_lbl)
        lv_label_set_text(g_snap_lbl, rc == 0 ? "已抓拍" : "抓拍失败");
}

/* ------------------------------------------------------- 构建 */

static void monitor_back_cb(lv_event_t * e) { (void)e; ic_ui_back(); }

static void monitor_pause(void)
{
    g_active = 0;
    if (g_timer) lv_timer_pause(g_timer);
    /* ★退屏时把 VO 硬写目标立刻清掉 + 延时一次全屏重绘(mon_blit_on 注释里的根因):
     * VO 写的是 LVGL 自己的 framebuffer,屏切走后残留视频像素会留在新屏上
     * (实测"退首页画面还叠着")。停写由 mon_blit_on 门控保证;残留像素靠
     * mon_req_timer_cb 里那次全屏重绘抹掉(延时 200ms:等可能还在 VO ioctl 里的
     * 最后一帧落完,一次抹干净)。 */
    ic_vdec_set_gui_target(0, 0, 0, 0, 0);
    s_req_wipe = 1;
    if (g_filemode) {
        ic_monitor_stop_file();
    } else if (g_remote) {
        if (ic_mjpeg_active()) ic_mjpeg_stop_async();
        if (ic_rtspc_active()) ic_rtspc_stop_async();   /* 非阻塞停流,不冻 UI */
        printf("[monitor] leave -> 收流停止请求\n");
    } else {
        ic_preview_set_enable(0);
        /* ★离开监控页要把**监视**会话收掉(2026-09-26 用户实测反馈):
         * 以前这里什么都不做 ⇒ 屏上已经回到桌面,门口机会话却还在跑、还在解码
         * (实况:sdp=1、frames 每秒还在涨),于是出现"设备回桌面了,网页预览却还在
         * 正常出画"的怪象,而且白白吃 CPU/内存。对讲(kind=1)不能停 —— 对讲屏还要
         * 用这路视频。重新进监控页时 refresh_source() 会重新 start(门禁会重新推流)。 */
        if (ic_sdp_client_running() && ic_sdp_client_kind() == 0) {
            printf("[monitor] leave -> 停监视会话(面板已离开监控页,不再空拉流)\n");
            ic_sdp_client_stop();
            /* ★1.0.96:停会话后**真关解码器**。以前只停 SDP 收流,vdec 一直开着不还
             * DMA/ION ⇒ 内存阀"停会话→回收"的前提是假的,硬解内存只涨不落(见 1.0.96
             * 崩溃分析:MemFree 13.6MB→0 → OOM 杀 telnetd/getty/app → 整机失联)。
             * 只排除"切去对讲屏"(ic_ui_switch 先置目标窗口再调本函数,此时 ic_ui_active
             * 已是新窗口):对讲屏要复用这路解码缓冲,不能关。切去其它屏/首页都关,
             * 下次进监控喂帧时 ic_vdec 自动重开(重开路径=停滞看门狗同款,已实机验证)。 */
            if (ic_ui_active() != IC_WIN_TALK) ic_vdec_trylock_reopen();
        }
    }
}

static void monitor_resume(void)
{
    ic_preview_set_enable(1);
    g_active = 1;
    if (g_timer) lv_timer_resume(g_timer);
    door_list_refresh();
    refresh_source();        /* 门禁:按 g_lens 起 SDP 监控;旧 rtsp 源不重连(本设备无摄像头) */
}

lv_obj_t * ic_build_monitor(void)
{
    lv_obj_t * scr = ic_win_scr();

    ic_win_header(scr, "监控", NULL, monitor_back_cb);

    /* 实时状态行:视频窗正下方(名字+编码+速率+帧率),不挤标题栏 */
    g_mode_lbl = lv_label_create(scr);
    lv_label_set_text(g_mode_lbl, "未选门禁");
    lv_obj_add_style(g_mode_lbl, &ic_style_label, 0);
    lv_obj_set_style_text_color(g_mode_lbl, CLR_TEXT_OFF, 0);
    lv_obj_set_pos(g_mode_lbl, MON_X, 548);

    /* 左侧门禁列表:与视频窗上下沿对齐(y=MON_Y..MON_Y+MON_H),只允许纵向滚动 */
    g_door_list = lv_obj_create(scr);
    lv_obj_set_size(g_door_list, 172, MON_H);
    lv_obj_set_pos(g_door_list, 12, MON_Y);
    lv_obj_set_style_bg_color(g_door_list, CLR_SURFACE, 0);
    lv_obj_set_style_bg_opa(g_door_list, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(g_door_list, 1, 0);
    lv_obj_set_style_border_color(g_door_list, CLR_BORDER, 0);
    lv_obj_set_style_radius(g_door_list, 14, 0);
    lv_obj_add_flag(g_door_list, LV_OBJ_FLAG_SCROLLABLE);   /* 34 台须滚动 */
    lv_obj_set_scroll_dir(g_door_list, LV_DIR_VER);  /* 只纵向滚:长名截断,不出横向滚动条 */

    /* 画面(中央) */
    g_img = lv_img_create(scr);
    /* 不在这里 set_src:此刻还没有 MON 尺寸的帧(g_dsc.data=NULL),等定时器换源 */
    lv_obj_set_pos(g_img, MON_X, MON_Y);

    /* 右侧操作列(竖排):对讲/解锁/挂断/抓拍 —— 原底部横排移过来 */
    lv_obj_t * talk_btn = lv_obj_create(scr);
    lv_obj_clear_flag(talk_btn, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_SCROLL_CHAIN);
    lv_obj_add_style(talk_btn, &ic_style_btn, 0);
    lv_obj_set_size(talk_btn, 156, 80);
    lv_obj_set_pos(talk_btn, 856, 114);
    lv_obj_set_style_bg_color(talk_btn, CLR_PRIMARY, 0);
    lv_obj_add_event_cb(talk_btn, monitor_call_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t * talk_lbl = lv_label_create(talk_btn);
    lv_label_set_text(talk_lbl, "对讲");
    lv_obj_add_style(talk_lbl, &ic_style_label, 0);
    lv_obj_set_style_text_color(talk_lbl, CLR_TEXT_ON, 0);
    lv_obj_center(talk_lbl);

    g_unlock_btn = lv_obj_create(scr);
    lv_obj_clear_flag(g_unlock_btn, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_SCROLL_CHAIN);
    lv_obj_add_style(g_unlock_btn, &ic_style_btn, 0);
    lv_obj_set_size(g_unlock_btn, 156, 80);
    lv_obj_set_pos(g_unlock_btn, 856, 218);
    lv_obj_set_style_bg_color(g_unlock_btn, CLR_OK, 0);
    lv_obj_add_event_cb(g_unlock_btn, unlock_ask_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t * unl_lbl = lv_label_create(g_unlock_btn);
    lv_label_set_text(unl_lbl, "解锁");
    lv_obj_add_style(unl_lbl, &ic_style_label, 0);
    lv_obj_set_style_text_color(unl_lbl, CLR_TEXT_ON, 0);
    lv_obj_center(unl_lbl);

    g_hangup_btn = lv_obj_create(scr);
    lv_obj_clear_flag(g_hangup_btn, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_SCROLL_CHAIN);
    lv_obj_add_style(g_hangup_btn, &ic_style_btn, 0);
    lv_obj_set_size(g_hangup_btn, 156, 80);
    lv_obj_set_pos(g_hangup_btn, 856, 322);
    lv_obj_set_style_bg_color(g_hangup_btn, CLR_DANGER, 0);
    lv_obj_add_event_cb(g_hangup_btn, hangup_ask_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t * hup_lbl = lv_label_create(g_hangup_btn);
    lv_label_set_text(hup_lbl, "挂断");
    lv_obj_add_style(hup_lbl, &ic_style_label, 0);
    lv_obj_set_style_text_color(hup_lbl, CLR_TEXT_ON, 0);
    lv_obj_center(hup_lbl);

    g_snap_btn = lv_obj_create(scr);
    lv_obj_clear_flag(g_snap_btn, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_SCROLL_CHAIN);
    lv_obj_add_style(g_snap_btn, &ic_style_btn, 0);
    lv_obj_set_size(g_snap_btn, 156, 80);
    lv_obj_set_pos(g_snap_btn, 856, 426);
    lv_obj_set_style_bg_color(g_snap_btn, CLR_PRIMARY, 0);
    lv_obj_add_event_cb(g_snap_btn, snap_cb, LV_EVENT_CLICKED, NULL);
    g_snap_lbl = lv_label_create(g_snap_btn);
    lv_label_set_text(g_snap_lbl, "抓拍");
    lv_obj_add_style(g_snap_lbl, &ic_style_label, 0);
    lv_obj_set_style_text_color(g_snap_lbl, CLR_TEXT_ON, 0);
    lv_obj_center(g_snap_lbl);

    /* 按配置填充门禁按钮 */
    door_list_refresh();

    return scr;
}

/* 重建左侧门禁按钮列(进入屏/配置变化时) */
static void door_list_refresh(void)
{
    if (!g_door_list) return;
    lv_obj_clean(g_door_list);
    int n = ic_cfg_cam_count();
    for (int i = 0; i < n && i < IC_CAM_MAX; i++) {
        char num[IC_CAM_NUM_LEN], name[IC_CAM_NAME_LEN];
        ic_cfg_cam_get(i, num, sizeof(num), name, sizeof(name), NULL, 0);
        lv_obj_t * b = lv_obj_create(g_door_list);
        lv_obj_remove_style_all(b);
        lv_obj_clear_flag(b, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_SCROLL_CHAIN | LV_OBJ_FLAG_SCROLL_MOMENTUM);
        lv_obj_add_flag(b, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_size(b, 148, 52);
        lv_obj_set_pos(b, 12, 8 + i * 60);
        lv_obj_set_style_bg_color(b, (i == g_lens) ? CLR_PRIMARY : CLR_SURFACE2, 0);
        lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0);
        lv_obj_set_style_radius(b, 12, 0);
        lv_obj_set_user_data(b, (void *)(intptr_t)i);
        lv_obj_add_event_cb(b, door_btn_cb, LV_EVENT_CLICKED, NULL);
        /* 长名定宽 DOT 截断:超宽文本是列表出横向滚动的根源 */
        if (name[0] && strcmp(name, num) != 0) {
            /* 有名字:上行名字、下行号码(号码是真标识,不能丢) */
            lv_obj_t * lbl = lv_label_create(b);
            lv_label_set_long_mode(lbl, LV_LABEL_LONG_DOT);
            lv_obj_set_width(lbl, 132);
            lv_label_set_text_fmt(lbl, "%s", name);
            lv_obj_add_style(lbl, &ic_style_label, 0);
            lv_obj_set_style_text_align(lbl, LV_TEXT_ALIGN_CENTER, 0);
            lv_obj_set_style_text_color(lbl, CLR_TEXT_ON, 0);
            lv_obj_align(lbl, LV_ALIGN_TOP_MID, 0, 6);
            lv_obj_t * sub = lv_label_create(b);
            lv_label_set_long_mode(sub, LV_LABEL_LONG_DOT);
            lv_obj_set_width(sub, 132);
            lv_label_set_text_fmt(sub, "%s", num);
            lv_obj_add_style(sub, &ic_style_label, 0);
            lv_obj_set_style_text_align(sub, LV_TEXT_ALIGN_CENTER, 0);
            lv_obj_set_style_text_color(sub, CLR_TEXT_ON, 0);
            lv_obj_set_style_text_opa(sub, LV_OPA_70, 0);
            lv_obj_align(sub, LV_ALIGN_BOTTOM_MID, 0, -6);
        } else {
            lv_obj_t * lbl = lv_label_create(b);
            lv_label_set_long_mode(lbl, LV_LABEL_LONG_DOT);
            lv_obj_set_width(lbl, 132);
            lv_label_set_text_fmt(lbl, "%s", name[0] ? name : num);
            lv_obj_add_style(lbl, &ic_style_label, 0);
            lv_obj_set_style_text_align(lbl, LV_TEXT_ALIGN_CENTER, 0);
            lv_obj_set_style_text_color(lbl, CLR_TEXT_ON, 0);
            lv_obj_center(lbl);
        }
    }
    if (n == 0) {
        lv_obj_t * l = lv_label_create(g_door_list);
        lv_label_set_text(l, "无门禁\n请到设置/Web 添加");
        lv_obj_add_style(l, &ic_style_label, 0);
        lv_obj_set_style_text_color(l, CLR_TEXT_OFF, 0);
        lv_obj_set_pos(l, 16, 16);
    }
}

/* 切屏钩子:进入 Monitor 打开取流,离开关闭。由 ic_ui 调用。 */
void ic_monitor_on_enter(void) { monitor_resume(); }
void ic_monitor_on_leave(void) { monitor_pause(); }

void ic_monitor_init(void)
{
    mon_stall_watchdog_start();   /* 帧停滞自愈(见上) */
    mon_mem_valve_start();        /* 内存阀门:硬解吃内存时先停会话保命(见上) */
    mon_decode_thread_start();    /* 收流/解码解耦的解码线程(见上) */
    ic_preview_init();

    lv_img_header_t hdr;
    memset(&hdr, 0, sizeof(hdr));
    hdr.always_zero = 0;
    hdr.reserved    = 0;
    hdr.w  = MON_W;
    hdr.h  = MON_H;
    hdr.cf = LV_IMG_CF_TRUE_COLOR;

    g_dsc.header    = hdr;
    g_dsc.data_size = MON_W * MON_H * 4;
    g_dsc.data      = NULL;          /* 图源由 mon_set_src 统一设(见其注释:尺寸必须 = MON) */

    /* 定时器:本地只 invalidate;远端顺带 pull 解码帧 */
    g_timer = lv_timer_create(mon_timer_cb, 40, NULL);
    lv_timer_pause(g_timer);

    /* 常驻(不暂停):消费远程请求 */
    g_req_timer = lv_timer_create(mon_req_timer_cb, 200, NULL);
}

/* 常驻请求定时器:把远程请求搬到 UI 线程执行 */
static void mon_req_timer_cb(lv_timer_t * tm)
{
    (void)tm;
    if (s_req_wipe) {
        s_req_wipe = 0;
        lv_obj_invalidate(lv_scr_act());   /* 全屏重绘:VO 硬写的残留像素只有重绘盖得掉 */
    }
    if (s_req_sdp_on) {
        s_req_sdp_on = 0;
        printf("[monitor] SDP 现场网监控激活\n");
        ic_ui_switch(IC_WIN_MONITOR);
        s_sdp_on = 1;
        g_active = 1;
        if (g_timer) lv_timer_resume(g_timer);
        /* ★这里**不能 return**(2026-09-26 用户实测"切换监控还是显示之前那个"的根因):
         * 原来这句 return 会把同一轮里排队的"打开监控屏/切镜头"请求一起吃掉,而门口机
         * 会不停重发 INVITE(每次 start/re-arm 都会置 s_req_sdp_on)⇒ 切门禁的请求被
         * 无限延后,屏上一直停在上一台。该防的只是"同源时别乱动会话"(见下面 lens
         * 分支的 same 判定),而不是把请求丢掉。 */
    }
    if (s_req_open) {
        s_req_open = 0;
        printf("[monitor] 远程请求:打开监控屏\n");
        ic_ui_switch(IC_WIN_MONITOR);
    }
    if (s_req_file) {
        s_req_file = 0;
        printf("[monitor] 远程请求:文件回放 %s\n", s_req_path);
        ic_monitor_play_file(s_req_path, s_req_fps);
    }
    int lens = s_req_lens;
    if (lens >= 0) {
        s_req_lens = -1;
        if (lens < cam_total()) {
            /* 同源(同一门禁)且会话在跑 ⇒ 才跳过重启,避免 remote_stop→ic_vdec_close
             * 把刚打开的硬解关掉(实测 open→close 反复、屏黑)。切到**别的**门禁必须放行。 */
            char want[IC_CAM_NUM_LEN] = "", cur[IC_CAM_NUM_LEN] = "";
            cur_door_num_by(lens, want, sizeof want);
            cur_door_num(cur, sizeof cur);
            const char * peer = ic_sdp_client_peer_num();
            int same = (lens == g_lens) && peer[0] && want[0] && strcmp(peer, want) == 0;
            printf("[monitor] 远程请求:切镜头 %d(->%s, 会话对端=%s)%s\n",
                   lens, want[0] ? want : "?", peer[0] ? peer : "-",
                   same ? " [同源,跳过重启]" : " [需切换]");
            g_lens = lens;
            if (!same) refresh_source();
        }
    }
}

/* 诊断:异步请求文件回放(HTTP 线程安全) */
void ic_monitor_request_file(const char * path, int fps)
{
    if (!path || !*path) return;
    snprintf(s_req_path, sizeof(s_req_path), "%s", path);
    s_req_fps = fps;
    s_req_file = 1;
}

void ic_monitor_set_hw(int on)
{
    s_hw_h264_disabled = on ? 0 : 1;
    printf("[monitor] H264/H265 硬件解码 %s\n", on ? "已启用(风险:本 BSP 可能崩内核)" : "已禁用");
}

void ic_monitor_set_vdec_pref(int out_kind, int use_sc)
{
    s_fpref_out = out_kind;
    s_fpref_sc  = use_sc;
}

/* 供 Web 调用:open>0 打开监控屏;lens>=0 切镜头(都异步生效) */
void ic_monitor_request(int open, int lens)
{
    if (open > 0) s_req_open = 1;
    if (lens >= 0) s_req_lens = lens;
}

/* SDP 现场网监控专用:只切到监控屏 + 激活硬解消费,不切镜头(避免 refresh_source
 * → remote_stop → ic_vdec_close 把硬解关掉)。由 ic_sdp_client 调用。 */
void ic_monitor_sdp_start(void)
{
    s_req_sdp_on = 1;
}

/* 对讲(CALL)用:只开/关 SDP 视频消费,不切监控屏。
 * 开=置 s_sdp_on(视频 feed 放行);关=清标志(会话 stop 的 ic_monitor_sdp_stop 也会清)。 */
void ic_monitor_sdp_set_active(int on)
{
    s_sdp_on = on ? 1 : 0;
}

/* 对讲屏轮询 SDP 视频(UI 线程):会话激活且有解码缓冲时拉一帧,返回 32bpp 显示缓冲;
 * 否则返回 NULL(调用方回落本地预览)。monitor 屏自己的定时器不走这里(直接 pull)。 */
unsigned char * ic_monitor_sdp_poll(void)
{
    if (!s_sdp_on) return NULL;
    if (ic_vdec_is_open()) {
        /* ★只读(2026-09-28):取帧/软转已由专属取帧线程(H.264/H265)或 feed_get
         * (MJPEG 单张模式)做完进 s_buf,这里再 pull 会和它们互相抢帧、同帧软转两遍。
         * ★新鲜度:只认 1.5s 内被更新过的 s_buf —— 解码器在会话结束后**不会关**
         * (ic_monitor_sdp_stop 只清标志),旧会话的末帧一直留在 s_buf;不判新鲜会把
         * 音频对讲显示成一张冻住的旧门口机画面(应回落本地预览)。 */
        if (ic_vdec_buf_fresh(1500))
            return ic_vdec_buf();
    }
    if (s_jbuf && s_disp_req == DISP_JPEG)
        return s_jbuf;                     /* JPEG 软解缓冲 */
    return NULL;
}

/* SDP 会话结束:清激活标志,回本地预览。不主动关屏(由 UI 决定)。 */
void ic_monitor_sdp_stop(void)
{
    s_sdp_on = 0;
    g_active = 0;
    if (g_timer) lv_timer_pause(g_timer);
    mon_set_src(NULL);
}

/* Web 投屏用:门禁/远端视频此刻在**屏上**的落点(与 LVGL 图源同一矩形)。
 * return 1 = 有正在上屏的门禁画面,矩形经参数带出;0 = 没有。
 *
 * 为什么判据不绑解码方式:2026-09-26 以前只认"硬件 VDEC 直写 GUI"那条路
 * (ic_vdec_gui_rect),而门禁 JPEG 帧现在默认走**软解**(硬解会打满内存/panic),
 * 于是 Web 投屏的"复用原始帧"失效、退回整屏 VENC 编码 —— 浏览器那边表现为
 * /api/frame 卡死 25s 超时。这里改成按"会话在跑 + 有缓存帧"判,两条解码路都成立。 */
int ic_monitor_video_rect(int * x, int * y, int * w, int * h)
{
    /* 判据 = **最近 5 秒收到过门禁帧**(不看 s_sdp_on/g_active/g_dsc.data 这些 UI 状态标志)。
     * 为什么不用状态标志:真机踩过 —— 门禁画面明明在屏上、帧也在流,但这些标志在不同
     * 解码路径/切屏时序下不一定同步,于是 Web 侧判定"没有视频窗",退回**整屏 VENC 编码**,
     * 把 /api/snap、/api/frame 拖到 20s 超时(用户看到的"点预览就卡死")。
     * "有新鲜帧"是唯一在任何路径下都成立、且直接对应"这一帧能不能复用"的判据。 */
    long long now = mon_ms();
    if (s_lastjpg_len <= 0 || s_lastjpg_ms == 0) return 0;
    if (now - s_lastjpg_ms > 5000) return 0;   /* 帧要新鲜 */
    /* ★还要"门口机视频此刻真的在显示的那一屏上"。只判"会话在跑 + 帧在进"不够 ——
     * 用户实测:屏已经回主页/待机,投屏(/api/frame)和截屏(/api/snap)里却冒出监控画面,
     * 看起来就像"投屏接口和监控接口合并了"。权威判据是 UI 当前屏:监控页或对讲屏。 */
    {
        ic_win_id_t cur = ic_ui_active();
        if (cur != IC_WIN_MONITOR && cur != IC_WIN_TALK) return 0;
    }
    /* ★光"有新鲜帧"不够,还要"视频窗此刻真的在屏上",否则会出两个错:
     *   ① /api/snap(Web 截屏)被换成门口机画面 —— 用户实测:设备已经回到桌面,
     *      网页点截图出来的还是监控画面,看不到真实屏面;
     *   ② /api/frame 的 mode4 会把门口机帧贴到一个屏上并不存在的视频窗位置。
     * 判据取并集(任一成立即视为在屏上):硬解直写 GUI 层的落点 / 软解与对讲屏的激活位。 */
    {
        int gx, gy, gw, gh;
        if (ic_vdec_gui_rect(&gx, &gy, &gw, &gh)) {
            if (x) *x = gx; if (y) *y = gy; if (w) *w = gw; if (h) *h = gh;
            return 1;
        }
        if (g_active && (s_sdp_on || g_remote || g_filemode)) {
            if (x) *x = MON_X;                    /* 与 build_monitor 里 g_img 的 pos 一致 */
            if (y) *y = MON_Y;
            if (w) *w = MON_W;
            if (h) *h = MON_H;
            return 1;
        }
    }
    return 0;
}

/* ------------------------------------------------------- Web 诊断 */

/* 供 /api/monitor:当前镜头/源/取流与解码状态一行文本 */
int ic_monitor_stat(char * out, int cap)
{
    if (!out || cap <= 0) return 0;
    char num[IC_CAM_NUM_LEN] = "";
    cur_door_num(num, sizeof(num));
    char rs[256], ds[256], ms[256], as[1024], ss[192], hs[256];
    ic_rtspc_stat(rs, sizeof(rs));
    ic_vdec_stat(ds, sizeof(ds));
    ic_mjpeg_stat(ms, sizeof(ms));
    ic_addr_stat(as, sizeof(as));
    ic_sdp_client_status(ss, sizeof(ss));   /* 含 stream=JPG|H264:Web 页面直接读这一行 */
    ic_monitor_h264_stat(hs, sizeof(hs));   /* H.264 队列/喂送:诊断"包在收、屏不动" */
    /* ★1.0.96 遥测:硬解长跑内存曲线。判据:/api/monitor 里 mem 行 MemFree 单调下行到
     * 归零 = ION/DMA 泄漏→OOM 线;内存平稳却突发失联 = 第二层内核崩溃线。不用再 telnet。 */
    long mfree = -1, mavail = -1;
    FILE * mf = fopen("/proc/meminfo", "r");
    if (mf) {
        char l[128];
        while (fgets(l, sizeof l, mf)) {
            if (mfree < 0) sscanf(l, "MemFree: %ld", &mfree);
            if (mavail < 0) sscanf(l, "MemAvailable: %ld", &mavail);
            if (mfree >= 0 && mavail >= 0) break;
        }
        fclose(mf);
    }
    return snprintf(out, (size_t)cap,
        "lens=%d/%d door=%s sdp=%d active=%d filemode=%d jpeg=%dx%d %dms\n"
        "mjpeg: %s\nrtspc: %s\nvdec: %s\nh264q: %s\nsdp: %s\nmem: MemFree=%ldkB MemAvail=%ldkB\n%s",
        g_lens, cam_total(), num[0] ? num : "(none)", ic_sdp_client_running(),
        g_active, g_filemode, s_jdec_w, s_jdec_h, s_jdec_ms, ms, rs, ds, hs, ss,
        mfree, mavail, as);
}