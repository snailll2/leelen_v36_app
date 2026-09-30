/* ic_sdp_client.c - 立林现场网监控/对讲/解锁客户端(设备侧 UDP 线程) */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <pthread.h>
#include <sys/socket.h>
#include <sys/select.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/ioctl.h>
#include <net/if.h>
#include "ic_sdp.h"
#include "ic_sdp_client.h"
#include "ic_sdp_server.h"  /* 互斥:start 前停被叫监听;stop 后恢复 */
#include "ic_config.h"      /* 发起者号码:cameras.json 每门禁可配 from */
#include "ic_monitor.h"     /* 视频上屏(ic_monitor_feed_jpeg) */
#include "ic_audio.h"       /* 音频放音(ic_audio_play_pcm) */
#include "ic_talk.h"        /* ic_talk_notify_idle(远端挂断回空闲,现为轮询空实现) */
#include <sys/time.h>

#define IC_SDP_PT_SIGNAL 5060
#define IC_SDP_PT_VIDEO  9078
#define IC_SDP_PT_AUDIO  7078
#define IC_SDP_PT_RTCP   7079
#define IC_SDP_RTCP_INTERVAL 5   /* 秒 */
/* 停流重建阈值(2026-09-26 调保守):
 * 原值 GAP=3s / MIN=5s 时实测形成"自激循环" —— 停 3 秒就发 INVITE,而**每次 INVITE 都会让
 * 门口机重开会话**(pkt 计数归零),重开过程本身又造成下一次空档 ⇒ 每 ~75 秒一次"停流→重发"。
 * A/B 实测(150 秒内 re-arm 次数):keepalive 关 +2、sub=0x0215 +2、sub=0x0214 +6(0x0214 是
 * 挂断,更糟)；即"加保活包"并不能阻止停流,反而是重发节奏太密。这里把阈值放宽:
 * 真·断流仍会在 8 秒后被拉起,但正常的小空档不再触发重开会话。 */
#define IC_SDP_REARM_GAP 3      /* ★改回 Python 版的确切值(2026-09-27):imaging/sdp_vendor_probe.py 的
                                 * 兜底条件是 `now - last_vid > 3 and now - last_inv > 5`,而它实测能连续
                                 * 收 45s/5472 包(6.1MB)。我曾按"门禁每 INVITE 只给一小段、要秒级接力"把
                                 * GAP 压到 2s —— 那是**未经验证的推断**,而且方向可疑:每次 INVITE 都会让
                                 * 门口机重开流(新 IDR),夹得太密(2s)反而把它一直按在"刚开头"的状态里。
                                 * 恢复 3s,与唯一有实测支撑的实现一致。*/
#define IC_SDP_REARM_MIN 5      /* ★同上:Python 的 `now - last_inv > 5` */
/* 同会话原样重发 INVITE 的允许次数。★放大到 20(2026-09-27):Python 版**从不换会话** ——
 * 它兜底用的还是开局那个 `pkt`(同 sid/同 token)。我们原来 3 次就升级成"挂断(HANDUP 0x0214)
 * + 换新 sid",而真机日志里正好看到**门口机回我们一个 mode=0 cmd=0x14(挂断)**,说明这套升级
 * 动作是在把会话往坏里推。保留逃逸路径但把它放到很远(20 次 ≈ 1 分钟以上无媒体才会走到)。 */
#define IC_SDP_REARM_SAME_MAX 20
/* 诊断落盘的**硬上限**(每路)。/tmp 是 tmpfs(=RAM,27MB),无上限写会把设备写哑 —— 见
 * handle_video 里第二路落盘处的注释(真机踩过:tmpfs 撑满 → WiFi skb 分配失败 → 整机失联)。
 * ★8MB → 2MB(2026-09-27 OOM 实证后收紧):本机 47MB 总内存,两路诊断文件各 8MB 就是 16MB
 * tmpfs,足以把 order-1 分配逼到失败、触发 oom-killer 杀 app。诊断只要够看结构/够 ffmpeg
 * 出画面即可,2MB(≈15 秒 720p@25fps 或一整个 GOP)完全够用。 */
#define IC_SDP_DUMP_MAX (2 * 1024 * 1024)

typedef struct {
    volatile int run;            /* 线程退出标志:跨线程写读,必须 volatile */
    volatile int exited;         /* 收流线程已跑完(用于有界 join,见 ic_sdp_client_stop) */
    int   kind;                  /* 0 监视 / 1 对讲 */
    int   codec;                 /* 协商视频编码:1=JPEG 2=H264(0=未知) */
    char  peer_ip[32];
    char  peer_num[16];
    char  my_num[16];
    char  outfile[128];
    uint32_t sid, token;         /* 当前会话 */
    int   got_reply;             /* 门口机是否应答过 */
    long  vpkts, bytes;          /* 收包统计 */
    long  vpkts2;                /* 第二路(源端口 9080)包数:只为诊断它能有多大 */
    long  h264_skipped;          /* H264 等首个关键帧期间丢弃的包数(诊断) */
    int   rearm_cnt;
    FILE * vf;                   /* 视频落盘 */
    FILE * vf2;                  /* 第二路(源端口 9080)另存一份(仅 Annex-B 诊断模式) */
    long  dump_bytes, dump2_bytes;   /* 已落盘字节数:落盘目标在 tmpfs(=RAM),必须封顶 */
    int   vssrc;                 /* 视频 SSRC */
    long long vssrc_ms;          /* 主流 SSRC 最后收包时刻(换绑判据,见 handle_video) */
    int   s5060, v9078, a7078, r7079;
    pthread_t tid;
    pthread_mutex_t lock;
} ic_sdp_client_t;

static ic_sdp_client_t g_c;
static pthread_mutex_t g_init = PTHREAD_MUTEX_INITIALIZER;
/* ★2026-09-26 起默认 H264(发双编码 Video=H264+Video=JPEG + Resolution=4,3,0,
 * 与当年在 Mac 上跑通并拿到 720p25 的 imaging/sdp_vendor_probe.py 逐字节一致)。
 * 依据:①门禁只在 720p 档(4,3,0)才给 H.264,给的是 720p25、比 JPEG 的 640x480@15 更好
 * 且每帧更小;②H.264 硬解现在默认放开(历史崩内核根因已修,真机 soak 4 轮通过);
 * ③万一门禁那一刻仍推 JPEG —— video_feed 按媒体内容(FF D8)自动改判走 JPEG,不会黑屏。
 * 运行期仍可 POST /api/sdp/codec {"codec":1} 退回纯 JPEG。 */
/* ★2026-09-26 实测后**回到 JPEG 默认**(H.264 仍可 POST /api/sdp/codec {"codec":3} 实验):
 * H.264 这条链我们这侧已经全通(交付:Resolution=4,3,0 → 门禁真给 720p H.264,落盘验过
 * SPS/PPS/IDR;解码:真 H.264 文件回放出 52 帧、连跑 4 轮稳;硬解默认已放开),但**门禁
 * 对 H.264 只推一小段**:实测 147~236 包就停、解码器只出 1 帧,而同一时刻它给 JPEG 会
 * 持续推 3000~7000 包。发了 Python 版那套 LISTEN(0x0214/7s)保活也没能拉长(见日志无
 * re-arm、包数冻住 ⇒ 更像是会话线程卡在厂商解码调用里,不是门禁停推)。
 * 所以日常默认走 JPEG(640x480@15fps,稳定),H.264 作为"实验/以后再说"的选项。 */
/* ★2026-09-27 默认改为 H.264(双编码 + Resolution=4,3,0) —— H.264 直播已打通并实测:
 * video 连续增长(≈160 包/s)、codec=H264 真解码(frames=112 首段)。
 * 依据:①原厂 kernel.payload.bin 的字符串实锤就是双行 Video + 4,3,0;②门禁只在 720p 档
 * 给 H.264;③硬解默认已放开(soak 4 轮稳);④万一门禁某刻给 JPEG,内容嗅探会自动改判,不黑屏。
 * 运行期仍可 POST /api/sdp/codec {"codec":1} 退回 JPEG。 */
static int s_codec_mode = IC_SDP_CODEC_H264;
static char s_resolution[16] = "1";            /* INVITE Resolution 档:1=门禁用标准4:2:0采样(硬解可行);
                                                4,3,0=非标准采样0x34/0x17会让 vdec MJPEG 硬解崩 */

void ic_sdp_client_set_resolution(const char * r)
{
    if (r && r[0]) { snprintf(s_resolution, sizeof s_resolution, "%s", r); }
    printf("[sdp] Resolution = %s\n", s_resolution);
}

void ic_sdp_client_set_codec(int codec)
{
    if (codec == IC_SDP_CODEC_JPEG || codec == IC_SDP_CODEC_H264
        || codec == IC_SDP_CODEC_H264_ONLY)
        s_codec_mode = codec;
    else
        s_codec_mode = IC_SDP_CODEC_AUTO;
    printf("[sdp] codec mode = %d (%s)\n", s_codec_mode,
           s_codec_mode == IC_SDP_CODEC_JPEG ? "JPEG" :
           s_codec_mode == IC_SDP_CODEC_H264_ONLY ? "H264-only(单条 INVITE)" : "H264/auto(双条)");
}

/* ⚠️必须 long long:本机是 32 位 ARM,long 只有 32 位 —— 墙钟毫秒(2026 年 ≈1.79e12)
 * 截断后约 50% 概率变**负数** ⇒ `ms - last_rtcp > 5000` 之类判断永远为假 ⇒
 * RTCP RR / re-arm / 状态心跳**全部失效**(真机实证:hb=0、re-arm=0,门口机收不到 RR
 * 便停流 ⇒ 表象"监控跑一会儿就不走")。2026-09-26 修复。 */
static long long time_ms(void)
{
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (long long)tv.tv_sec * 1000LL + tv.tv_usec / 1000LL;
}

