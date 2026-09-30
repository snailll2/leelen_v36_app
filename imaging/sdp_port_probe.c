/* sdp_port_probe.c — 直接复用 app/intercom 的移植代码 ic_sdp.c + ic_aes.c
 * 在设备上跑完整监控流程(设备端 freestanding,无 libc)
 *
 * 目的:验证"移植代码本身"在真机上的行为——
 *   1. ic_aes_selftest / ic_sdp_selftest(真机样本逐字节复现)
 *   2. 对门口机 10.99.15.3 发真实 AES-128-ECB 加密的监视 INVITE
 *   3. 收 ACK + 明文视频(9078)/音频(7078),落 JPEG
 *   4. 发 0x0216 开门解锁,确认门口机 ACK
 *
 * 用法: ./sdp_port_probe <我的号> <对端号> <对端IP> [秒]
 *       ./sdp_port_probe 0006-3001 0006-0001 10.99.15.3 15
 */
#define _GNU_SOURCE

/* ---- 极简 libc stub ---- */
void * memset(void * d, int c, unsigned n){ unsigned char * p=(unsigned char*)d; for(unsigned i=0;i<n;i++) p[i]=(unsigned char)c; return d; }
void * memcpy(void * d, const void * s, unsigned n){ unsigned char * dp=(unsigned char*)d; const unsigned char * sp=(const unsigned char*)s; for(unsigned i=0;i<n;i++) dp[i]=sp[i]; return d; }
int memcmp(const void * a, const void * b, unsigned n){ const unsigned char * x=(const unsigned char*)a, * y=(const unsigned char*)b; for(unsigned i=0;i<n;i++){ if(x[i]!=y[i]) return x[i]-y[i]; } return 0; }
unsigned strlen(const char * s){ unsigned n=0; while(s[n]) n++; return n; }
int strcmp(const char * a, const char * b){ while(*a && *a==*b){ a++; b++; } return (unsigned char)*a - (unsigned char)*b; }
int strncmp(const char * a, const char * b, unsigned n){ for(unsigned i=0;i<n;i++){ if(a[i]!=b[i]) return (unsigned char)a[i]-(unsigned char)b[i]; if(!a[i]) return 0; } return 0; }
char * strstr(const char * h, const char * n){
    if(!*n) return (char*)h;
    for(; *h; h++){
        const char * x=h, * y=n;
        while(*x && *y && *x==*y){ x++; y++; }
        if(!*y) return (char*)h;
    }
    return 0;
}
/* 仅支持 %s %d %i %u %x %02d %08x %c(够 ic_sdp/ic_aes/本探针用)。不处理 %l。 */
typedef __builtin_va_list va_list;
#define va_start(ap, last) __builtin_va_start(ap, last)
#define va_end(ap) __builtin_va_end(ap)
#define va_arg(ap, t) __builtin_va_arg(ap, t)

static void num_str(char * t, int * tn, unsigned long x, int base, int up)
{
    static const char * lo = "0123456789abcdef";
    static const char * hi = "0123456789ABCDEF";
    const char * h = up ? hi : lo;
    do { t[(*tn)++] = h[x % base]; x /= base; } while (x && *tn < 15);
}
static int fmt_write(char * buf, unsigned cap, const char * fmt, va_list ap)
{
    unsigned o = 0;
    for (; *fmt && o + 1 < cap; fmt++) {
        if (*fmt != '%') { buf[o++] = *fmt; continue; }
        fmt++;
        int zpad = 0, w = 0;
        if (*fmt == '#') { fmt++; }
        while (*fmt=='0'){ zpad=1; fmt++; }
        while (*fmt>='0'&&*fmt<='9'){ w=w*10+(*fmt-'0'); fmt++; }
        char m = *fmt;
        long v;
        if (m=='s') {
            const char * s = va_arg(ap, const char *);
            while (*s && o+1<cap) buf[o++] = *s++;
            continue;
        } else if (m=='c') {
            buf[o++] = (char)va_arg(ap, int);
            continue;
        } else if (m=='d' || m=='i') {
            v = va_arg(ap, int);
        } else {
            v = (long)va_arg(ap, unsigned int);
        }
        if (m=='d' || m=='i') {
            char t[16]; int tn=0; long x=v; int neg=0;
            if (x<0){ neg=1; x=-x; }
            num_str(t, &tn, (unsigned long)x, 10, 0);
            if (neg) t[tn++]='-';
            while (tn < w && tn < 15){ t[tn++]='0'; }
            while (tn) buf[o++] = t[--tn];
        } else {   /* x X u */
            char t[16]; int tn=0;
            num_str(t, &tn, (unsigned long)v, (m=='u')?10:16, m=='X');
            while (tn < w && tn < 15){ t[tn++]='0'; }
            while (tn) buf[o++] = t[--tn];
        }
    }
    buf[o]=0;
    return (int)o;
}

