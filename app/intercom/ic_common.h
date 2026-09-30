/*
 * ic_common.h - 对讲核心公共定义(intercom demo)
 * 对齐原厂 kernel.payload.bin 逆向出的功能面:RTSP H264 / 双工对讲 / 开锁 / 抓拍 / Web 后台
 */
#ifndef _IC_COMMON_H_
#define _IC_COMMON_H_

#include <stdint.h>

/* ---------- 版本 ---------- */
/* 版本串 = 烧录后"是否真的换上新 app"的判据:curl http://设备:8080/api/version
 * 2026-09-25 起改为**每次发布自动递增**(用户要求),由 imaging/gen_version.sh 生成
 * app/intercom/ic_version.h(格式 <主.次.修订>+<YYYYMMDD>-<git 短哈希>)。
 * 发布: bash imaging/release.sh   (升号 → 编译 → 打包;再 flash_usr.sh 烧写)
 * 号源: imaging/VERSION */
#include "ic_version.h"
#ifndef IC_VERSION_STR
#define IC_VERSION_STR   "0.0.0+unknown"     /* 生成头缺失时的兜底 */
#endif

/* ---------- 视频默认参数 ---------- */
#define IC_DEF_WIDTH      1280
#define IC_DEF_HEIGHT     720
#define IC_DEF_FPS        20
#define IC_DEF_GOPLEN     40
#define IC_DEF_KBPS       1024
#define IC_DEF_PROFILE    PROFILE_MAIN
#define IC_VI_MAIN_CHN    0

/* ---------- 音频默认参数 ---------- */
#define IC_DEF_SAMPLE_RATE   8000
#define IC_DEF_SAMPLE_BIT    16
#define IC_DEF_AUDIO_CHN     1

/* ---------- 网络端口 ---------- */
#define IC_RTSP_PORT     554
#define IC_HTTP_PORT     80

/* ---------- 文件路径(对齐真机目录布局) ---------- */
#define IC_PATH_CONFIG    "/usr/config"
#define IC_PATH_MAC       "/usr/config/mac.txt"
#define IC_PATH_FACTORY   "/usr/config/factory_mode.txt"
#define IC_PATH_AUTOSTART "/usr/config/auto_start.sh"
#define IC_PATH_PHOTO     "/usr/photo"
#define IC_PATH_PHOTO_MON "/usr/photo/monitor"
#define IC_PATH_WLAN_CFG  "/usr/wlan_cfg"

/* ---------- Aqara 主题资源根(供 web bg/* 与屏端 LVGL 解码) ----------
 * 主落在 APP 分区(随版本发布,不怕 /data 被清);/data 作回落(手工部署覆盖)。
 * ic_theme_resolve 先找 IC_THEME_DIR,缺失再回落 IC_THEME_DIR_FALLBACK。 */
#define IC_THEME_DIR          "/usr/share/theme_default"
#define IC_THEME_DIR_FALLBACK "/data/theme/theme_default"

/* ---------- 默认 Web 账号 ---------- */
#define IC_DEF_USER       "admin"
#define IC_DEF_PASS       "admin"

/* ---------- 动作类型(与 Web /action/* 对齐) ---------- */
enum ic_action_type {
    IC_ACT_NONE = 0,
    IC_ACT_LOGIN,
    IC_ACT_LOGOUT,
    IC_ACT_UNLOCK,
    IC_ACT_SNAP,
    IC_ACT_SETPASSWORD,
    IC_ACT_REBOOT,
    IC_ACT_FACTORY,
};

/* ---------- 免打扰/振铃(对齐 voice_info.is_mask / SPK_RING_OPEN) ---------- */
#define IC_SPK_RING_OPEN   1   /* 喇叭振铃开启 */
#define IC_SPK_RING_MASK   0   /* 免打扰:屏蔽振铃 */

/* ---------- 帧回调:采集→编码线程产出 ---------- */
struct ic_video_hook {
    /* pdata=H264 或 JPEG 裸流;len;is_iframe 参考;返回 0 继续 */
    int (*on_stream)(void *ctx, unsigned char *pdata, unsigned int len,
                     int is_iframe, unsigned long long ts);
    void *ctx;
};

struct ic_audio_hook {
    /* mic 采到的 PCM */
    int (*on_mic)(void *ctx, unsigned char *pcm, unsigned int len);
    void *ctx;
};

/* 全局运行上下文 */
struct ic_context {
    int    video_w;
    int    video_h;
    int    video_fps;
    char   sensor_cfg[256];      /* isp/sensor 配置文件路径 */

    int    running;

    struct ic_video_hook video_hook;
    struct ic_audio_hook audio_hook;

    /* 免打扰标志(Web/按键控制) */
    int    disturb_mask;

    char   web_user[32];
    char   web_pass[64];
    int    snap_request;         /* 触发一次抓拍 */
    int    unlock_request;       /* 触发一次开锁 */
};

/* 由 ic_main.c 提供 */
extern struct ic_context g_ic;

#endif /* _IC_COMMON_H_ */