/* ---------------- 套接字 ---------------- */
static int udp_bind(int port)
{
    int fd = (int)socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) return -1;
    int on = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &on, sizeof on);
    /* 现场网在 eth0;绑接口确保源 IP=10.99.15.165(不绑会被门口机拒绝/HANDUP) */
    setsockopt(fd, SOL_SOCKET, SO_BINDTODEVICE, "eth0", 5);
    /* 视频突发,加大缓冲 —— 但**不能照抄 Python 的 4MB**(2026-09-27 真机 OOM 实证):
     * 本机总内存只有 47MB,而 Linux 会把 SO_RCVBUF 的值**翻倍**当上限(sk_rcvbuf = 2×val)
     * ⇒ 4MB 意味着这个 socket 最多可囤 8MB 内核内存,且这些 skb 不受任何回收机制管。
     * 真机证据:`dmesg` 里 `leelen_new invoked oom-killer: gfp_mask=…, order=1` +
     * 同一时刻 `free` 仍有 17.5MB 空闲 ⇒ 是**order-1(8KB 连续页)分配失败**引发的 OOM,
     * app 因 oom_score_adj=500 被选为受害者(活了 108s 后被 sig=9 杀死)。
     * Python 版能安全用 4MB 是因为它跑在 Mac 上;这里 1MB(内核计 2MB)已足够:
     * 实测门禁突发约 3.4MB 峰、速率 ~139KB/s,而收流循环每 300ms 排空一次 socket。 */
    if (port == IC_SDP_PT_VIDEO) {
        int sz = 1 << 20;
        setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &sz, sizeof sz);
    }
    struct sockaddr_in a; memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_ANY);
    a.sin_port = htons((uint16_t)port);
    if (bind(fd, (struct sockaddr *)&a, sizeof a) < 0) { close(fd); return -1; }
    /* ★ 必须非阻塞:select 返回后内层排空循环 recv,若 socket 阻塞会在读空后
     * 卡死,回不到 select → 后续 9078 视频永远没人收(实测:ACK 后 video=0) */
    int fl = fcntl(fd, F_GETFL, 0);
    fcntl(fd, F_SETFL, fl | O_NONBLOCK);
    return fd;
}

/* ---------------- 发送 ---------------- */
static void sdp_send_pkt(int fd, const char * ip, int port, const unsigned char * pkt, int len)
{
    struct sockaddr_in a; memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = inet_addr(ip);
    a.sin_port = htons((uint16_t)port);
    sendto(fd, pkt, (size_t)len, 0, (struct sockaddr *)&a, sizeof a);
}

/* 发指定 cmd 的会话包(用当前 sid/token) */
static void sdp_send_cmd(int cmd, int mode, const char * text)
{
    unsigned char pkt[600];
    int role = 0xFFFF;
    int n = ic_sdp_build(g_c.sid, g_c.token, cmd, mode, role,
                         g_c.my_num, g_c.peer_num, text, pkt, sizeof pkt);
    if (n > 0) sdp_send_pkt(g_c.s5060, g_c.peer_ip, IC_SDP_PT_SIGNAL, pkt, n);
}

/* 监视/对讲 INVITE 文本。
 * 默认 JPEG(安全,本 BSP 硬解崩内核):只写 Video=JPEG,门禁屏软解 + Web MJPEG 预览。
 * 显式切到 AUTO/H264 才发 H264+JPEG 双编码(原厂做法,协商落 H264,仅实验用)。 */
static void sdp_make_invite(char * out, int cap, int kind)
{
    (void)kind;
    if (s_codec_mode == IC_SDP_CODEC_JPEG)
        snprintf(out, (size_t)cap, "From=%s?1\nTo=%s\n"
                 "Audio=PCMA/8000\nAudioPort=7078\nVideo=JPEG/90000\n"
                 "VideoPort=9078\nResolution=%s\nGroupId=0\n",
                 g_c.my_num, g_c.peer_num, s_resolution);
    else if (s_codec_mode == IC_SDP_CODEC_H264_ONLY)
        snprintf(out, (size_t)cap, "From=%s?1\nTo=%s\n"
                 "Audio=PCMA/8000\nAudioPort=7078\n"
                 "Video=H264/90000\nVideoPort=9078\n"
                 /* ★H.264 模式用 4,3,0 —— 与当年在 Mac 上跑通并拿到 720p25 H.264 的
                  * Python 版(sdp_vendor_probe.py)逐字节一致。我们原来一律发 Resolution=1
                  * (那是为 MJPEG 硬解安全定的档),门禁只在 720p 档才走 H.264 ⇒ 无论怎么
                  * 请求编码,它都只回 JPEG。这是"Python 能拿到 H.264、app 拿不到"的差异。*/
                 "Resolution=4,3,0\nGroupId=0\n",
                 g_c.my_num, g_c.peer_num, s_resolution);
    else
        snprintf(out, (size_t)cap, "From=%s?1\nTo=%s\n"
                 "Audio=PCMA/8000\nAudioPort=7078\n"
                 "Video=H264/90000\nVideo=JPEG/90000\nVideoPort=9078\n"
                 "Resolution=4,3,0\nGroupId=0\n",   /* 同上:H264 那条路必须 720p 档 */
                 g_c.my_num, g_c.peer_num, s_resolution);
}

/* 主动查询门禁能力清单(HOOK 0x15)—— 2026-09-27:原厂三套 SDP 文本都带**真实 GroupId=%lld**,
 * 而我们一直发 GroupId=0(地址表日志就写着"未配置,对端会丢弃"),怀疑门禁因此对 H.264 回
 * ACKBUSY/短 ACK、只给一小段。这里向门禁问一次能力清单,回包由收包日志完整打印,
 * 里面若带组号就直接填进 INVITE 再试。 */
void ic_sdp_client_hook(void)
{
    char t[256];
    sdp_make_invite(t, sizeof t, g_c.kind);
    printf("[sdp] 发送 HOOK(0x15) 查询能力清单\n");
    sdp_send_cmd(IC_SDP_CMD_HOOK, IC_SDP_MODE_INVITE, t);
}

static void sdp_send_invite(void)
{
    char text[256];
    sdp_make_invite(text, sizeof text, g_c.kind);
    /* 诊断(2026-09-26):把我们**实际发出的 SDP 文本**打出来 —— 用于与 Python 版
     * (imaging/sdp_vendor_probe.py 的 SDP_MAIN/SDP_ACK)逐字节 diff,定位"门禁只给
     * 一小段 H.264"的最后变量(From 标志/Resolution/GroupId 等)。前 2 次 + 每 10 次打。 */
    {
        static int s_n = 0;
        if (s_n++ < 2 || (s_n % 10) == 0) printf("[sdp] TX-INVITE 文本:<<%s>>\n", text);
    }
    sdp_send_cmd(g_c.kind == IC_SDP_KIND_CALL ? IC_SDP_CMD_INVITE : IC_SDP_CMD_MONITOR,
                 IC_SDP_MODE_INVITE, text);
}

/* ============================================================================
 * 每 7 秒的 LISTEN/保活(2026-09-26):原厂客户端用它把监视会话"按住"。
 * 实测:re-arm 的触发条件正是"3 秒没收到视频包",它每次都在 3 秒内触发 ⇒ 停流是门口机
 * 主动收的(不是我们卡);Mac 侧参考实现(imaging/sdp_vendor_probe.py,当年实测连续收
 * 45s/6.1MB)里有 last_ka:每 7 秒发一次 mode=2 报文,注释"首次 LISTEN 在 7s 后(贴近真机
 * 节奏)" —— 我们移植时漏了,所以会话到点被收掉、只能靠 re-arm 事后拉起。
 * 文本复用本会话 INVITE(编码/档位自洽);cmd 默认 0x0216(参考实现 mode2 默认),可切换。
 * ========================================================================== */
/* ★2026-09-26 改回**默认开** + 子头 0x0214(LISTEN),依据是"能跑通的 Python 版":
 * imaging/sdp_vendor_probe.py 的循环里每 7 秒发一次 `mk(2, SDP_ACK文本)`,而它自己的
 * 固件逆向注释写得很清楚 —— 子头 [4..5]=cmd|(mode<<8):0=INVITE→0x0002、
 * 1=MONITOR/应答→0x0110、**2=LISTEN→0x0214**。那次实测能持续推 H.264 45s/5472 包。
 * 我们早先把它当成"0x0214=挂断"于是关掉保活(用 0x0216),这解释了真机现象:
 * 门禁给 H.264 只推一小段(124~236 包)就停,而 JPEG 那条它自己会持续推。
 * 本模块 IC_SDP_MODE_ACT==2 正对应 Python 的 mode 2,故子头用 0x0214。 */
/* ★2026-09-27 再纠正:上面那段是**读错了 Python 的参数默认值**。
 * imaging/sdp_vendor_probe.py 里 `--keepalive` 默认 **False**(`print('[2] (不发保活…)')`),
 * 它自己的 doc 还专门写着"曾用 0x0214=挂断当保活,可能致断流";而它的 SUBTYPE 表
 * {0:0x0002, 1:0x0110, **2:0x0216**} 说明"mode2 默认"其实是 **0x0216(开门解锁)** —— 更不能开
 * (每 7 秒开一次门)。即那次"连续 45s/5472 包"的实测,总共只发了三类包:
 *   ①开局 INVITE(收不到回就重传) ②每 5s RTCP RR ③停流>3s 时**原样重发同一个 INVITE 包**
 * 一个保活包都没有。我们上线的偏偏是它唯一劝退的 0x0214/7s ⇒ 默认关掉。 */
static int s_ka_on  = 0;
static int s_ka_sub = 0x0214;
#define IC_SDP_KA_INTERVAL 7

void ic_sdp_client_set_keepalive(int on, int sub)
{
    if (on >= 0) s_ka_on = on ? 1 : 0;
    if (sub > 0) s_ka_sub = sub;
    printf("[sdp] keepalive: %s sub=0x%04x (间隔 %ds)\n",
           s_ka_on ? "开" : "关", s_ka_sub, IC_SDP_KA_INTERVAL);
}