static long sc(long n,long a,long b,long c,long d,long e,long f){
    register long r7 asm("r7")=n; register long r0 asm("r0")=a;
    register long r1 asm("r1")=b; register long r2 asm("r2")=c;
    register long r3 asm("r3")=d; register long r4 asm("r4")=e;
    register long r5 asm("r5")=f;
    asm volatile("svc 0" : "+r"(r0) : "r"(r1),"r"(r2),"r"(r3),"r"(r4),"r"(r5),"r"(r7) : "memory");
    return r0;
}
/* armv5 无硬件除法,clang 生成的 __aeabi_uidiv 由这里提供 */
unsigned int __aeabi_uidiv(unsigned int n, unsigned int d){
    unsigned int q=0, r=0;
    for (int i=31;i>=0;i--){
        r=(r<<1)|((n>>i)&1);
        if (r>=d){ r-=d; q|=(1u<<i); }
    }
    return q;
}
unsigned int __aeabi_uidivmod(unsigned int n, unsigned int d, unsigned int * rem){
    unsigned int q=0, r=0;
    for (int i=31;i>=0;i--){
        r=(r<<1)|((n>>i)&1);
        if (r>=d){ r-=d; q|=(1u<<i); }
    }
    if (rem) *rem=r;
    return q;
}
#define SYS_WRITE 4
#define SYS_OPEN 5
#define SYS_CLOSE 6
#define SYS_EXIT 1

static void wstr(const char * s){ sc(SYS_WRITE,1,(long)s,(long)strlen(s),0,0,0); }
int printf(const char * fmt, ...){
    char buf[512];
    va_list ap; va_start(ap, fmt);
    fmt_write(buf, sizeof buf, fmt, ap);
    va_end(ap);
    sc(SYS_WRITE,1,(long)buf,(long)strlen(buf),0,0,0);
    return (int)strlen(buf);
}
int snprintf(char * buf, unsigned cap, const char * fmt, ...){
    va_list ap; va_start(ap, fmt);
    int n = fmt_write(buf, cap, fmt, ap);
    va_end(ap);
    return n;
}

#include "ic_sdp.h"
#include "ic_aes.h"

/* ---- 网络(freestanding syscall,同 sdp_seq.c)---- */
#define SYS_SOCKET 281
#define SYS_BIND 282
#define SYS_SETSOCKOPT 294
#define SYS_SENDTO 290
#define SYS_RECVFROM 292
#define SYS_SELECT 142
struct sockaddr_in { unsigned short family; unsigned short port; unsigned int addr; char zero[8]; };
static unsigned short bs16(unsigned short v){ return (unsigned short)((v>>8)|(v<<8)); }
static unsigned int bs32(unsigned int v){ return ((v&0xff)<<24)|((v&0xff00)<<8)|((v>>8)&0xff00)|((v>>24)&0xff); }
static int udp_socket(void){
    int fd=(int)sc(SYS_SOCKET,2,2,0,0,0,0);
    if(fd>=0){ int on=1; sc(SYS_SETSOCKOPT,fd,1,2,(long)&on,4,0); sc(SYS_SETSOCKOPT,fd,1,6,(long)&on,4,0); }
    return fd;
}
static int udp_bind(int fd,int port){
    struct sockaddr_in sa; memset(&sa,0,sizeof sa); sa.family=2; sa.port=bs16((unsigned short)port);
    return (int)sc(SYS_BIND,fd,(long)&sa,sizeof sa,0,0,0);
}
static int udp_sendto(int fd,unsigned int dst,int port,const unsigned char*buf,int len){
    struct sockaddr_in sa; memset(&sa,0,sizeof sa); sa.family=2; sa.port=bs16((unsigned short)port); sa.addr=bs32(dst);
    return (int)sc(SYS_SENDTO,fd,(long)buf,len,0,(long)&sa,sizeof sa);
}
static unsigned char RXB[2048];
static int wait_recv(int fd,int ms){
    long rf[8]={0}; rf[fd/32]=1L<<(fd%32);
    struct{long a,b;} tv={ ms/1000,(ms%1000)*1000L };
    long s2=sc(SYS_SELECT,fd+1,(long)&rf,0,0,(long)&tv,0);
    if(s2<=0) return 0;
    struct sockaddr_in sa; int alen=sizeof sa; memset(&sa,0,sizeof sa);
    long rr=sc(SYS_RECVFROM,fd,(long)RXB,sizeof RXB,0,(long)&sa,(long)&alen);
    if(rr<=0) return 0;
    return (int)rr;
}
/* 接收缓冲翻大 + 非阻塞不设:单 socket 顺序读即可(每包 2048,门口机突发会挤爆,
 * 这里只统计/存 JPEG,不追求完整视频流) */
static int drain(int fd,int * nbytes){
    int n=0;
    while(1){
        int rr=wait_recv(fd,0);
        if(rr<=0) break;
        n++;
        if(nbytes) *nbytes+=rr;
    }
    return n;
}
static unsigned int aton(const char * s){
    unsigned int r=0, cur=0;
    for(; *s; s++){ if(*s=='.'){ r=(r<<8)|cur; cur=0; } else cur=cur*10+(unsigned)(*s-'0'); }
    return (r<<8)|cur;
}

/* ---- 会话状态 ---- */
static const char SDP_MAIN[] =
    "From=%s?1\nTo=%s\nAudio=PCMA/8000\nAudioPort=7078\n"
    "Video=H264/90000\nVideo=JPEG/90000\nVideoPort=9078\n"
    "Resolution=4,3,0\nGroupId=0\n";
static const char SDP_UNLOCK[] = "From=%s?1\nTo=%s\n";

__attribute__((naked)) void _start(void){
    asm volatile(
        "ldr r0, [sp]\n"
        "add r1, sp, #4\n"
        "b main\n"
    );
}

int main(int argc, char ** argv){
    const char * my  = (argc>1)?argv[1]:"0006-3001";
    const char * peer=(argc>2)?argv[2]:"0006-0001";
    unsigned int tgt = (argc>3)?aton(argv[3]):0;
    int secs = 15; if(argc>4){ const char*p=argv[4]; secs=0; while(*p>='0'&&*p<='9'){ secs=secs*10+(*p-'0'); p++; } if(secs<1) secs=15; }

    printf("[sdp_port_probe] %s -> %s @ ", my, peer);
    /* 打印 tgt 十进制 */
    { unsigned char * p=(unsigned char*)&tgt; printf("%d.%d.%d.%d", p[0],p[1],p[2],p[3]); }
    printf("\n");

    /* 1) 自检:移植代码在真机上的正确性 */
    printf("[1] ic_aes_selftest ...\n");
    int af=ic_aes_selftest();
    printf("[1] ic_sdp_selftest ...\n");
    int sf=ic_sdp_selftest();
    printf("[1] selftest: aes=%s sdp=%s\n", af?"FAIL":"OK", sf?"FAIL":"OK");

    /* 2) 组 INVITE(监视 cmd=0x02 mode=0)+ 解锁包(cmd=0x16 mode=2) */
    char txt[300];
    int tn = snprintf(txt, sizeof txt, SDP_MAIN, my, peer);
    (void)tn;
    unsigned int sid = (unsigned int)1789952189u;   /* 复用真机会话号区间 */
    unsigned int token = 0x5c2f5144u;
    unsigned char inv[512], unl[512];
    int il = ic_sdp_build(sid, token, IC_SDP_CMD_MONITOR, IC_SDP_MODE_INVITE, 0xFFFF,
                          my, peer, txt, inv, sizeof inv);
    char ut[64];
    snprintf(ut, sizeof ut, SDP_UNLOCK, my, peer);
    int ul = ic_sdp_build(sid, token, IC_SDP_CMD_OPEN, IC_SDP_MODE_ACT, 0xFFFF,
                          my, peer, ut, unl, sizeof unl);
    printf("[2] INVITE len=%d UNLOCK len=%d\n", il, ul);
    if (il<=0 || ul<=0){ printf("[2] build FAIL\n"); sc(SYS_EXIT,1,0,0,0,0,0); }

    /* 3) socket:5060 信令 + 7078 音频 + 9078 视频 + 7079 RTCP */
    int f5060=udp_socket();
    sc(SYS_SETSOCKOPT, f5060, 1, 25, (long)"eth0", 5, 0);   /* 绑 eth0,保证源 IP=现场 */
    printf("[3] bind 5060 rc=%d\n", udp_bind(f5060,5060));
    int f9078=udp_socket(); sc(SYS_SETSOCKOPT, f9078,1,25,(long)"eth0",5,0);
    printf("[3] bind 9078 rc=%d\n", udp_bind(f9078,9078));
    int f7078=udp_socket(); sc(SYS_SETSOCKOPT, f7078,1,25,(long)"eth0",5,0);
    printf("[3] bind 7078 rc=%d\n", udp_bind(f7078,7078));
    int f7079=udp_socket(); sc(SYS_SETSOCKOPT, f7079,1,25,(long)"eth0",5,0);
    printf("[3] bind 7079 rc=%d\n", udp_bind(f7079,7079));

    printf("[4] 发监视 INVITE(重发 x6)…\n");
    int ack=0;
    for(int i=0;i<6;i++){
        udp_sendto(f5060, tgt, 5060, inv, il);
        int rr = wait_recv(f5060, 400);
        if(rr>0){
            uint32_t sid2=0; int mode2=-1, cmd2=-1; uint32_t tok2=0;
            char f5[5], t5[5], tx[256];
            if(ic_sdp_parse(RXB,(int)rr,&sid2,&mode2,f5,t5,&cmd2,&tok2,tx,sizeof tx)==0){
                printf("[4] ← ACK mode=%d cmd=%#04x sid=%u token=%08x\n", mode2, cmd2, sid2, tok2);
                printf("[4]   SDP: %s\n", tx);
                ack=1;
            } else {
                printf("[4] ← 收到 %d 字节但解析失败(LRC/magic 校验)\n", rr);
            }
            break;
        }
    }
    printf("[4] INVITE ack=%d\n", ack);

    /* 5) 解锁(会话建立后发一次 0x0216) */
    printf("[5] 发解锁 OPEN(0x0216) x3 …\n");
    for(int i=0;i<3;i++){
        udp_sendto(f5060, tgt, 5060, unl, ul);
        int rr = wait_recv(f5060, 300);
        if(rr>0){
            printf("[5] ← 解锁后收到 %d 字节(信令)\n", rr);
            break;
        }
    }

    /* 6) 收媒体 secs 秒,RTCP RR 每 5s */
    printf("[6] 收媒体 %d 秒(9078 视频/7078 音频)…\n", secs);
    int jpg=0, npkt=0, rtcp_cnt=0;
    long long t0=0;   /* 用包计数近似,不依赖时钟 */
    for(int r=0; r<secs; r++){
        for(int k=0;k<10;k++){
            int n=0;
            n += drain(f9078, &n);
            n += drain(f7078, &n);
            (void)n;
        }
        /* RTCP RR 每轮发一次 */
        static unsigned char rr[28];
        memset(rr,0,sizeof rr);
        rr[0]=0x80; rr[1]=0xc9; rr[2]=0x00; rr[3]=0x07;
        rr[4]=0x12; rr[5]=0x34; rr[6]=0x56; rr[7]=0x78;
        udp_sendto(f7079, tgt, 7079, rr, sizeof rr);
        rtcp_cnt++;
        /* 9078:存 H.264 原始载荷(跳 12B RTP+4B+2B 长度)+ 找 JPEG */
        static unsigned char big[2048];
        static int h264fd = -1;
        if(h264fd < 0) h264fd=(int)sc(SYS_OPEN,(long)"/tmp/door.h264",0x241,0x1A4,0,0,0);
        while(1){
            long rf[8]={0}; rf[f9078/32]=1L<<(f9078%32);
            struct{long a,b;} tv={0,100000};
            long s2=sc(SYS_SELECT,f9078+1,(long)&rf,0,0,(long)&tv,0);
            if(s2<=0) break;
            struct sockaddr_in sa; int alen=sizeof sa; memset(&sa,0,sizeof sa);
            long rr3=sc(SYS_RECVFROM,f9078,(long)big,sizeof big,0,(long)&sa,(long)&alen);
            if(rr3<=0) break;
            if(rr3>18 && h264fd>=0){
                sc(SYS_WRITE,h264fd,(long)(big+18),(long)(rr3-18),0,0,0);
            }
            npkt++;
            int st=-1,en=-1;
            for(int x=0;x+1<rr3;x++){ if(st<0 && big[x]==0xff&&big[x+1]==0xd8) st=x; if(big[x]==0xff&&big[x+1]==0xd9) en=x+2; }
            if(st>=0 && en>st){
                char fn[40]; int fl=0;
                const char * pf="/tmp/door"; while(*pf) fn[fl++]=(char)*pf++;
                fn[fl++]=(char)('0'+jpg);
                const char * ex=".jpg"; while(*ex) fn[fl++]=(char)*ex++;
                fn[fl]=0;
                long of=sc(SYS_OPEN,(long)fn,0x241,0x1A4,0,0,0);
                if(of>=0){ sc(SYS_WRITE,of,(long)(big+st),en-st,0,0,0); sc(SYS_CLOSE,of,0,0,0,0,0);
                           printf("[6] JPEG -> %s len=%d\n", fn, en-st); }
                jpg++;
            }
        }
    }
    printf("[6] media: 有数据秒=%d JPEG=%d RTCP=%d\n", npkt, jpg, rtcp_cnt);
    printf("[sdp_port_probe] done. INVITE_ack=%d\n", ack);
    sc(SYS_EXIT,0,0,0,0,0,0);
    return 0;
}