static void sdp_send_keepalive(void)
{
    char text[512];
    /* ★文本必须是**ACK 形式**(2026-09-26 与 Python 版逐字节对齐的最后一处):
     * imaging/sdp_vendor_probe.py 每 7s 发的是 mk(2, SDP_ACK) ——
     *   From=<my>?<flag> / To=<peer> / Audio=PCMA/8000 / AudioPort=7078 /
     *   Video=H264/90000 / VideoPort=9078 / Resolution=4
     * 而我们原来发的是"会话 INVITE 文本"(双编码 + Resolution=4,3,0 + GroupId)。
     * 真机现象:换成 H.264 后门禁只推 2 个 AU(一个 IDR)就停,re-arm 也拉不回来;
     * 而 Python 版同样这套 RTCP(5s)+LISTEN(7s) 能持续推 45s/5472 包 ⇒ 差异就在这个
     * "持续声明"的文本形式上。按 ACK 形式发,门禁才认这是"还在看这条流"。
     * (dev_flag 用 1 = 室内机,与原厂 SDP_ACK 一致。) */
    snprintf(text, sizeof text,
             "From=%s?1\nTo=%s\nAudio=PCMA/8000\nAudioPort=7078\n"
             "Video=H264/90000\nVideoPort=9078\nResolution=4\n",
             g_c.my_num, g_c.peer_num);
    unsigned char pkt[700];
    int n = ic_sdp_build(g_c.sid, g_c.token, s_ka_sub, IC_SDP_MODE_ACT, 0xFFFF,
                         g_c.my_num, g_c.peer_num, text, pkt, sizeof pkt);
    if (n > 0) sdp_send_pkt(g_c.s5060, g_c.peer_ip, IC_SDP_PT_SIGNAL, pkt, n);
}

static void sdp_send_rtcp(void)
{
    unsigned char rr[32];
    memset(rr, 0, sizeof rr);
    rr[0] = 0x80; rr[1] = 0xC9; rr[2] = 0x00; rr[3] = 0x07;
    rr[4] = 0x12; rr[5] = 0x34; rr[6] = 0x56; rr[7] = 0x78;  /* 报告方(我们)SSRC,仿真机探针 */
    rr[8]  = (unsigned char)((g_c.vssrc >> 24) & 0xff);
    rr[9]  = (unsigned char)((g_c.vssrc >> 16) & 0xff);
    rr[10] = (unsigned char)((g_c.vssrc >> 8) & 0xff);
    rr[11] = (unsigned char)(g_c.vssrc & 0xff);              /* 源(视频)SSRC */
    sdp_send_pkt(g_c.r7079, g_c.peer_ip, IC_SDP_PT_RTCP, rr, sizeof rr);
}

/* ---------------- 5060 应答处理 ---------------- */
/* 从应答 SDP 文本里取协商编码(看第一条 Video= 行):H264 优先,否则 JPEG,找不到返回 0。 */
static int sdp_ack_codec(const char * text)
{
    const char * v = strstr(text, "Video=");
    if (!v) return 0;
    const char * e = strchr(v, '\n');
    int vlen = e ? (int)(e - v) : (int)strlen(v);
    if (vlen >= 10 && strncmp(v + 6, "H264", 4) == 0) return IC_SDP_CODEC_H264;
    if (vlen >= 10 && strncmp(v + 6, "JPEG", 4) == 0) return IC_SDP_CODEC_JPEG;
    return 0;
}

/* 对端挂断(KIND_CALL)收尾:ic_sdp_client_stop() 会 join 收流线程,而 handle_signal
 * 就跑在收流线程里 —— 直接调会等自己 2s 再自 detach,脏。起旁路线程执行收尾。
 * s_hup_worker 防多个 HANDUP 重复起线程;会话 start 时复位。 */
static volatile int s_hup_worker = 0;
static void * remote_hup_thread(void * arg)
{
    (void)arg;
    usleep(50000);            /* 让 handle_signal 返回、收流线程回到 select 再开拆 */
    printf("[sdp] ★ 对端挂断 → 本地收尾(不回发 0x14)\n");
    ic_sdp_client_stop();     /* 同 web /api/sdp/hangup 的收尾:释放端口+恢复被叫监听 */
    ic_talk_notify_idle();
    return NULL;
}

static void handle_signal(const unsigned char * buf, int len)
{
    uint32_t sid = 0, token = 0;
    int mode = -1, cmd = -1;
    char from5[5], to5[5], text[256];
    if (ic_sdp_parse(buf, len, &sid, &mode, from5, to5, &cmd, &token, text, sizeof text) != 0)
        return;
    char peer[16];
    ic_sdp_num5_to_str(from5, peer, sizeof peer);   /* from5 是 5B 号码编码,不是字符串 */
    printf("[sdp] recv mode=%d cmd=%#04x from=%s text=%s\n", mode, cmd, peer, text);
    if (cmd == IC_SDP_CMD_HANDUP && g_c.kind == IC_SDP_KIND_CALL) {
        /* 对端挂断(2026-09-30):此前一律当"应答"处理,对讲被远端挂断后会话永远不死。
         * 只对讲会话响应 —— 监视会话不能碰(0x0214 在监视保活里是子类型,见 s_ka_sub)。 */
        pthread_mutex_lock(&g_c.lock);
        int once = s_hup_worker; s_hup_worker = 1;
        pthread_mutex_unlock(&g_c.lock);
        if (!once) {
            pthread_t t; pthread_attr_t a;
            pthread_attr_init(&a);
            pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);
            if (pthread_create(&t, &a, remote_hup_thread, NULL) != 0) {
                printf("[sdp] warn: 远端挂断收尾线程创建失败,会话等停滞看门狗收\n");
                s_hup_worker = 0;
            }
            pthread_attr_destroy(&a);
        }
        return;
    }
    pthread_mutex_lock(&g_c.lock);
    g_c.got_reply = 1;
    int c = sdp_ack_codec(text);
    if (c && c != g_c.codec) {
        g_c.codec = c;
        printf("[sdp] negotiated codec=%d (%s)\n", c, c == IC_SDP_CODEC_H264 ? "H264" : "JPEG");
    }
    if (token != 0) g_c.token = token;      /* 应答回同一 token */
    pthread_mutex_unlock(&g_c.lock);
}

/* ---------------- 视频 9078 ---------------- */
/* 9078 载荷 = 12B RTP + 4B 头 + 2B 长度 + 媒体数据(JPEG 帧 或 H.264 Annex-B)。
 * ★ 帧边界标志(JPEG 与 H264 通用,从原厂 pcap 实测归纳):
 *   4B 头末字节 byte15 的高位 bit6-7 = 位置: 01=帧首 10=中段 11=帧末 00=单包整帧;
 *   bit4 = 非关键帧(仅 H264:0x40=IDR 关键帧 / 0x50=P 帧;JPEG 只有 0x41/0x81/0xc1)。 */
#define IC_SDP_JREASM_MAX (512 * 1024)
/* 单包整帧(参数集/单包 JPEG)的落点:上限只可能是一个 UDP 载荷(≤ MTU,~1.4KB)。
 * 原来照 IC_SDP_JREASM_MAX 开 512KB,是 BSS 里白占的一块(2026-09-26 省内存)。 */
#define IC_SDP_SINGLE_MAX (8 * 1024)
static unsigned char s_jreasm[IC_SDP_JREASM_MAX];
static int  s_jreasm_len = 0;
static int  s_h264_ready = 0;      /* H264:是否已喂过含 IDR 的 AU(之后才放行 P 帧) */
static int  s_dump_annexb = 0;     /* 落盘格式:1=裸 Annex-B(可直接 ffmpeg)/0=带包边界(诊断用) */

/* 一帧完整媒体交给解码(收流线程)。H264 走硬解(AU 含起始码);JPEG 走软解上屏。
 * sniff_ok=1 才做 JPEG 内容嗅探:中段包(帧中间)起头两字节是任意码流数据,H.264
 * 逐包喂时 1/16M 概率撞上 SOI 会把整个会话**永久**改判成 JPEG(真机长跑会踩)。 */
static void video_feed(const unsigned char * data, int len, int sniff_ok)
{
    if (!data || len < 4) return;
    /* ★以**媒体内容**判编码,不信协商结果(2026-09-26 定性):
     * 真机事实 —— 门禁对 H264-only 请求仍推 JPEG(落盘记录 byte15=0x41、媒体以
     * FF D8 FF E0 开头),而它回的是 **0x11 短 ACK、没有 `Video=` 行**,我们"乐观先按
     * H264、等 ACK 纠正"的逻辑永远得不到纠正 ⇒ 一直拿 JPEG 字节喂 H.264 解码器
     * ⇒ frames=0 / err=0(还害得我把 JPEG 当 NAL 扫出 {0,2,5,29} 这种"不像 H.264"的
     * 假象,以为是封装偏移错了)。内容优先,猜测靠边。
     * ★嗅探收紧到 **FF D8 FF**(SOI+下一 marker 起始):真 JPEG 头必是它(门口机实测
     * FF D8 FF E0),而码流里 FF D8 后恰跟 FF 的概率又低 256 倍;再加 sniff_ok 门。 */
    if (sniff_ok && len >= 200 && data[0] == 0xFF && data[1] == 0xD8 && data[2] == 0xFF) {
        if (g_c.codec != IC_SDP_CODEC_JPEG) {
            printf("[sdp] 媒体实为 JPEG(协商=%d)→ 按 JPEG 解码\n", g_c.codec);
            g_c.codec = IC_SDP_CODEC_JPEG;
        }
        ic_monitor_feed_jpeg(data, len);
        return;
    }
    if (g_c.codec == IC_SDP_CODEC_H264) {
        /* 卫生:未就绪只放行参数集/关键帧 AU(SPS/PPS/IDR),丢弃 P 帧 —— 解码库对
         * "先到 P 帧"的异常流敏感(vendor ChangeLog 承认:异常码流会断言/卡死)。
         * 实测门口机每 GOP 都自带 SPS/PPS/IDR,丢了开头最多等 ~0.4s。 */
        int has_idr = 0, has_ps = 0;
        for (int i = 0; i + 4 < len; ) {
            if (data[i] == 0 && data[i+1] == 0 && data[i+2] == 0 && data[i+3] == 1) {
                int nt = data[i+4] & 0x1f;
                if (nt == 5) has_idr = 1;
                else if (nt == 7 || nt == 8) has_ps = 1;
                i += 5;
            } else if (data[i] == 0 && data[i+1] == 0 && data[i+2] == 1) {
                int nt = data[i+3] & 0x1f;
                if (nt == 5) has_idr = 1;
                else if (nt == 7 || nt == 8) has_ps = 1;
                i += 4;
            } else i++;
        }
        if (!s_h264_ready && !has_idr && !has_ps) return;
        if (has_idr) s_h264_ready = 1;
        ic_monitor_feed_h264(data, len);
    } else {
        ic_monitor_feed_jpeg(data, len);
    }
}

/* 带超时地取 g_c.lock:任何一条路径在锁里卡住(闭源 vdec/音频库调用不返回)都不该把
 * HTTP API 一起拖死。返回 0=已持有,-1=超时(调用方应放弃本次操作,而不是无限等)。
 * 2026-09-23 实机:收流线程持锁卡在 vdec → /api/sdp/hangup 永久等锁 → web 全挂。 */
static int lock_gc(int ms)
{
    for (int waited = 0; waited < ms; waited += 20) {
        if (pthread_mutex_trylock(&g_c.lock) == 0) return 0;
        usleep(20000);
    }
    return -1;
}

/* g_init(会话建/拆互斥)的有界版本。web 线程一律不无界等任何锁:
 * 2026-09-29 真机挂死实证 —— 会话 stop/start 在 g_init 上死锁后,web 线程无界等待,
 * 整站假死(supervisor 只看 web 又误判"app 忙"),只能人工断电。超时返回 -1,调用方降级。 */
static int lock_ginit(int ms)
{
    for (int waited = 0; waited < ms; waited += 20) {
        if (pthread_mutex_trylock(&g_init) == 0) return 0;
        usleep(20000);
    }
    return -1;
}

/* 返回 1 = 是主流(9078)包、已收下;0 = 丢弃(第二路/异常包)。调用方用它决定是否刷新
 * "最后收流时刻"(re-arm 判据)。 */
static int handle_video(const unsigned char * buf, int len, int sport, const char * srcip)
{
    if (len < 18) return 0;
    /* ★ 锁内只做纯数据(统计/SSRC/组帧拷贝);会阻塞的 video_feed()(内部调闭源 vdec,
     * 实测可能不返回)挪到锁外。收流线程卡住只影响这条线程,不再连坐整个 HTTP API。 */
    const unsigned char * feed = NULL;
    int feed_len = 0, feed_sniff = 1;
    static unsigned char s_single[IC_SDP_SINGLE_MAX];

    pthread_mutex_lock(&g_c.lock);
    int ssrc = (buf[8] << 24) | (buf[9] << 16) | (buf[10] << 8) | buf[11];
    /* ★分流判据(2026-09-28 重构):**先源 IP(受邀对端),再 SSRC(可换绑)**。
     * 旧判据"首包 SSRC 绑死 + 同端口不同 SSRC 一律丢"在真机上把门口机**换流续推**的新
     * SSRC 全判成"另一台门口机"丢掉 —— 实测主流冻在 877 包而第二路 550pps 狂涨 32 万包,
     * 屏上自然是"流停了"。而 2026-09-28 落盘实证:第二路与主流前 57KB **字节级相同**
     * (同 SPS/PPS/SEI、同画面)后才错位 ⇒ 那不是另一台门口机,是同一台的另一份流
     * (换 SSRC 续推 / 双推同内容)。真正能挡住另一台门口机的是**源 IP**。
     * SSRC 仍要分流(两份同内容绝不能都喂解码器,会交错成乱码),但改成**可换绑**:
     * 老 SSRC 静默 >2s 即换绑到活跃的那份;两份并存时永远只收绑定的那份。 */
    if (sport == 9080) {
        g_c.vpkts2++;
        pthread_mutex_unlock(&g_c.lock);
        return 0;
    }
    if (srcip && strcmp(srcip, g_c.peer_ip) != 0) {   /* 另一台门口机:源 IP 不是受邀对端 */
        if ((g_c.vpkts2 % 200000) == 0)
            printf("[sdp] 第二路丢弃 %s:%d ssrc=%#x(非受邀对端 %s)\n",
                   srcip, sport, ssrc, g_c.peer_ip);
        g_c.vpkts2++;
        /* ★诊断:另一路也落一份 Annex-B(/tmp/mon2.h264),带上限。
         * 为什么要有上限:落盘目标 /tmp 是 tmpfs(= RAM,上限 27MB)。真机踩过 ——
         * 一条 40 pkt/s 的流写 10 分钟就是 ~30MB,把 tmpfs 撑满会连累 WiFi skb 分配
         * (memory: 整机失联),等于我的诊断功能自己把设备搞哑。宁可不完整也不能失控。 */
        if (s_dump_annexb && g_c.vf2 && len > 18 && g_c.dump2_bytes < IC_SDP_DUMP_MAX) {
            fwrite(buf + 18, 1, (size_t)(len - 18), g_c.vf2);
            g_c.dump2_bytes += len - 18;
            if (g_c.dump2_bytes >= IC_SDP_DUMP_MAX)
                printf("[sdp] 第二路落盘已达上限 %dKB,停止写入(tmpfs 保护)\n",
                       IC_SDP_DUMP_MAX / 1024);
        }
        pthread_mutex_unlock(&g_c.lock);
        return 0;
    }
    long long now = time_ms();
    if (g_c.vssrc == 0) {
        g_c.vssrc = ssrc;
        printf("[sdp] 主流 SSRC 绑定 %#x(源 %s)\n", ssrc, srcip ? srcip : "?");
    } else if (ssrc != g_c.vssrc) {
        /* 同一门口机换了 SSRC:可能是换流续推(re-arm/挂断换会话后常见),也可能是
         * 双推的另一份。判据 = 绑定的那份静默 >2s 才换绑;两份并存时只收绑定的。 */
        if (g_c.vssrc_ms && now - g_c.vssrc_ms > 2000) {
            printf("[sdp] SSRC 换绑 %#x → %#x(原静默 %.1fs,门口机换流续推)\n",
                   g_c.vssrc, ssrc, (now - g_c.vssrc_ms) / 1000.0);
            g_c.vssrc = ssrc;
        } else {
            g_c.vpkts2++;
            if (s_dump_annexb && g_c.vf2 && len > 18 && g_c.dump2_bytes < IC_SDP_DUMP_MAX) {
                fwrite(buf + 18, 1, (size_t)(len - 18), g_c.vf2);
                g_c.dump2_bytes += len - 18;
                if (g_c.dump2_bytes >= IC_SDP_DUMP_MAX)
                    printf("[sdp] 第二路落盘已达上限 %dKB,停止写入(tmpfs 保护)\n",
                           IC_SDP_DUMP_MAX / 1024);
            }
            pthread_mutex_unlock(&g_c.lock);
            return 0;
        }
    }
    g_c.vssrc_ms = now;
    g_c.vpkts++;
    g_c.bytes += len - 18;
    /* ★落盘保留**包边界**(2026-09-26):每条 = 2B 大端长度 + **完整 9078 载荷**。
     * 为什么要动:诊断 H.264 不出帧时发现,按 JPEG 归纳的 `buf+18` 取媒体,拿到的字节
     * 完全不像 H.264(NAL 类型 {0,2,5,29}、"切片"只有 12 字节、全流没有 SPS/PPS;
     * 而原厂抓包 orig_mon.h264 是标准的 {7,8,6,5,1} + 117KB IDR)⇒ 封装头偏移对 H.264
     * 很可能不成立(12B RTP + 4B 头 + 2B 长度 这套是从 JPEG 抓包推出来的)。
     * 写全载荷 + 长度前缀,就能在**本机离线**试 12/16/18/22 各偏移、按 NAL 结构
     * (SPS/PPS/IDR 是否出现、IDR 是否 ~117KB)判定哪个偏移是对的。 */
    if (g_c.vf) {
        if (s_dump_annexb) {
            /* ★Annex-B 直通(2026-09-27):与 Python 版 `hf.write(d[18:])` 逐字节等价 —— 落盘
             * 就是可直接 `ffmpeg -i x.h264` 的裸流。为什么必须有这个模式:我们一直用**原厂
             * 抓包** orig_mon.h264 做"文件回放出 52 帧"的对照,那条流不是我们自己收到的字节;
             * 于是"我们收到的 H.264 到底能不能解"从来没被独立验证过,只能靠猜解码侧。
             * 有了它就能把同一把尺子用在两处:Mac 上 ffmpeg 若能解出画面 ⇒ 收流侧与 Python 等价,
             * 问题纯在 vdec 喂/取/上屏;若解不出 ⇒ 收流侧(偏移/混流/丢包)才是根因。 */
            if (len > 18 && g_c.dump_bytes < IC_SDP_DUMP_MAX) {
                fwrite(buf + 18, 1, (size_t)(len - 18), g_c.vf);
                g_c.dump_bytes += len - 18;
                if (g_c.dump_bytes >= IC_SDP_DUMP_MAX)
                    printf("[sdp] 主流落盘已达上限 %dKB,停止写入(tmpfs 保护)\n",
                           IC_SDP_DUMP_MAX / 1024);
            }
        } else {
            unsigned char lh[2] = { (unsigned char)((len >> 8) & 0xFF), (unsigned char)(len & 0xFF) };
            fwrite(lh, 1, 2, g_c.vf);
            fwrite(buf, 1, (size_t)len, g_c.vf);
        }
    }

    unsigned char b15 = buf[15];
    /* 帧边界:byte15 的 bits6-7 = 位置(01=帧首 10=中段 11=帧末 00=单包整帧),
     * bit4 = 非关键帧。★ (b15>>6)&3 才是 bits6-7;>>5 会错 1 位把中段当单包帧。 */
    int pos = (b15 >> 6) & 0x3;

    if (pos == 0) {                          /* 单包整帧(SPS/PPS/SEI 参数集等) */
        int n = len - 18;
        if (n > (int)sizeof s_single) n = (int)sizeof s_single;
        memcpy(s_single, buf + 18, (size_t)n);
        feed = s_single; feed_len = n;
    } else if (g_c.codec == IC_SDP_CODEC_H264) {
        /* ★H.264 是**字节流**,不需要按帧重组(官方 sample 就是任意 100KB 块直接送解码器)。
         * 原来照 JPEG 那套"按 byte15 拼 AU"在真机上会把整段揉成巨型 AU —— 实测
         * `au=2 bytes=2869394`(单个 AU 远超 512KB 重组上限)⇒ 一到上限就把整段丢掉
         * ⇒ 解码器一帧不出、屏是白的(2026-09-27 用户实测白屏)。改成逐包把媒体字节
         * (buf+18)直接送下去,由解码器自己找 NAL 边界;喂送是同步的(见 ic_monitor 侧注释:
         * 不能过 1 槽邮箱 —— 丢一个 IDR 就再也出不了帧)。 */
        /* ★IDR/SPS 卫生闸(2026-09-27 真机定位):门禁这段 H.264 **常从中间开始**(不带 IDR),
         * 解码器没有参考帧就一帧也解不出(实测 frames=0/1、视频区全黑);而同一个解码器
         * 用**文件**回放(从 SPS/PPS/IDR 开头)能出 52 帧 —— 差别就在"有没有先给关键帧"。
         * 这段判断原先在"按 AU 送"的老分支里,**我改成逐包送时漏掉了**,所以门禁给中间段
         * 时全被喂进去 ⇒ 一帧不出。现在补回:未就绪只放行含 SPS/PPS/IDR 的包,其余丢弃;
         * 见到关键帧后 s_h264_ready=1(会话开始时已复位),后续 P 帧正常喂。 */
        {
            int has_idr = 0, has_ps = 0, k = 0;
            const unsigned char * q = buf + 18; int n = len - 18;
            while (k + 4 < n) {
                if (q[k]==0 && q[k+1]==0 && q[k+2]==0 && q[k+3]==1) {
                    int t = q[k+4] & 0x1f;
                    if (t == 5) has_idr = 1; else if (t == 7 || t == 8) has_ps = 1;
                    k += 5;
                } else if (q[k]==0 && q[k+1]==0 && q[k+2]==1) {
                    int t = q[k+3] & 0x1f;
                    if (t == 5) has_idr = 1; else if (t == 7 || t == 8) has_ps = 1;
                    k += 4;
                } else k++;
            }
            if (!s_h264_ready) {
                /* ★这里**必须显式解锁再返回**(2026-09-27 抓到):原来是裸 `return;`,而它
                 * 处在持有 g_c.lock 的临界区里 ⇒ 一旦会话开头那几包不带 IDR/SPS/PPS(门禁
                 * 从 GOP 中间开推时就是这样),收流线程就在**自己刚拿的锁上**死锁:
                 *   ① 之后一个包不再被喂 → 解码器永远只出开头那 1 帧(实测 frames=1、视频区全黑);
                 *   ② 更糟的是 g_c.lock 被永久占有 → 所有走 lock_gc() 的 HTTP API 超时(503)
                 *      ⇒ "Web 打开就整站卡死"。
                 * 两个现象是同一个 bug。丢包这件事本身没错(半截流喂进去也解不出),错的是丢的方式。 */
                if (!has_idr && !has_ps) {
                    g_c.h264_skipped++;                        /* 诊断:等关键帧期间丢了多少包 */
                    pthread_mutex_unlock(&g_c.lock);
                    return 0;
                }
                s_h264_ready = 1;
                printf("[sdp] H264 就绪(见到 %s)→ 开始喂(此前丢弃 %ld 包)\n",
                       has_idr ? "IDR" : "SPS/PPS", g_c.h264_skipped);
            }
        }
        feed = buf + 18; feed_len = len - 18;
        feed_sniff = (pos != 2);      /* 中段包不做 JPEG 嗅探(见 video_feed 注释) */
    } else {
        if (pos == 1) s_jreasm_len = 0;      /* 帧首:重置重组缓冲 */
        if (s_jreasm_len + (len - 18) > IC_SDP_JREASM_MAX) { s_jreasm_len = 0; }
        else {
            memcpy(s_jreasm + s_jreasm_len, buf + 18, (size_t)(len - 18));
            s_jreasm_len += len - 18;
        }
        if (pos == 3) {                      /* 帧末:完整一帧,喂解码 */
            static int s_fc = 0;
            if ((s_fc++ % 20) == 0) printf("[sdp] frame#%d size=%d codec=%d\n",
                                           s_fc, s_jreasm_len, g_c.codec);
            feed = s_jreasm;
            feed_len = s_jreasm_len;
            s_jreasm_len = 0;
        }
    }
    pthread_mutex_unlock(&g_c.lock);

    if (feed) video_feed(feed, feed_len, feed_sniff);    /* ← 锁外调用 */
    return 1;
}

/* 把对端来的 RTP 音频包(12B RTP + A-law)解码成 PCM 送喇叭。
 * 共享:被 ic_sdp_client(主叫)与 ic_sdp_server(被叫)的收流线程调。 */
int ic_sdp_audio_play_rtp(const unsigned char * buf, int len)
{
    /* RTP PT=8 PCMA(G.711 A-law 8kHz/8bit) → 16bit 线性 PCM → 喇叭。
     * 跳过 12B RTP 头;载荷即 A-law 编码。 */
    if (len < 12 + 1) return -1;
    static short alaw_tab[256];
    static int tab_ready = 0;
    if (!tab_ready) {                       /* A-law → 16bit 线性查表 */
        for (int i = 0; i < 256; i++) {
            int a = i ^ 0x55;
            int t = (a & 0x0f) << 4;
            int seg = (a & 0x70) >> 4;
            switch (seg) {
                case 0: t += 8; break;
                case 1: t += 0x108; break;
                default: t += 0x108; t += (seg - 1) << 7; break;
            }
            alaw_tab[i] = (short)((a & 0x80) ? -t : t);
        }
        tab_ready = 1;
    }
    unsigned char pcm[2048];
    int n = len - 12; if (n > (int)sizeof pcm / 2) n = (int)sizeof pcm / 2;
    for (int i = 0; i < n; i++) {
        short s = alaw_tab[buf[12 + i]];
        pcm[i * 2] = (unsigned char)(s & 0xff);
        pcm[i * 2 + 1] = (unsigned char)((s >> 8) & 0xff);
    }
    int rc = ic_audio_play_pcm(pcm, (unsigned int)(n * 2));
    return rc;
}

static void handle_audio(const unsigned char * buf, int len)
{
    static int s_adiag = 0;
    int rc = ic_sdp_audio_play_rtp(buf, len);
    if ((s_adiag++ % 200) == 0)
        printf("[sdp] audio pkt len=%d -> play rc=%d\n", len, rc);
}

/* G.711 A-law 编码一个 16bit 线性样本(标准算法)。 */
static unsigned char alaw_encode_1(short pcm)
{
    int a = pcm;
    unsigned char mask;
    if (a >= 0) mask = 0xD5; else { mask = 0x55; a = -a - 1; }
    int seg = 0;
    if (a > 0x3F) { seg = 1; a >>= 1; }
    if (a > 0x3F) { seg = 2; a >>= 1; }
    if (a > 0x3F) { seg = 3; a >>= 1; }
    if (a > 0x3F) { seg = 4; a >>= 1; }
    if (a > 0x3F) { seg = 5; a >>= 1; }
    if (a > 0x3F) { seg = 6; a >>= 1; }
    if (a > 0x3F) { seg = 7; a >>= 1; }
    unsigned char code = (unsigned char)(((seg & 7) << 4) | (a & 0x0F));
    return (unsigned char)(code ^ mask);
}

/* 本端 mic PCM → PCMA → RTP(PT=8) 发给对端音频口。
 * seq/ts/ssrc 由调用方维护(会话期内递增)。共享:主叫与被叫都发到对端 7078。 */
void ic_sdp_audio_send_rtp(int fd, const char * ip, int port,
                           uint32_t * seq, uint32_t * ts, uint32_t ssrc,
                           const short * pcm, int nsamples)
{
    if (fd < 0 || !ip || !pcm || nsamples <= 0) return;
    if (nsamples > 1024) nsamples = 1024;
    unsigned char pkt[12 + 1024];
    pkt[0] = 0x80; pkt[1] = 0x08;              /* v2, PT=8 PCMA */
    pkt[2] = (unsigned char)((*seq >> 8) & 0xff);
    pkt[3] = (unsigned char)(*seq & 0xff);
    uint32_t t = *ts;
    pkt[4] = (unsigned char)(t >> 24); pkt[5] = (unsigned char)(t >> 16);
    pkt[6] = (unsigned char)(t >> 8);  pkt[7] = (unsigned char)t;
    pkt[8]  = (unsigned char)(ssrc >> 24); pkt[9]  = (unsigned char)(ssrc >> 16);
    pkt[10] = (unsigned char)(ssrc >> 8);  pkt[11] = (unsigned char)ssrc;
    for (int i = 0; i < nsamples; i++)
        pkt[12 + i] = alaw_encode_1(pcm[i]);
    (*seq)++;
    *ts += (uint32_t)nsamples;                 /* 8kHz 采样率,按样本数递增 */

    struct sockaddr_in a; memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = inet_addr(ip);
    a.sin_port = htons((uint16_t)port);
    sendto(fd, pkt, (size_t)(12 + nsamples), 0, (struct sockaddr *)&a, sizeof a);
}

/* 对讲上行:mic PCM → PCMA → RTP 发给对端(仅 CALL 会话 + 已应答时发包)。
 * ic_audio 多订阅机制注册,与 ic_net_audio 可并存(各自 active 判断)。 */
static uint32_t s_aseq = 0, s_ats = 0, s_assrc = 0;
static void client_mic_cb(unsigned char * pcm, unsigned int len, void * opaque)
{
    (void)opaque;
    pthread_mutex_lock(&g_c.lock);
    int act = (g_c.run && g_c.kind == IC_SDP_KIND_CALL &&
               g_c.got_reply && g_c.a7078 >= 0);
    const char * ip = g_c.peer_ip;
    int fd = g_c.a7078;
    pthread_mutex_unlock(&g_c.lock);
    if (!act || !ip[0]) return;
    ic_sdp_audio_send_rtp(fd, ip, IC_SDP_PT_AUDIO, &s_aseq, &s_ats, s_assrc,
                          (const short *)pcm, (int)len / 2);
}

/* ---------------- 监视会话的音频上行(★2026-09-27 补) ----------------
 * 依据原厂真机抓包(docs/VENDOR_INTERCOM_PROTOCOL.md §5):监视期间
 *     `.3:7078 ↔ .165:7078 110 包 音频 RTP(明文 PCMA)`
 * 是**双向**的,内容是 `d5d5…`(A-law 静音)。而我们的监视会话(kind=MONITOR)一直
 * **一个音频包都不发** —— 只有 CALL 对讲才走上行。这条差异很可能就是"门禁只给一个 GOP
 * 就停"的答案:对门口机来说,"客户端还在看"的证据就是**客户端的音频 RTP 还在流**;
 * 我们沉默,它按"对端走了"收起流(实测每段只有 ~1 个 GOP,而原厂客户端能连续收 2204 包)。
 * 所以监视也发静音 PCMA(20ms/包,160 样本/包,与真机节奏一致)。
 * 默认开;A/B 用 ic_sdp_client_set_audio_uplink(0) 关掉。 */
static int s_mon_audio_up = 1;
static uint32_t s_mseq = 0, s_mts = 0, s_mssrc = 0;

void ic_sdp_client_set_audio_uplink(int on)
{
    s_mon_audio_up = on ? 1 : 0;
    printf("[sdp] 监视音频上行(静音 PCMA): %s\n", s_mon_audio_up ? "开" : "关");
}

/* 发 n 包 20ms 静音。PCM 全 0 经 A-law 编码即 0xD5(真机抓到的静音字节)。 */
static void sdp_send_silence(int n)
{
    short z[160];
    memset(z, 0, sizeof z);
    for (int i = 0; i < n; i++)
        ic_sdp_audio_send_rtp(g_c.a7078, g_c.peer_ip, IC_SDP_PT_AUDIO,
                              &s_mseq, &s_mts, s_mssrc, z, 160);
}

/* ---------------- 主线程 ---------------- */
extern void ic_fault_thread_setup(void);   /* main.c:给本线程配独立信号栈(crash_probe) */

static void * client_thread(void * arg)
{
    ic_fault_thread_setup();                 /* 崩在收流线程也能打 [FAULT] 定位 */
    (void)arg;
    char text[256];
    sdp_make_invite(text, sizeof text, g_c.kind);

    if (g_c.kind == IC_SDP_KIND_CALL) {          /* 对讲:开启 mic 上行 */
        s_aseq = 0; s_ats = 0;
        s_assrc = ((uint32_t)rand() & 0xffff) | 0x40000000u;
        ic_audio_mic_add(client_mic_cb, NULL);
    } else {                                     /* 监视:静音 PCMA 上行(见上方注释) */
        s_mseq = 0; s_mts = 0;
        s_mssrc = ((uint32_t)rand() & 0xffff) | 0x40000000u;
    }

    /* 起会话: 发 INVITE(每 200ms 重传 x5,仿原固件 sdp_send 的 200ms 重传节奏;
     * 只发一次门口机可能不回 → 收不到视频) */
    {
        unsigned char pkt[600];
        int n = ic_sdp_build(g_c.sid, g_c.token,
                             g_c.kind == IC_SDP_KIND_CALL ? IC_SDP_CMD_INVITE : IC_SDP_CMD_MONITOR,
                             IC_SDP_MODE_INVITE, 0xFFFF, g_c.my_num, g_c.peer_num,
                             text, pkt, sizeof pkt);
        if (n > 0) {
            for (int i = 0; i < 5; i++) {
                sdp_send_pkt(g_c.s5060, g_c.peer_ip, IC_SDP_PT_SIGNAL, pkt, n);
                printf("[sdp] INVITE(%d)#%d -> %s\n", g_c.kind, i + 1, g_c.peer_ip);
                usleep(200000);
            }
        }
    }

    int fds[4] = { g_c.s5060, g_c.v9078, g_c.a7078, g_c.r7079 };
    long long last_rtcp = 0, last_vid = 0, last_inv = 0, last_report = 0, last_ka = 0;
    int s_same_miss = 0;            /* 同会话重发 INVITE 已连续失败次数(见 re-arm 处注释) */
    long long t0 = 0, last_tx_audio = 0;   /* 监视静音上行的发送基准 */

    /* 会话刚起就发一次 RTCP(RR),避免门口机等接收者报告才推流 */
    sdp_send_rtcp();

    while (g_c.run) {
        fd_set rs; FD_ZERO(&rs);
        int maxfd = -1;
        for (int i = 0; i < 4; i++) { FD_SET(fds[i], &rs); if (fds[i] > maxfd) maxfd = fds[i]; }
        struct timeval tv = { 0, 300000 };
        int sr = select(maxfd + 1, &rs, NULL, NULL, &tv);


        if (sr > 0) {
            for (int i = 0; i < 4; i++) {
                if (!FD_ISSET(fds[i], &rs)) continue;
                for (;;) {                      /* 排空就绪 socket,避免突发丢包 */
                    unsigned char buf[2048];
                    struct sockaddr_in frm; socklen_t fl = sizeof frm;
                    memset(&frm, 0, sizeof frm);
                    /* ★recvfrom 而非 recv:要用**源端口**认主流(见 handle_video 注释)。
                     * Python 版收帧用 65536,我们 2048 已远大于以太网 UDP 上限(~1472),
                     * 不会被截断。 */
                    ssize_t n = recvfrom(fds[i], buf, sizeof buf, 0,
                                         (struct sockaddr *)&frm, &fl);
                    if (n <= 0) break;
                    int sport = ntohs(frm.sin_port);
                    if (fds[i] == g_c.s5060) handle_signal(buf, (int)n);
                    else if (fds[i] == g_c.v9078) {
                        /* ★只有**真被采纳**的主流包才刷新 last_vid —— Python 版也是先按端口
                         * 过滤再更新(Python: `if frm[1] != 9078: nv2+=1; continue` 在 last_vid=… 之前)。
                         * 否则 9080 那路在场就能把 re-arm 永远压住,真断流时拉不起来。 */
                        if (handle_video(buf, (int)n, sport, inet_ntoa(frm.sin_addr)))
                            last_vid = time_ms();
                    }
                    else if (fds[i] == g_c.a7078) handle_audio(buf, (int)n);
                    /* r7079(RTCP 对端) 忽略 */
                }
            }
        }

        long long ms = time_ms();
        if (t0 == 0) t0 = ms;
        /* 监视静音上行:按 20ms 节奏补足(select 周期 300ms,故每次最多补 15 包;上限防突发)。
         * 用"按已过时间补发"而不是 sleep,是为了不把一个线程钉在 50Hz 上。 */
        if (s_mon_audio_up && g_c.kind != IC_SDP_KIND_CALL && g_c.got_reply && g_c.a7078 >= 0) {
            if (last_tx_audio == 0) last_tx_audio = ms;
            long long due = (ms - last_tx_audio) / 20;
            if (due > 0) {
                if (due > 15) { due = 15; last_tx_audio = ms - 300; }   /* 落后太多就丢时间,不追 */
                else last_tx_audio += due * 20;
                sdp_send_silence((int)due);
            }
        }
        /* RTCP: 每 5s */
        if (ms - last_rtcp > IC_SDP_RTCP_INTERVAL * 1000) { sdp_send_rtcp(); last_rtcp = ms; }
        /* LISTEN/保活: 每 7s(原厂节奏,见 sdp_send_keepalive 注释) */
        if (s_ka_on && ms - last_ka > IC_SDP_KA_INTERVAL * 1000) { sdp_send_keepalive(); last_ka = ms; }
        /* 断流 >3s 重发 INVITE(门口机会停流,靠这个拉起) */
        if (last_vid && ms - last_vid > IC_SDP_REARM_GAP * 1000 &&
            ms - last_inv > IC_SDP_REARM_MIN * 1000) {
            /* ★2026-09-27 回到 Python 的顺序:先**原样重发同一个 INVITE 包**。
             * imaging/sdp_vendor_probe.py 的兜底就这一句 `s.sendto(pkt, tgt)` —— 用的还是开局那
             * 个 `pkt`(同 sid、同 token、同文本),**不挂断、不换会话**,而它实测能连续收
             * 45s/5472 包。我们之前一上来就 HANDUP+换 sid,等于每次断流都把会话推倒重来:
             * 新会话要重新协商、重新等 IDR,期间又是空档 ⇒ 自激循环,永远只有开头一小段有画面。
             * 现在两级:同会话重发先试 IC_SDP_REARM_SAME_MAX 次(媒体一恢复就清零),
             * 仍拉不回来才落回旧的"挂断 → 新会话"路径(那条路径有独立的真机证据:换会话号
             * 时门禁确实会再给一整段,所以保留为兜底而不是删掉)。 */
            if (s_same_miss < IC_SDP_REARM_SAME_MAX) {
                sdp_send_invite();                       /* 同 sid/同 token 原样重发 */
                s_same_miss++;
                printf("[sdp] re-arm #%d: 同会话重发 INVITE(sid=%u,第 %d/%d 次)\n",
                       g_c.rearm_cnt + 1, (unsigned)g_c.sid, s_same_miss,
                       IC_SDP_REARM_SAME_MAX);
            } else {
                char htext[256];
                sdp_make_invite(htext, sizeof htext, g_c.kind);
                sdp_send_cmd(IC_SDP_CMD_HANDUP, IC_SDP_MODE_ACT, htext);   /* 0x0214 结束旧会话 */
                g_c.sid   = (uint32_t)((unsigned)rand() % 0xffff) + 1;     /* 新会话号 */
                g_c.token = ((uint32_t)rand() << 16) | (uint32_t)rand();
                /* 新会话=门口机会换 SSRC 推一整段新流:解绑 SSRC 立即认新流,
                 * 并回到"等关键帧"状态(新流从 GOP 中间开推时别拿 P 帧喂解码器)。 */
                g_c.vssrc = 0; g_c.vssrc_ms = 0;
                s_h264_ready = 0;
                sdp_send_invite();
                s_same_miss = 0;
                printf("[sdp] re-arm #%d: 同会话试满 %d 次仍无媒体 → 挂断换会话(sid=%u)\n",
                       g_c.rearm_cnt + 1, IC_SDP_REARM_SAME_MAX, (unsigned)g_c.sid);
            }
            last_inv = ms; g_c.rearm_cnt++;
        } else if (last_vid > last_inv) {
            s_same_miss = 0;            /* 媒体已恢复:同会话重发记数清零 */
        }
        /* 状态节流日志 */
        if (ms - last_report > 5000) {
            printf("[sdp] %llds: video %ld pkt %.0f KB (第二路 %ld / 等关键帧丢 %ld), ssrc=%#x, rearm %d\n",
                   (ms - t0) / 1000, g_c.vpkts, (double)g_c.bytes / 1024,
                   g_c.vpkts2, g_c.h264_skipped, g_c.vssrc, g_c.rearm_cnt);
            last_report = ms;
        }
    }
    g_c.exited = 1;                 /* 有界 join 靠它判断线程已退出 */
    return NULL;
}

/* ---- 选 From(发起者)号码 ------------------------------------------------
 * cameras.json 每条门禁可配 "from"=发起者号码:配了用配置,没配用本机码(eng code)。
 * 背景:门口机按系统编码前 4 位隔离媒体,错域回 0x11 短 ACK 不给媒体(2026-09-29 实机);
 * 同域分机号随意(0006-9999 也回 0x10)⇒ 跨域门禁配 from=<对端域>-9999 即可出画。
 * To 始终用真号;显式 my 参数也会被门禁级 from 覆盖(门禁配置优先)。 */
static void sdp_from_adjust(const char * peer, char * my, int mycap)
{
    if (!peer || !my) return;
    char fb[IC_CAM_FROM_LEN];
    if (ic_cfg_cam_from_of(peer, fb, sizeof(fb)) != 0 || !fb[0]) return;
    snprintf(my, (size_t)mycap, "%s", fb);
    printf("[sdp] %s 发起者用配置 from=%s\n", peer, my);
}

/* ---------------- 对外 API ---------------- */
int ic_sdp_client_start(const char * peer_ip, const char * peer_num,
                        const char * my_num, int kind, const char * outfile)
{
    if (!peer_ip || !peer_num || !my_num) return -1;
    /* 发起者:门禁配了 from 用配置,否则用调用方给的本机码 */
    char my_a[16] = "", peer_a[16] = "";
    snprintf(my_a, sizeof my_a, "%s", my_num);
    snprintf(peer_a, sizeof peer_a, "%s", peer_num);
    sdp_from_adjust(peer_a, my_a, sizeof my_a);
    if (lock_ginit(2000) != 0) return -3;    /* 建/拆锁忙:降级返回,绝不挂死调用方(web) */
    if (g_c.tid) { pthread_mutex_unlock(&g_init); return -2; }   /* 已在跑 */
    ic_sdp_server_stop();       /* 端口唯一占用:先停被叫监听 */
    memset(&g_c, 0, sizeof g_c);
    g_c.run = 1;
    g_c.exited = 0;
    g_c.kind = kind;
    /* 乐观编码:JPEG 模式→JPEG;AUTO/H264→先按 H264(ACK 会据实纠正) */
    g_c.codec = (s_codec_mode == IC_SDP_CODEC_JPEG) ? IC_SDP_CODEC_JPEG : IC_SDP_CODEC_H264;
    s_h264_ready = 0;                        /* H264 帧卫生标志随会话复位 */
    s_hup_worker = 0;                        /* 远端挂断收尾标志随会话复位 */
    snprintf(g_c.peer_ip, sizeof g_c.peer_ip, "%s", peer_ip);
    snprintf(g_c.peer_num, sizeof g_c.peer_num, "%s", peer_a);
    snprintf(g_c.my_num, sizeof g_c.my_num, "%s", my_a);
    /* 落盘目标:显式参数优先;否则看**哨兵文件** /tmp/sdp_dump(env IC_SDP_DUMP 亦可)。
     * 为什么要哨兵文件:监控那条路(refresh_source)不接受参数,而重启 app 只为改一个
     * 环境变量代价太大 —— 跑到设备上 `touch /tmp/sdp_dump` 再切一次门禁就能抓包,
     * 抓完 `rm /tmp/sdp_dump` 即恢复不落盘。默认(无哨兵)= 不落盘,避免 tmpfs 吃 RAM。
     * ★/tmp/sdp_annexb 哨兵 = 落**裸 Annex-B** 到 /tmp/mon.h264(可直接 ffmpeg;见 handle_video)。*/
    s_dump_annexb = 0;
    {
        const char * ae = getenv("IC_SDP_DUMP_ANNEXB");
        if ((ae && ae[0]) || access("/tmp/sdp_annexb", F_OK) == 0) s_dump_annexb = 1;
    }
    if (!outfile) {
        const char * env = getenv("IC_SDP_DUMP");
        if (s_dump_annexb) outfile = "/tmp/mon.h264";
        else if (env && env[0]) outfile = env;
        else if (access("/tmp/sdp_dump", F_OK) == 0) outfile = "/tmp/h264cap.bin";
    }
    if (outfile) {
        snprintf(g_c.outfile, sizeof g_c.outfile, "%s", outfile);
        printf("[sdp] 视频落盘 -> %s(%s,诊断用,抓完请删文件)\n", g_c.outfile,
               s_dump_annexb ? "裸 Annex-B" : "保留包边界");
    } else {
        g_c.outfile[0] = 0;
    }
    pthread_mutex_init(&g_c.lock, NULL);

    g_c.s5060 = udp_bind(IC_SDP_PT_SIGNAL);
    g_c.v9078 = udp_bind(IC_SDP_PT_VIDEO);
    g_c.a7078 = udp_bind(IC_SDP_PT_AUDIO);
    g_c.r7079 = udp_bind(IC_SDP_PT_RTCP);
    if (g_c.s5060 < 0 || g_c.v9078 < 0 || g_c.a7078 < 0 || g_c.r7079 < 0) {
        printf("[sdp] bind fail (端口被占?)\n");
        ic_sdp_client_stop();
        pthread_mutex_unlock(&g_init);
        return -3;
    }
    if (g_c.outfile[0]) g_c.vf = fopen(g_c.outfile, "wb");
    if (s_dump_annexb) g_c.vf2 = fopen("/tmp/mon2.h264", "wb");   /* 第二路诊断,见 handle_video */
    g_c.sid = (uint32_t)((unsigned)rand() % 0xffff) + 1;
    g_c.token = ((uint32_t)rand() << 16) | (uint32_t)rand();

    /* 视频消费:
     *   MONITOR → 切监控屏 + 激活(s_req_sdp_on,UI 定时器切屏)
     *   CALL     → 只开 SDP 视频(不切屏,对讲屏轮询 ic_monitor_sdp_poll 显示) */
    if (g_c.kind == IC_SDP_KIND_CALL)
        ic_monitor_sdp_set_active(1);
    else
        ic_monitor_sdp_start();

    if (pthread_create(&g_c.tid, NULL, client_thread, NULL) != 0) {
        printf("[sdp] thread create fail\n");
        ic_sdp_client_stop();
        pthread_mutex_unlock(&g_init);
        return -4;
    }
    pthread_mutex_unlock(&g_init);
    return 0;
}

void ic_sdp_client_unlock(void)
{
    char t[64];
    snprintf(t, sizeof t, "From=%s?1\nTo=%s\n", g_c.my_num, g_c.peer_num);
    if (lock_gc(1500) != 0) { printf("[sdp] warn: unlock 会话锁忙,跳过 0x216\n"); return; }
    if (g_c.run && g_c.got_reply) sdp_send_cmd(IC_SDP_CMD_OPEN, IC_SDP_MODE_ACT, t);
    pthread_mutex_unlock(&g_c.lock);
}

int ic_sdp_client_unlock_num(const char * ip, const char * peer, const char * my)
{
    if (!ip || !peer || !my) return -1;
    /* 发起者:门禁配了 from 用配置(同 ic_sdp_client_start) */
    char my_a[16] = "", peer_a[16] = "";
    snprintf(my_a, sizeof my_a, "%s", my);
    snprintf(peer_a, sizeof peer_a, "%s", peer);
    sdp_from_adjust(peer_a, my_a, sizeof my_a);

    /* 1) 当前会话对端相同且已应答 → 直接解锁 */
    if (lock_gc(1500) != 0) return -1;      /* 会话锁忙:降级失败,不挂死 web */
    if (g_c.run && g_c.tid && g_c.peer_num[0] &&
        strcmp(g_c.peer_num, peer_a) == 0) {
        int ok = g_c.got_reply;
        if (ok) {
            char t[64];
            snprintf(t, sizeof t, "From=%s?1\nTo=%s\n", my_a, peer_a);
            sdp_send_cmd(IC_SDP_CMD_OPEN, IC_SDP_MODE_ACT, t);
        }
        pthread_mutex_unlock(&g_c.lock);
        return ok ? 0 : -1;
    }
    int busy = (g_c.run && g_c.tid);
    pthread_mutex_unlock(&g_c.lock);
    if (busy) return -2;                     /* 在监控别的门禁,不打扰 */

    /* 2) 无会话 → 临时 INVITE→ACK→0x0216→挂断→停止 */
    int rc = ic_sdp_client_start(ip, peer_a, my_a, IC_SDP_KIND_MONITOR, NULL);
    if (rc != 0) return -1;

    /* 等门口机应答(≤1.5s) */
    int got = 0;
    for (int i = 0; i < 15; i++) {
        if (lock_gc(200) == 0) {
            got = g_c.got_reply;
            pthread_mutex_unlock(&g_c.lock);
        }
        if (got) break;
        usleep(100000);
    }
    if (!got) { ic_sdp_client_stop(); return -1; }

    /* 解锁 + 挂断收尾 */
    {
        char t[64];
        snprintf(t, sizeof t, "From=%s?1\nTo=%s\n", my_a, peer_a);
        if (lock_gc(1500) == 0) {
            sdp_send_cmd(IC_SDP_CMD_OPEN, IC_SDP_MODE_ACT, t);
            pthread_mutex_unlock(&g_c.lock);
        } else {
            printf("[sdp] warn: unlock_num 会话锁忙,跳过 0x216\n");
        }
    }
    usleep(150000);
    ic_sdp_client_hangup();
    usleep(100000);
    ic_sdp_client_stop();
    return 0;
}

void ic_sdp_client_hangup(void)
{
    char t[64];
    snprintf(t, sizeof t, "From=%s?1\nTo=%s\n", g_c.my_num, g_c.peer_num);
    if (lock_gc(1000) != 0) {          /* 收流线程若卡在 vdec 持锁,这里 1s 后放弃 */
        printf("[sdp] warn: hangup 未取到会话锁(收流线程忙),跳过 0x14 发送\n");
        return;
    }
    if (g_c.run) sdp_send_cmd(IC_SDP_CMD_HANDUP, IC_SDP_MODE_ACT, t);
    g_c.got_reply = 0;
    pthread_mutex_unlock(&g_c.lock);
}

void ic_sdp_client_stop(void)
{
    if (lock_ginit(5000) != 0) {
        printf("[sdp] warn: stop 5s 未取到 g_init(建/拆死锁?),跳过本次收尾\n");
        return;
    }
    if (!g_c.run && !g_c.tid) { pthread_mutex_unlock(&g_init); return; }
    g_c.run = 0;
    /* 先半关套接字,唤醒可能卡在 select 的收流线程(否则它要等 300ms 周期才看到 run=0) */
    if (g_c.s5060 >= 0) shutdown(g_c.s5060, SHUT_RDWR);
    if (g_c.v9078 >= 0) shutdown(g_c.v9078, SHUT_RDWR);
    if (g_c.a7078 >= 0) shutdown(g_c.a7078, SHUT_RDWR);
    /* 有界 join(最多 2s):收流线程里会调闭源的 vdec 库(ak_vdec_send_stream/end_input),
     * 实测这些调用可能不返回 —— 原来这里是无界 pthread_join,一旦卡住就把调用它的
     * web 线程一起挂死(整台机的 HTTP API 全没响应,实测 /api/sdp/hangup 就是这样)。
     * 所以:超时就 detach(线程资源由内核回收),调用者继续往下走,API 保持可用。 */
    if (g_c.tid) {
        for (int i = 0; i < 20 && !g_c.exited; i++) usleep(100000);
        if (g_c.exited) {
            pthread_join(g_c.tid, NULL);
        } else {
            printf("[sdp] warn: 收流线程 2s 未退出(vdec 平台调用阻塞),detach 后继续\n");
            pthread_detach(g_c.tid);
        }
        g_c.tid = 0;
    }
    ic_audio_mic_del(client_mic_cb);        /* 对讲上行停 */
    ic_monitor_sdp_stop();      /* 关 SDP 监控屏激活(回本地预览) */
    if (g_c.s5060 >= 0) close(g_c.s5060);
    if (g_c.v9078 >= 0) close(g_c.v9078);
    if (g_c.a7078 >= 0) close(g_c.a7078);
    if (g_c.r7079 >= 0) close(g_c.r7079);
    if (g_c.vf) {
        if (lock_gc(1000) == 0) { FILE * f = g_c.vf; g_c.vf = NULL; pthread_mutex_unlock(&g_c.lock); fclose(f); }
        else printf("[sdp] warn: 会话锁忙,跳过落盘文件关闭(句柄随进程回收)\n");
    }
    /* 第二路诊断文件同样收尾:不收尾的话下次会话 fopen("wb") 会把它截断,但旧句柄还占着
     * 一块缓冲 —— 抓到一半的流会混进新会话的流里,判读就废了。 */
    if (g_c.vf2) {
        if (lock_gc(1000) == 0) { FILE * f2 = g_c.vf2; g_c.vf2 = NULL; pthread_mutex_unlock(&g_c.lock); fclose(f2); }
        else printf("[sdp] warn: 会话锁忙,跳过第二路落盘文件关闭\n");
    }
    g_c.s5060 = g_c.v9078 = g_c.a7078 = g_c.r7079 = -1;
    pthread_mutex_unlock(&g_init);
    ic_sdp_server_start();      /* 释放端口后恢复被叫监听(空闲接听) */
}

int ic_sdp_client_status(char * out, int cap)
{
    if (!out || cap <= 0) return -1;
    if (lock_gc(1200) != 0) {        /* 会话锁忙:降级文本,web 永不挂死 */
        snprintf(out, (size_t)cap, "run=-1 kind=-1 codec=0 stream=? peer=? reply=0 "
                 "video=0pkt 0KB rearm=0 (会话锁忙,稍后自动恢复)");
        return -1;
    }
    /* codec 是本模块枚举(1=JPEG 2=H264),这里直接打**名字**,Web 页面照原样显示即可:
     * 用户明确要求页面要说清"是 H264 还是 JPG"(数字在两套枚举里含义相反,极易看错)。 */
    const char * cn = (g_c.codec == IC_SDP_CODEC_H264) ? "H264"
                    : (g_c.codec == IC_SDP_CODEC_JPEG) ? "JPG" : "?";
    snprintf(out, (size_t)cap,
             "run=%d kind=%d codec=%d stream=%s peer=%s reply=%d video=%ldpkt %.0fKB rearm=%d",
             g_c.run, g_c.kind, g_c.codec, cn, g_c.peer_ip, g_c.got_reply,
             g_c.vpkts, (double)g_c.bytes / 1024, g_c.rearm_cnt);
    pthread_mutex_unlock(&g_c.lock);
    return 0;
}

/* 当前会话种类:0 监视 / 1 对讲;未运行返回 -1。
 * 给"离开监控页要不要收会话"用(2026-09-26):监视会话离开就该停,对讲会话不能停。 */
int ic_sdp_client_kind(void)
{
    int k;
    if (lock_gc(1200) != 0) return -1;   /* 锁忙按"无会话"降级 */
    k = (g_c.run && g_c.tid) ? g_c.kind : -1;   /* 与 ic_sdp_client_running 同判据 */
    pthread_mutex_unlock(&g_c.lock);
    return k;
}

/* 当前会话协商到的视频编码:IC_SDP_CODEC_JPEG/H264(0=未知/未运行)。
 * 给监控状态行显示"H264 还是 MJPEG"用(2026-09-29 用户要求);内容嗅探改判后
 * (JPEG 流自动改 g_c.codec=JPEG)这里反映的是**实际解码的编码**。 */
int ic_sdp_client_codec(void)
{
    int c;
    if (lock_gc(1200) != 0) return 0;
    c = (g_c.run && g_c.tid) ? g_c.codec : 0;
    pthread_mutex_unlock(&g_c.lock);
    return c;
}

/* 当前会话实际在对哪台门口机(号码串);未运行返回空串。
 * 给"切门禁要不要重启会话"用 —— 判据必须是**会话真实的对端**,不能是"上次请求过谁":
 * 2026-09-26 真机现象:切换门禁后画面还是上一台。根因是旧判据把"请求过的号码"记下来,
 * 一旦那次的 start 失败(地址解析失败等),running 的仍是对端 A 而记录已是 B ⇒
 * 再请求 B 时被判成"已在跑"直接跳过,于是 UI 显示 B、屏幕上是 A。 */
const char * ic_sdp_client_peer_num(void)
{
    static char buf[16];
    if (lock_gc(1200) != 0) { buf[0] = 0; return buf; }   /* 锁忙按"无会话"降级 */
    int run = (g_c.run && g_c.tid);
    snprintf(buf, sizeof buf, "%s", run ? g_c.peer_num : "");
    pthread_mutex_unlock(&g_c.lock);
    return buf;
}

int ic_sdp_client_running(void)
{
    int r;
    if (lock_gc(1200) != 0) return 0;    /* 锁忙按"无会话"降级 */
    r = g_c.run && g_c.tid;
    pthread_mutex_unlock(&g_c.lock);
    return r;
}

int ic_sdp_client_call_connected(void)
{
    int r;
    if (lock_gc(1200) != 0) return 0;    /* 锁忙按"未接通"降级 */
    r = g_c.run && g_c.got_reply;
    pthread_mutex_unlock(&g_c.lock);
    return r;
}

long ic_sdp_client_pkts(void)
{
    long v;
    if (lock_gc(1200) != 0) return 0;
    v = g_c.vpkts;
    pthread_mutex_unlock(&g_c.lock);
    return v;
}

long ic_sdp_client_bytes(void)
{
    long v;
    if (lock_gc(1200) != 0) return 0;
    v = g_c.bytes;
    pthread_mutex_unlock(&g_c.lock);
    return v;
}
