#include "ic_web.h"
#include "ic_config.h"
#include "ic_action.h"
#include "ic_screen.h"
#include "ic_wifi.h"
#include "ic_eth.h"
#include "ic_cards.h"
#include "ic_entity.h"
#include "ic_common.h"          /* IC_VERSION_STR */
#ifdef IC_PLATFORM_AK
#include "../ak37e/vo.h"        /* 硬件视频层:任务3 通路验证钩子 */
#endif
#include "ic_log.h"             /* IC_LOGPATH_CALL/ALARM 记录读取与清空 */
#include "ic_home_layout.h"     /* 首页多屏布局 /api/home_layout */
#include "ic_theme.h"           /* 主题 PNG key → 路径(/bg/* 静态资源路由) */
#include "../ak37e/base.h"
#include <signal.h>              /* SIGPIPE 防护(ic_web_arm_sigpipe) */
#include "ic_capture.h"
#include "ic_monitor.h"
#include "ic_vdec.h"            /* ic_vdec 状态(/api/monitor 诊断) */
#include "ic_addr.h"        /* 监控屏诊断 /api/monitor + 远程抓拍 */
#include "ic_flight.h"         /* 黑匣子飞行记录器 /api/flight */
#include "ic_sdp_client.h"    /* 现场网监控/对讲/解锁 /api/sdp* */
#include "ic_sdp_server.h"    /* 被叫监听:来电/应答 /api/sdp* */
#include "ic_ota.h"           /* 在线更新 /api/update* */
#include "ic_talk.h"          /* ic_talk_request_calling(拨号后切对讲屏) */
#include <sys/wait.h>          /* /api/exec:WEXITSTATUS */
#include "../lv_port_indev.h"  /* 触摸注入 /api/touch */
#include "ic_ui.h"             /* ic_ui_wake_request(/api/act wake|home) */
#include "../lvgl/src/misc/lv_mem.h"   /* lv_mem_free:lodepng 输出须用 LVGL 池释放 */
#include "ic_ui.h"             /* ic_ui_activity():远程预览轮询保活(不锁屏) */

/* 请求缓冲/body 上限(全文件可见;见 ic_web_read_req 的完整读实现注释)。
 * 旧固定 2048 recv 会把大 POST(如 /api/home_layout 布局 JSON)截断。 */
#define IC_WEB_REQ_MAX   52000      /* 请求缓冲:头部 ~2K + body 上限 */
#define IC_WEB_MAX_BODY  48000      /* /api/* POST body 上限(配置恢复 JSON 可到 ~30K) */
static long ic_web_content_length(const char * req, const char * hdr_end);   /* OTA chunk 用(定义在后部) */

/* ---- SIGPIPE 防护 ----
 * 2026-09-11:Web 单线程 + 慢响应(PNG 编码)下,客户端(curl -m)中途断开,
 * send() 打到已关闭 socket → 默认 SIGPIPE 杀死整个进程(无 oops、无 FAULT,
 * 只剩音频 fd 关闭日志)—— 正是"app 跑几分钟后静默消失"的根因。
 * 这里捕获并吞掉(SIGPIPE 只终止不传递),send 层面再加 MSG_NOSIGNAL 双保险。 */
static volatile int s_pipe_flagged = 0;
static void on_sigpipe(int s)
{
    (void)s;
    s_pipe_flagged = 1;
}

void ic_web_arm_sigpipe(void)
{
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_sigpipe;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGPIPE, &sa, NULL);
}

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <unistd.h>
#include <pthread.h>   /* MJPEG 长连接交专属线程 */
#include <fcntl.h>
#include <sys/select.h>
#include <errno.h>

/* ---- 内嵌管理页(单文件 SPA,参照项目 index.html 的精简骨架) ---- */
/* ---- 内嵌管理页(单文件 SPA,由 s1e_web/gen_ic_web_index.py 从 intercom/web/index.html 生成) ---- */
static const char IC_WEB_INDEX[] =
"<!DOCTYPE html>\n"
"<html lang=\"zh-CN\">\n"
"<head>\n"
"  <meta charset=\"UTF-8\">\n"
"  <meta name=\"viewport\" content=\"width=device-width, initial-scale=1.0\">\n"
"  <title>立林 AK3760E 智能对讲机 · Web 控制台</title>\n"
"  <style>\n"
"    :root {\n"
"      --bg-base: #0b0f17;\n"
"      --bg-card: rgba(22, 29, 45, 0.75);\n"
"      --bg-card-hover: rgba(30, 41, 59, 0.85);\n"
"      --border-card: rgba(255, 255, 255, 0.08);\n"
"      --border-accent: rgba(56, 189, 248, 0.4);\n"
"      --text-primary: #f8fafc;\n"
"      --text-secondary: #94a3b8;\n"
"      --text-muted: #64748b;\n"
"      --accent-blue: #0284c7;\n"
"      --accent-cyan: #38bdf8;\n"
"      --accent-green: #22c55e;\n"
"      --accent-amber: #f59e0b;\n"
"      --accent-rose: #f43f5e;\n"
"      --radius-lg: 18px;\n"
"      --radius-md: 12px;\n"
"      --radius-sm: 8px;\n"
"    }\n"
"\n"
"    * { box-sizing: border-box; margin: 0; padding: 0; font-family: -apple-system, BlinkMacSystemFont, \"Segoe UI\", Roboto, Helvetica, Arial, sans-serif; }\n"
"    body { background-color: var(--bg-base); color: var(--text-primary); min-height: 100vh; display: flex; flex-direction: column; background-image: radial-gradient(circle at 10% 20%, rgba(14, 165, 233, 0.08) 0%, transparent 40%), radial-gradient(circle at 90% 80%, rgba(99, 102, 241, 0.08) 0%, transparent 40%); }\n"
"\n"
"    header { display: flex; justify-content: space-between; align-items: center; padding: 18px 32px; border-bottom: 1px solid var(--border-card); background: rgba(11, 15, 23, 0.8); backdrop-filter: blur(12px); position: sticky; top: 0; z-index: 100; }\n"
"    .brand { display: flex; align-items: center; gap: 12px; }\n"
"    .brand-logo { width: 36px; height: 36px; border-radius: 10px; background: linear-gradient(135deg, #0284c7, #38bdf8); display: flex; align-items: center; justify-content: center; font-size: 20px; box-shadow: 0 0 15px rgba(56, 189, 248, 0.4); }\n"
"    .brand h1 { font-size: 18px; font-weight: 600; letter-spacing: -0.5px; }\n"
"    .brand-badge { font-size: 11px; padding: 3px 8px; border-radius: 20px; background: rgba(34, 197, 94, 0.15); color: #4ade80; border: 1px solid rgba(34, 197, 94, 0.3); }\n"
"\n"
"    .nav-tabs { display: flex; gap: 8px; }\n"
"    .tab-btn { background: transparent; border: 1px solid transparent; color: var(--text-secondary); padding: 8px 16px; border-radius: var(--radius-md); font-size: 14px; font-weight: 500; cursor: pointer; transition: all 0.2s; display: flex; align-items: center; gap: 6px; }\n"
"    .tab-btn:hover { color: var(--text-primary); background: rgba(255, 255, 255, 0.04); }\n"
"    .tab-btn.active { background: rgba(56, 189, 248, 0.12); color: var(--accent-cyan); border-color: var(--border-accent); }\n"
"\n"
"    main { flex: 1; max-width: 1280px; width: 100%; margin: 0 auto; padding: 24px; }\n"
"    .tab-content { display: none; }\n"
"    .tab-content.active { display: block; animation: fadeIn 0.3s ease-out; }\n"
"\n"
"    @keyframes fadeIn { from { opacity: 0; transform: translateY(6px); } to { opacity: 1; transform: translateY(0); } }\n"
"\n"
"    /* Dashboard Layout */\n"
"    .grid-2col { display: grid; grid-template-columns: 500px 1fr; gap: 24px; }\n"
"    .screen-card { background: var(--bg-card); border: 1px solid var(--border-card); border-radius: var(--radius-lg); padding: 24px; display: flex; flex-direction: column; align-items: center; backdrop-filter: blur(16px); box-shadow: 0 10px 30px rgba(0, 0, 0, 0.4); }\n"
"    .screen-container { width: 480px; height: 281px; border-radius: 20px; overflow: hidden; position: relative; box-shadow: 0 0 0 4px #1e293b, 0 12px 35px rgba(0,0,0,0.6); background: #000; cursor: crosshair; touch-action: none !important; -webkit-user-select: none !important; user-select: none !important; -webkit-touch-callout: none !important; }\n"
"    canvas#liveScreenCanvas, canvas#dedicatedScreenCanvas { touch-action: none !important; -webkit-user-select: none !important; user-select: none !important; -webkit-touch-callout: none !important; }\n"
"    .screen-footer { margin-top: 16px; display: flex; justify-content: space-between; width: 100%; align-items: center; }\n"
"\n"
"    /* Dedicated Screencast Fullscreen Studio Modal */\n"
"    .screencast-modal-overlay {\n"
"      position: fixed; inset: 0; z-index: 99999;\n"
"      background: rgba(3, 7, 18, 0.88); backdrop-filter: blur(20px);\n"
"      display: none; align-items: center; justify-content: center; flex-direction: column;\n"
"      animation: fadeIn 0.25s ease-out; touch-action: none;\n"
"    }\n"
"    .screencast-modal-overlay.active { display: flex; }\n"
"    .screencast-box {\n"
"      background: #0f172a; border: 1px solid rgba(56, 189, 248, 0.3); border-radius: 24px;\n"
"      padding: 20px; display: flex; flex-direction: column; align-items: center;\n"
"      box-shadow: 0 25px 60px -15px rgba(0, 0, 0, 0.8), 0 0 40px rgba(56, 189, 248, 0.15);\n"
"      max-width: 96vw; max-height: 96vh; position: relative;\n"
"    }\n"
"    .s1e-frame {\n"
"      width: 480px; height: 281px; border-radius: 20px; overflow: hidden; position: relative;\n"
"      box-shadow: inset 0 0 0 2px rgba(255,255,255,0.1), 0 15px 35px rgba(0,0,0,0.8);\n"
"      background: #000; touch-action: none !important; user-select: none;\n"
"    }\n"
"    .touch-ripple {\n"
"      position: absolute; width: 28px; height: 28px; margin-left: -14px; margin-top: -14px;\n"
"      border-radius: 50%; background: radial-gradient(circle, rgba(56,189,248,0.8) 0%, rgba(56,189,248,0.1) 70%);\n"
"      pointer-events: none; border: 2px solid #38bdf8; box-shadow: 0 0 12px #38bdf8;\n"
"      transform: scale(1); animation: ripplePulse 0.5s ease-out forwards;\n"
"    }\n"
"    @keyframes ripplePulse {\n"
"      0% { transform: scale(0.6); opacity: 1; }\n"
"      100% { transform: scale(1.6); opacity: 0; }\n"
"    }\n"
"\n"
"    .control-panel { display: flex; flex-direction: column; gap: 20px; }\n"
"    .glass-card { background: var(--bg-card); border: 1px solid var(--border-card); border-radius: var(--radius-lg); padding: 20px; backdrop-filter: blur(16px); }\n"
"    .card-title { font-size: 16px; font-weight: 600; margin-bottom: 16px; display: flex; align-items: center; justify-content: space-between; }\n"
"\n"
"\n"
"    /* Sys Stats */\n"
"    .stats-grid { display: grid; grid-template-columns: repeat(4, 1fr); gap: 12px; }\n"
"    .stat-box { background: rgba(15, 23, 42, 0.6); border: 1px solid var(--border-card); border-radius: var(--radius-md); padding: 12px; }\n"
"    .stat-label { font-size: 12px; color: var(--text-muted); }\n"
"    .stat-value { font-size: 18px; font-weight: 700; margin-top: 4px; color: var(--accent-cyan); }\n"
"\n"
"    /* Page Templates Configurator */\n"
"    .pages-grid { display: grid; grid-template-columns: repeat(2, 1fr); gap: 20px; }\n"
"    .slot-card { background: var(--bg-card); border: 1px solid var(--border-card); border-radius: var(--radius-lg); padding: 20px; backdrop-filter: blur(16px); position: relative; }\n"
"    .slot-header { display: flex; justify-content: space-between; align-items: center; margin-bottom: 16px; border-bottom: 1px solid rgba(255,255,255,0.06); padding-bottom: 10px; }\n"
"    .slot-badge { font-size: 12px; padding: 3px 8px; border-radius: 6px; background: rgba(56, 189, 248, 0.15); color: var(--accent-cyan); font-weight: 600; }\n"
"    .form-group { margin-bottom: 14px; }\n"
"    .form-label { display: block; font-size: 13px; color: var(--text-secondary); margin-bottom: 6px; }\n"
"    .form-select, .form-input { width: 100%; background: #0f172a; border: 1px solid #334155; color: var(--text-primary); padding: 10px 12px; border-radius: var(--radius-sm); font-size: 14px; outline: none; transition: border 0.2s; }\n"
"    .form-select:focus, .form-input:focus { border-color: var(--accent-cyan); }\n"
"\n"
"    .btn-primary { background: linear-gradient(135deg, #0284c7, #38bdf8); color: white; border: none; padding: 10px 20px; border-radius: var(--radius-md); font-size: 14px; font-weight: 600; cursor: pointer; transition: all 0.2s; display: inline-flex; align-items: center; gap: 8px; box-shadow: 0 4px 12px rgba(2, 132, 199, 0.3); }\n"
"    .btn-primary:hover { opacity: 0.9; transform: translateY(-1px); }\n"
"    .btn-secondary { background: rgba(255, 255, 255, 0.06); color: var(--text-primary); border: 1px solid var(--border-card); padding: 10px 18px; border-radius: var(--radius-md); font-size: 14px; font-weight: 500; cursor: pointer; transition: all 0.2s; }\n"
"    .btn-secondary:hover { background: rgba(255, 255, 255, 0.1); }\n"
"\n"
"    /* Visual Layout Editor Styles */\n"
"    .editor-layout { display: grid; grid-template-columns: 500px 1fr; gap: 24px; }\n"
"    .editor-canvas-wrap { background: var(--bg-card); border: 1px solid var(--border-card); border-radius: var(--radius-lg); padding: 24px; display: flex; flex-direction: column; align-items: center; backdrop-filter: blur(16px); }\n"
"    .editor-canvas { width: 480px; height: 281px; border-radius: 20px; position: relative; overflow: hidden; background: #0b0f17; box-shadow: 0 0 0 4px #1e293b, 0 12px 35px rgba(0,0,0,0.6); user-select: none; -webkit-user-select: none; touch-action: none; background-image: radial-gradient(rgba(255,255,255,0.06) 1px, transparent 1px); background-size: 20px 20px; }\n"
"    \n"
"    .editor-comp { position: absolute; border: 2px dashed rgba(56, 189, 248, 0.6); border-radius: 12px; cursor: move; display: flex; flex-direction: column; justify-content: center; align-items: center; overflow: hidden; background: rgba(30, 41, 59, 0.4); backdrop-filter: blur(8px); transition: box-shadow 0.15s; touch-action: none; user-select: none; -webkit-user-select: none; }\n"
"    .editor-comp:hover { border-color: #38bdf8; box-shadow: 0 0 16px rgba(56, 189, 248, 0.3); }\n"
"    .editor-comp.active { border: 2px solid #38bdf8; background: rgba(14, 165, 233, 0.12); box-shadow: 0 0 20px rgba(56, 189, 248, 0.4); z-index: 10; }\n"
"    .comp-badge { position: absolute; top: 4px; left: 8px; font-size: 10px; background: #0284c7; color: white; padding: 1px 6px; border-radius: 4px; pointer-events: none; font-weight: 600; letter-spacing: 0.5px; z-index: 3; }\n"
"    #prev-clock, #prev-weather { max-width: 100%; max-height: 100%; min-width: 0; min-height: 0; overflow: hidden; box-sizing: border-box; }\n"
"\n"
"    /* Touch-Optimized Resize Handles (Large Invisible Touch Target for Tablets/Phones) */\n"
"    .resize-handle { position: absolute; width: 14px; height: 14px; background: #38bdf8; border: 2px solid #ffffff; border-radius: 4px; display: none; box-shadow: 0 0 8px rgba(56,189,248,0.9); touch-action: none; z-index: 25; }\n"
"    .resize-handle::after { content: ''; position: absolute; top: 50%; left: 50%; transform: translate(-50%, -50%); width: 44px; height: 44px; touch-action: none; }\n"
"    .editor-comp.active .resize-handle { display: block; }\n"
"    .handle-se { right: -7px; bottom: -7px; cursor: se-resize; }\n"
"    .handle-sw { left: -7px; bottom: -7px; cursor: sw-resize; }\n"
"    .handle-ne { right: -7px; top: -7px; cursor: ne-resize; }\n"
"    .handle-nw { left: -7px; top: -7px; cursor: nw-resize; }\n"
"\n"
"    /* Multi-screen grid editor: screen tabs, palette, grid overlay, drop highlight */\n"
"    #screenTabs { display: flex; gap: 6px; flex-wrap: wrap; }\n"
"    .screen-tab { display: inline-flex; align-items: center; gap: 4px; background: rgba(30, 41, 59, 0.7); border: 1px solid #334155; color: var(--text-primary); padding: 6px 14px; border-radius: 999px; font-size: 13px; cursor: pointer; transition: all 0.15s; user-select: none; }\n"
"    .screen-tab:hover { border-color: #38bdf8; }\n"
"    .screen-tab.active { background: #0284c7; border-color: #38bdf8; color: #fff; box-shadow: 0 0 12px rgba(56, 189, 248, 0.4); }\n"
"    .screen-def-star { font-size: 11px; }\n"
"\n"
"    #palette { display: flex; gap: 8px; flex-wrap: wrap; align-items: center; }\n"
"    .palette-item { display: inline-flex; align-items: center; gap: 6px; background: rgba(30, 41, 59, 0.7); border: 1px dashed #38bdf8; color: #e2e8f0; padding: 8px 14px; border-radius: 10px; font-size: 13px; cursor: grab; user-select: none; transition: all 0.15s; }\n"
"    .palette-item:hover { background: rgba(56, 189, 248, 0.15); border-color: #38bdf8; transform: translateY(-1px); }\n"
"\n"
"    #dropHighlight { position: absolute; border: 2px dashed #38bdf8; background: rgba(56, 189, 248, 0.15); border-radius: 10px; pointer-events: none; z-index: 1; display: none; }\n"
"\n"
"    /* Touch D-Pad and Stepper Controller */\n"
"    .dpad-container { display: flex; flex-direction: column; align-items: center; gap: 6px; background: rgba(15, 23, 42, 0.6); padding: 12px; border-radius: 10px; border: 1px solid rgba(255,255,255,0.08); }\n"
"    .dpad-grid { display: grid; grid-template-columns: repeat(3, 48px); grid-template-rows: repeat(3, 38px); gap: 6px; }\n"
"    .dpad-btn { background: rgba(30, 41, 59, 0.9); border: 1px solid rgba(56, 189, 248, 0.35); color: #f8fafc; border-radius: 6px; font-size: 14px; font-weight: 700; display: flex; justify-content: center; align-items: center; cursor: pointer; user-select: none; touch-action: manipulation; transition: all 0.1s; }\n"
"    .dpad-btn:active { background: #0284c7; color: #fff; transform: scale(0.92); box-shadow: 0 0 10px rgba(56, 189, 248, 0.6); }\n"
"    .step-badge { font-size: 11px; padding: 2px 8px; border-radius: 4px; cursor: pointer; border: 1px solid rgba(255,255,255,0.15); user-select: none; }\n"
"    .step-badge.active { background: #0284c7; color: white; border-color: #38bdf8; }\n"
"\n"
"    /* Web Terminal Component */\n"
"    .terminal-container { display: flex; flex-direction: column; height: 640px; background: #0b0f17; border: 1px solid #1e293b; border-radius: var(--radius-lg); overflow: hidden; box-shadow: 0 12px 35px rgba(0,0,0,0.6); }\n"
"    .terminal-header { background: #111827; padding: 12px 18px; display: flex; justify-content: space-between; align-items: center; border-bottom: 1px solid #1f2937; }\n"
"    .terminal-title { display: flex; align-items: center; gap: 10px; font-size: 14px; font-weight: 600; color: #38bdf8; font-family: ui-monospace, SFMono-Regular, Menlo, Monaco, Consolas, monospace; }\n"
"    .terminal-badge { font-size: 11px; padding: 3px 10px; border-radius: 9999px; background: rgba(16, 185, 129, 0.15); color: #34d399; border: 1px solid rgba(16, 185, 129, 0.3); font-weight: 500; }\n"
"    .terminal-quick-bar { background: #0f172a; padding: 10px 16px; display: flex; gap: 8px; flex-wrap: wrap; border-bottom: 1px solid #1e293b; align-items: center; }\n"
"    .terminal-quick-chip { background: rgba(255,255,255,0.06); color: #94a3b8; border: 1px solid #334155; border-radius: 6px; padding: 4px 10px; font-size: 11px; font-family: monospace; cursor: pointer; transition: all 0.15s; user-select: none; }\n"
"    .terminal-quick-chip:hover { background: rgba(56, 189, 248, 0.15); color: #38bdf8; border-color: #38bdf8; transform: translateY(-1px); }\n"
"    .terminal-body { flex: 1; padding: 16px; overflow-y: auto; font-family: ui-monospace, SFMono-Regular, Menlo, Monaco, Consolas, \"Liberation Mono\", \"Courier New\", monospace; font-size: 13px; line-height: 1.5; color: #e2e8f0; white-space: pre-wrap; word-break: break-all; }\n"
"    .terminal-line-cmd { color: #38bdf8; font-weight: 600; margin-top: 10px; margin-bottom: 4px; padding-bottom: 2px; border-bottom: 1px dashed rgba(255,255,255,0.08); }\n"
"    .terminal-line-out { color: #cbd5e1; margin-bottom: 6px; }\n"
"    .terminal-line-err { color: #f87171; margin-bottom: 6px; }\n"
"    .terminal-input-bar { display: flex; align-items: center; padding: 12px 16px; background: #0f172a; border-top: 1px solid #1e293b; gap: 10px; font-family: monospace; }\n"
"    .terminal-prompt { color: #34d399; font-weight: 700; white-space: nowrap; font-size: 13px; }\n"
"    .terminal-input { flex: 1; background: transparent; border: none; outline: none; color: #f8fafc; font-family: inherit; font-size: 13px; }\n"
"\n"
"    /* Toast Notification */\n"
"    #toast {\n"
"      position: fixed; bottom: 28px; right: 28px;\n"
"      min-width: 220px; max-width: 420px;\n"
"      padding: 13px 18px 16px;\n"
"      border-radius: 14px;\n"
"      background: rgba(15, 23, 42, 0.97);\n"
"      border: 1px solid rgba(56,189,248,0.3);\n"
"      color: #f1f5f9; font-size: 14px; line-height: 1.5;\n"
"      z-index: 99999;\n"
"      box-shadow: 0 12px 36px rgba(0,0,0,0.55), 0 0 0 1px rgba(255,255,255,0.06);\n"
"      backdrop-filter: blur(18px);\n"
"      pointer-events: auto;\n"
"      cursor: pointer;\n"
"      opacity: 0;\n"
"      visibility: hidden;\n"
"      transform: translateY(16px) scale(0.97);\n"
"      transition: opacity 0.26s cubic-bezier(0.22, 1, 0.36, 1), transform 0.26s cubic-bezier(0.22, 1, 0.36, 1), visibility 0.26s;\n"
"    }\n"
"    #toast.toast-error {\n"
"      border-color: rgba(244,63,94,0.5);\n"
"      background: rgba(30,10,16,0.97);\n"
"    }\n"
"    #toast.toast-show {\n"
"      opacity: 1 !important;\n"
"      visibility: visible !important;\n"
"      transform: translateY(0) scale(1) !important;\n"
"    }\n"
"    #toast-bar {\n"
"      position: absolute; bottom: 0; left: 0;\n"
"      height: 3px; border-radius: 0 0 14px 14px;\n"
"      background: linear-gradient(90deg,#38bdf8,#2563eb);\n"
"      transition: width 0.08s linear;\n"
"    }\n"
"    #toast.toast-error #toast-bar { background: linear-gradient(90deg,#f43f5e,#e11d48); }\n"
"\n"
"    /* Responsive Mobile & Tablet Styles */\n"
"    @media (max-width: 992px) {\n"
"      header { flex-direction: column; align-items: flex-start; gap: 14px; padding: 14px 16px; }\n"
"      .brand { width: 100%; justify-content: space-between; }\n"
"      .nav-tabs { width: 100%; overflow-x: auto; white-space: nowrap; -webkit-overflow-scrolling: touch; padding-bottom: 6px; }\n"
"      .tab-btn { flex-shrink: 0; padding: 8px 12px; font-size: 13px; }\n"
"      main { padding: 16px 12px; }\n"
"      .grid-2col, .editor-layout { grid-template-columns: 1fr !important; }\n"
"      .screen-card, .editor-canvas-wrap { width: 100% !important; padding: 16px !important; }\n"
"      .screen-container { width: 100% !important; max-width: 440px !important; height: auto !important; aspect-ratio: 1024/600 !important; margin: 0 auto; }\n"
"      .editor-canvas-wrap { overflow-x: auto; align-items: flex-start; }\n"
"      .editor-canvas { width: 480px !important; height: 281px !important; flex: 0 0 480px; }\n"
"      .pages-grid { grid-template-columns: 1fr !important; }\n"
"      .stats-grid { grid-template-columns: repeat(2, 1fr) !important; }\n"
"    }\n"
"\n"
"    @media (max-width: 640px) {\n"
"      .stats-grid { grid-template-columns: 1fr !important; }\n"
"      .brand h1 { font-size: 16px; }\n"
"      .screen-container { max-width: 100% !important; border-radius: 14px; }\n"
"      .screen-footer { flex-direction: column; gap: 10px; align-items: flex-start; }\n"
"      .form-select, .form-input { font-size: 16px !important; }\n"
"      .btn-primary, .btn-secondary { width: 100%; justify-content: center; }\n"
"      .card-title { flex-direction: column; align-items: flex-start; gap: 6px; }\n"
"    }\n"
"\n"
"    /* ── Mobile ≤ 768px: keep every page inside the viewport ──────────────────\n"
"       (2026-09-28 自 Aqara S1E 控制台迁移;390×844 手机视口验证口径)\n"
"       三个把文档撑宽的源头:\n"
"       1) .grid-2col/.editor-layout 内联 500px+1fr —— minmax(0,1fr) 让子项可缩到\n"
"          min-content 以下;\n"
"       2) <select>/input 撑住内在宽度 → 全行被拉宽;max-width:100% 兜住;\n"
"       3) tab 按钮行 nowrap 整行溢出 → 横向可滚。 */\n"
"    @media (max-width: 768px) {\n"
"      header { flex-wrap: wrap; padding: 12px 14px; }\n"
"      .brand { flex-wrap: wrap; }\n"
"      .brand h1 { flex: 1 1 auto; min-width: 0; }\n"
"      .nav-tabs {\n"
"        order: 3; width: 100%; overflow-x: auto; -webkit-overflow-scrolling: touch;\n"
"        scrollbar-width: none; padding-bottom: 6px; white-space: nowrap;\n"
"      }\n"
"      .nav-tabs::-webkit-scrollbar { display: none; }\n"
"      .tab-btn { flex: 0 0 auto; white-space: nowrap; }\n"
"      main { padding: 14px 12px; }\n"
"\n"
"      .grid-2col, .editor-layout, .pages-grid { grid-template-columns: minmax(0, 1fr) !important; }\n"
"      .grid-2col > *, .editor-layout > *, .pages-grid > * { min-width: 0; }\n"
"\n"
"      /* flex/grid 容器自身常是 flex item,默认 min-width:auto 会被一个宽子项\n"
"         (select 的内在宽度)撑开整行 —— 无条件收 0,块元素不受影响。 */\n"
"      .tab-content.active, .tab-content.active > *, .tab-content.active div { min-width: 0; }\n"
"\n"
"      select, .form-select, input, .form-input, textarea { max-width: 100%; }\n"
"      select, .form-select { min-width: 0; }\n"
"\n"
"      /* 按钮随文字宽度(640px 块里的 width:100% 会把双按钮行挤成竖排文字,\n"
"         本规则靠后,同权重 !important 时胜出)。 */\n"
"      .btn-primary, .btn-secondary { width: auto !important; }\n"
"\n"
"      /* 内联 display:flex 的行:让其可换行,按钮文字保持一行。\n"
"       ★必须排除纵向容器([style*=\"flex-direction:column\"]):column + wrap =\n"
"       交叉轴拆列 —— 呼叫记录列表曾被拆成左右两列(2026-09-30 实测)。 */\n"
"      .tab-content.active div[style*=\"display:flex\"]:not([style*=\"flex-direction:column\"]) { flex-wrap: wrap; }\n"
"      .tab-content.active .btn-primary, .tab-content.active .btn-secondary { white-space: nowrap; }\n"
"      .tab-content.active div[style*=\"display:flex\"] > .btn-primary,\n"
"      .tab-content.active div[style*=\"display:flex\"] > .btn-secondary { flex: 0 0 auto; }\n"
"      .terminal-input-bar { flex-wrap: wrap; }\n"
"      .terminal-input-bar .form-input, .terminal-input-bar input { flex: 1 1 150px; min-width: 0; }\n"
"\n"
"      /* 弹层不超出视口 */\n"
"      .screencast-modal-overlay > div, .custom-modal-overlay > div {\n"
"        max-width: calc(100vw - 20px) !important; min-width: 0 !important;\n"
"      }\n"
"\n"
"      /* 投屏弹层头部:标题/提示/缩放选择/退出原挤一行 → 分三行堆叠 */\n"
"      .cast-head { flex-wrap: wrap; align-items: flex-start !important; gap: 10px; }\n"
"      .cast-head-left { flex: 1 1 100%; min-width: 0; }\n"
"      .cast-head-text { min-width: 0; }\n"
"      .cast-head h3 { font-size: 15px !important; white-space: nowrap; overflow: hidden; text-overflow: ellipsis; }\n"
"      .cast-hint { white-space: nowrap; overflow: hidden; text-overflow: ellipsis; }\n"
"      .cast-ctrl { flex: 1 1 100%; }\n"
"      .cast-ctrl .form-select { flex: 1 1 auto; min-width: 0; }\n"
"      .cast-ctrl .btn-secondary { flex: 0 0 auto; }\n"
"\n"
"      /* 网络信息格:手机 2 列(≤420px 1 列),键值都可截断 */\n"
"      .net-info-grid { grid-template-columns: repeat(2, minmax(0, 1fr)) !important; }\n"
"      .net-info-v { overflow-wrap: anywhere; }\n"
"    }\n"
"    @media (max-width: 420px) {\n"
"      .net-info-grid { grid-template-columns: minmax(0, 1fr) !important; }\n"
"    }\n"
"\n"
"    /* 网络 tab 信息格(2026-09-28:WiFi/有线各字段独立成格,不再塞一长串) */\n"
"    .net-info-grid { display: grid; grid-template-columns: repeat(3, minmax(0, 1fr)); gap: 10px; margin-top: 10px; }\n"
"    .net-info-cell {\n"
"      padding: 8px 12px; border-radius: 10px;\n"
"      background: rgba(15, 23, 42, 0.5); border: 1px solid rgba(255, 255, 255, 0.06);\n"
"    }\n"
"    .net-info-k { font-size: 11px; color: #64748b; margin-bottom: 3px; }\n"
"    .net-info-v { font-size: 13px; color: #e2e8f0; font-family: ui-monospace, monospace; }\n"
"\n"
"    /* .card 原是无规则的标记类,唯一的使用者带内联渐变背景,与相邻卡片不成族\n"
"       (圆角/间距/表面/边框全不一致)——给它与 .glass-card 同等待遇。 */\n"
"    .card {\n"
"      padding: 20px; border-radius: var(--radius-lg);\n"
"      background: var(--bg-card); border: 1px solid var(--border-card);\n"
"      backdrop-filter: blur(16px);\n"
"    }\n"
"\n"
"    /* Custom In-Page Modal System */\n"
"    .custom-modal-overlay {\n"
"      position: fixed;\n"
"      inset: 0;\n"
"      background: rgba(0, 0, 0, 0.75);\n"
"      backdrop-filter: blur(8px);\n"
"      -webkit-backdrop-filter: blur(8px);\n"
"      z-index: 100000;\n"
"      display: flex;\n"
"      align-items: center;\n"
"      justify-content: center;\n"
"      padding: 16px;\n"
"      animation: modalFadeIn 0.15s ease-out;\n"
"    }\n"
"    @keyframes modalFadeIn {\n"
"      from { opacity: 0; }\n"
"      to { opacity: 1; }\n"
"    }\n"
"    .custom-modal-box {\n"
"      background: #0f172a;\n"
"      border: 1px solid rgba(255, 255, 255, 0.15);\n"
"      border-radius: 16px;\n"
"      padding: 24px;\n"
"      max-width: 440px;\n"
"      width: 100%;\n"
"      box-shadow: 0 25px 50px -12px rgba(0, 0, 0, 0.8), 0 0 0 1px rgba(255, 255, 255, 0.05);\n"
"      text-align: center;\n"
"      animation: modalScaleUp 0.18s cubic-bezier(0.16, 1, 0.3, 1);\n"
"    }\n"
"    @keyframes modalScaleUp {\n"
"      from { transform: scale(0.92); opacity: 0; }\n"
"      to { transform: scale(1); opacity: 1; }\n"
"    }\n"
"    .custom-modal-icon {\n"
"      font-size: 38px;\n"
"      margin-bottom: 12px;\n"
"      line-height: 1;\n"
"    }\n"
"    .custom-modal-title {\n"
"      font-size: 18px;\n"
"      font-weight: 700;\n"
"      color: #f8fafc;\n"
"      margin-bottom: 10px;\n"
"    }\n"
"    .custom-modal-message {\n"
"      font-size: 13px;\n"
"      color: #94a3b8;\n"
"      line-height: 1.6;\n"
"      margin-bottom: 24px;\n"
"      text-align: left;\n"
"      background: rgba(0, 0, 0, 0.25);\n"
"      padding: 12px 14px;\n"
"      border-radius: 8px;\n"
"      border: 1px solid rgba(255, 255, 255, 0.05);\n"
"    }\n"
"    .custom-modal-actions {\n"
"      display: flex;\n"
"      gap: 12px;\n"
"      justify-content: flex-end;\n"
"    }\n"
"    /* ── bg-image custom dropdown (entity tile art picker) ── */\n"
"    .bgdd-wrap { position: relative; }\n"
"    .bgdd-btn {\n"
"      display: flex; align-items: center; gap: 8px; cursor: pointer;\n"
"      width: 100%; background: #0f172a; border: 1px solid #334155; color: var(--text-primary);\n"
"      padding: 8px 12px; border-radius: var(--radius-sm); font-size: 13px;\n"
"    }\n"
"    .bgdd-btn:hover { border-color: var(--accent-cyan); }\n"
"    .bgdd-btn img { width: 26px; height: 26px; object-fit: cover; border-radius: 4px; background: #0b1220; flex: 0 0 auto; }\n"
"    .bgdd-btn .bgdd-btn-label { flex: 1; overflow: hidden; text-overflow: ellipsis; white-space: nowrap; }\n"
"    .bgdd-list {\n"
"      display: none; position: absolute; left: 0; right: 0; top: 100%; z-index: 400;\n"
"      margin-top: 4px; background: #1e293b; border: 1px solid #334155; border-radius: 10px;\n"
"      box-shadow: 0 10px 28px rgba(0,0,0,0.55); overflow: hidden;\n"
"    }\n"
"    .bgdd-scroll { overflow-y: auto; max-height: 300px; }\n"
"    .bgdd-group {\n"
"      font-size: 11px; color: #64748b; padding: 8px 10px 4px; letter-spacing: .5px;\n"
"      position: sticky; top: 0; background: #1e293b;\n"
"    }\n"
"    .bgdd-row {\n"
"      display: flex; align-items: center; gap: 8px; padding: 6px 10px; cursor: pointer;\n"
"      font-size: 13px; color: #e2e8f0; border-radius: 6px; margin: 0 4px;\n"
"    }\n"
"    .bgdd-row:hover { background: #334155; }\n"
"    .bgdd-row-sel { background: #1d4ed8; color: #fff; }\n"
"    .bgdd-row img { width: 34px; height: 34px; object-fit: cover; border-radius: 5px; background: #0b1220; flex: 0 0 auto; }\n"
"    .bgdd-row .bgdd-empty { width: 34px; height: 34px; border-radius: 5px; background: repeating-linear-gradient(45deg,#1e293b,#1e293b 4px,#2b3648 4px,#2b3648 8px); flex: 0 0 auto; }\n"
"    .bgdd-row .bgdd-label { flex: 1; overflow: hidden; text-overflow: ellipsis; white-space: nowrap; }\n"
"    .bgdd-row .bgdd-ratio { font-size: 11px; color: #7dd3fc; flex: 0 0 auto; background: rgba(56,189,248,.12); border-radius: 4px; padding: 1px 5px; }\n"
"    .bgdd-preview-wrap { padding: 8px 10px; border-bottom: 1px solid #334155; min-height: 96px; display: flex; align-items: center; justify-content: center; }\n"
"    .bgdd-preview-wrap img { display: none; width: 100%; max-height: 150px; object-fit: contain; border-radius: 6px; background: #0b1220; }\n"
"    .bgdd-preview-ph { color: #64748b; font-size: 12px; text-align: center; }\n"
"  </style>\n"
"</head>\n"
"<body>\n"
"  <header>\n"
"    <div class=\"brand\">\n"
"      <div class=\"brand-logo\">⚡</div>\n"
"      <div>\n"
"        <div style=\"display: flex; align-items: center; gap: 8px;\">\n"
"          <h1>立林 LEELEN 智能对讲机控制台</h1>\n"
"          <span class=\"brand-badge\" id=\"appVersionBadge\" style=\"background:rgba(56,189,248,0.2);color:#38bdf8;border-color:rgba(56,189,248,0.4);font-weight:700;\">读取中...</span>\n"
"        </div>\n"
"      </div>\n"
"      <span class=\"brand-badge\" style=\"background:rgba(34,197,94,0.15);color:#4ade80;border-color:rgba(34,197,94,0.3);\">在线运行中</span>\n"
"    </div>\n"
"    <div class=\"nav-tabs\">\n"
"      <button class=\"tab-btn active\" onclick=\"switchTab('screen', this)\">🖥️ 实时监视与触控</button>\n"
"      <button class=\"tab-btn\" style=\"background:rgba(56,189,248,0.12);color:#38bdf8;\" onclick=\"openDedicatedScreencast()\">📱 专属交互投屏</button>\n"
"      <button class=\"tab-btn\" onclick=\"switchTab('editor', this)\">🎨 排版设计器</button>\n"
"      <button class=\"tab-btn\" onclick=\"switchTab('ha_config', this)\">⚙️ HA 实体与模板</button>\n"
"      <button class=\"tab-btn\" onclick=\"switchTab('settings', this)\">🛠️ 设置</button>\n"
"      <button class=\"tab-btn\" onclick=\"switchTab('network', this)\">🌐 网络与联网</button>\n"
"      <button class=\"tab-btn\" onclick=\"switchTab('system', this)\">📊 系统状态</button>\n"
"      <button class=\"tab-btn\" onclick=\"switchTab('door', this)\">🔒 门禁监控</button>\n"
"    </div>\n"
"  </header>\n"
"\n"
"  <main>\n"
"    <!-- Tab 1: Live Monitor & Screen -->\n"
"    <div id=\"tab-screen\" class=\"tab-content active\">\n"
"      <div class=\"grid-2col\">\n"
"        <div class=\"screen-card\">\n"
"          <!-- Top Control Header -->\n"
"          <div style=\"display:flex;justify-content:space-between;align-items:center;width:100%;margin-bottom:12px;\">\n"
"            <div style=\"display:flex;align-items:center;gap:8px;\">\n"
"              <span style=\"font-size:16px;\">📱</span>\n"
"              <span style=\"font-weight:600;font-size:14px;color:#fff;\">对讲机实时投屏 (1024×600)</span>\n"
"              <span style=\"font-size:10px;padding:2px 6px;border-radius:4px;background:rgba(16,185,129,0.15);color:#10b981;font-weight:500;\">🔒 防滚屏触控</span>\n"
"            </div>\n"
"            <button class=\"btn-primary\" style=\"padding:6px 14px;font-size:12px;background:linear-gradient(135deg,#0284c7,#38bdf8);\" onclick=\"openDedicatedScreencast()\">📱 开启沉浸投屏操控台 ›</button>\n"
"          </div>\n"
"\n"
"          <div class=\"screen-container\">\n"
"            <canvas id=\"liveScreenCanvas\" width=\"1024\" height=\"600\" style=\"width:100%;height:100%;object-fit:cover;cursor:crosshair;display:block;border-radius:14px;\"></canvas>\n"
"          </div>\n"
"          <div class=\"screen-footer\">\n"
"            <span style=\"font-size:12px;color:var(--accent-cyan);\" id=\"streamFps\">🔴 等待画面...</span>\n"
"            <div style=\"display:flex;gap:6px;flex-wrap:wrap;justify-content:flex-end;\">\n"
"              <button class=\"btn-secondary\" style=\"padding:4px 8px;font-size:12px;\" onclick=\"goHome()\" title=\"返回首页/解锁(任意界面真回首页)\">🏠 返回首页</button>\n"
"              <button class=\"btn-secondary\" style=\"padding:4px 8px;font-size:12px;\" onclick=\"pageStep('prev')\" title=\"首页上一页\">◀ 上一页</button>\n"
"              <button class=\"btn-secondary\" style=\"padding:4px 8px;font-size:12px;\" onclick=\"pageStep('next')\" title=\"首页下一页\">下一页 ▶</button>\n"
"              <button class=\"btn-secondary\" style=\"padding:4px 8px;font-size:12px;color:#f59e0b;\" onclick=\"setScreenPower(0)\" title=\"熄灭屏幕(待机)\">🌙 待机</button>\n"
"              <button class=\"btn-secondary\" style=\"padding:4px 8px;font-size:12px;color:#06b6d4;\" onclick=\"updateSnapshot()\" title=\"下载当前屏幕截图 PNG\">📷 截图</button>\n"
"            </div>\n"
"          </div>\n"
"        </div>\n"
"\n"
"        <div class=\"control-panel\">\n"
"          <style>\n"
"            .icon-picker { display:flex; gap:8px; flex-wrap:wrap; margin-top:6px; }\n"
"            .icon-pick-btn {\n"
"              display:flex; flex-direction:column; align-items:center; gap:4px;\n"
"              padding:6px 8px; border-radius:10px; border:2px solid transparent;\n"
"              background:rgba(15,23,42,0.6); cursor:pointer; transition:all .2s;\n"
"              min-width:58px;\n"
"            }\n"
"            .icon-pick-btn:hover { border-color:#38bdf8; background:rgba(56,189,248,0.12); }\n"
"            .icon-pick-btn.selected { border-color:#38bdf8; background:rgba(56,189,248,0.2); box-shadow:0 0 10px rgba(56,189,248,0.3); }\n"
"            .icon-pick-btn img { width:26px; height:26px; image-rendering:pixelated; filter:drop-shadow(0 0 2px rgba(56,189,248,0.5)); }\n"
"            .icon-pick-btn span { font-size:11px; color:#94a3b8; white-space:nowrap; }\n"
"            .icon-pick-btn.selected span { color:#38bdf8; font-weight:600; }\n"
"          </style>\n"
"          <div class=\"glass-card\">\n"
"            <div class=\"card-title\">\n"
"              <span>📜 门禁呼叫 / 报警记录</span>\n"
"              <span style=\"font-size:12px;color:var(--accent-cyan);\">从设备 /etc/config/intercom 读取 · 最新在前</span>\n"
"            </div>\n"
"            <div style=\"display:flex;flex-direction:column;gap:10px;margin-top:10px;\">\n"
"              <div style=\"display:flex;justify-content:space-between;align-items:center;\">\n"
"                <span style=\"font-size:12px;color:var(--text-muted);\">呼入/免扰呼叫与报警事件由 ic_log 落盘记录</span>\n"
"                <div style=\"display:flex;gap:8px;\">\n"
"                  <button class=\"btn-secondary\" style=\"padding:4px 8px;font-size:11px;\" onclick=\"loadNotifyHistoryUI()\">🔄 刷新</button>\n"
"                  <button class=\"btn-secondary\" style=\"padding:4px 8px;font-size:11px;color:#f87171;\" onclick=\"clearNotifyHistoryUI()\">🗑️ 清空记录</button>\n"
"                </div>\n"
"              </div>\n"
"              <div id=\"notifyHistoryContainer\" style=\"max-height:220px;overflow-y:auto;display:flex;flex-direction:column;flex-wrap:nowrap;gap:4px;font-size:12px;\">\n"
"                <div style=\"color:var(--text-secondary);text-align:center;padding:10px;\">加载中...</div>\n"
"              </div>\n"
"            </div>\n"
"          </div>\n"
"        </div>\n"
"      </div>\n"
"    </div>\n"
"    <!-- Tab 2: Visual Layout Editor (Multi-screen Grid, v2) -->\n"
"    <div id=\"tab-editor\" class=\"tab-content\">\n"
"      <div class=\"editor-layout\">\n"
"        <div class=\"editor-canvas-wrap\">\n"
"          <div style=\"margin-bottom: 12px; width: 100%; display: flex; justify-content: space-between; align-items: center;\">\n"
"            <span style=\"font-size: 14px; font-weight: 600; color: var(--text-primary);\">📱 首页 1024×600 横屏画布 (多屏网格编排)</span>\n"
"            <div style=\"display:flex;gap:8px;align-items:center;\">\n"
"              <span style=\"font-size: 12px; color: var(--accent-cyan);\" id=\"canvasCoordsBadge\">未选中组件</span>\n"
"              <button class=\"btn-secondary\" style=\"padding:3px 8px;font-size:11px;\" onclick=\"refreshEditorBg()\" title=\"刷新截图背景\">🔄 刷新背景</button>\n"
"            </div>\n"
"          </div>\n"
"\n"
"          <!-- Screen Management Bar -->\n"
"          <div style=\"width:100%;margin-bottom:12px;\">\n"
"            <div style=\"display:flex;justify-content:space-between;align-items:center;gap:8px;flex-wrap:wrap;\">\n"
"              <div id=\"screenTabs\"></div>\n"
"              <div id=\"screenActions\" style=\"display:flex;gap:6px;flex-wrap:wrap;\">\n"
"                <button class=\"btn-secondary\" style=\"padding:5px 10px;font-size:12px;\" onclick=\"addScreen()\">➕ 新增屏幕</button>\n"
"                <button class=\"btn-secondary\" style=\"padding:5px 10px;font-size:12px;\" onclick=\"renameScreen()\">✏️ 重命名</button>\n"
"                <button class=\"btn-secondary\" style=\"padding:5px 10px;font-size:12px;\" onclick=\"deleteScreen()\">🗑️ 删除</button>\n"
"                <button class=\"btn-secondary\" style=\"padding:5px 10px;font-size:12px;\" onclick=\"setDefaultScreen()\">⭐ 设为默认</button>\n"
"              </div>\n"
"            </div>\n"
"            <div style=\"display:flex;align-items:center;gap:8px;margin-top:8px;flex-wrap:wrap;\">\n"
"              <span style=\"font-size:12px;color:var(--text-secondary);\">网格:</span>\n"
"              <select id=\"gridPresetSelect\" class=\"form-select\" style=\"width:auto;padding:6px 10px;\" onchange=\"onGridPresetChange()\">\n"
"                <option value=\"2x2\">2×2</option>\n"
"                <option value=\"3x3\" selected>3×3</option>\n"
"                <option value=\"4x4\">4×4</option>\n"
"                <option value=\"6x6\">6×6</option>\n"
"                <option value=\"custom\">自定义</option>\n"
"              </select>\n"
"              <span style=\"font-size:12px;color:var(--text-secondary);\">列</span>\n"
"              <input type=\"number\" id=\"gridColsInput\" class=\"form-input\" style=\"width:56px;padding:5px 8px;\" min=\"1\" max=\"8\" value=\"3\" onchange=\"onGridCustomChange()\">\n"
"              <span style=\"font-size:12px;color:var(--text-secondary);\">行</span>\n"
"              <input type=\"number\" id=\"gridRowsInput\" class=\"form-input\" style=\"width:56px;padding:5px 8px;\" min=\"1\" max=\"8\" value=\"3\" onchange=\"onGridCustomChange()\">\n"
"              <button class=\"btn-secondary\" style=\"padding:4px 10px;font-size:11px;\" onclick=\"applyGridSize()\">应用</button>\n"
"            </div>\n"
"            <div style=\"display:flex;align-items:center;gap:8px;margin-top:8px;flex-wrap:wrap;\">\n"
"              <span style=\"font-size:12px;color:var(--text-secondary);\">背景图:</span>\n"
"              <select id=\"screenBgSelect\" class=\"form-select\" style=\"width:auto;padding:6px 10px;\" onchange=\"onScreenBgChange()\"></select>\n"
"              <span style=\"font-size:11px;color:#64748b;\">使用设备内置壁纸,保存后生效</span>\n"
"            </div>\n"
"          </div>\n"
"\n"
"          <!-- Component Palette -->\n"
"          <div id=\"palette\">\n"
"            <div class=\"palette-item\" draggable=\"true\" ondragstart=\"onPaletteDragStart(event, 'feat_talk')\" onclick=\"onPaletteClickAdd('feat_talk')\">📞 对讲</div>\n"
"            <div class=\"palette-item\" draggable=\"true\" ondragstart=\"onPaletteDragStart(event, 'feat_monitor')\" onclick=\"onPaletteClickAdd('feat_monitor')\">🎥 监控</div>\n"
"            <div class=\"palette-item\" draggable=\"true\" ondragstart=\"onPaletteDragStart(event, 'feat_elevator')\" onclick=\"onPaletteClickAdd('feat_elevator')\">🛗 梯控</div>\n"
"            <div class=\"palette-item\" draggable=\"true\" ondragstart=\"onPaletteDragStart(event, 'feat_alarm')\" onclick=\"onPaletteClickAdd('feat_alarm')\">🚨 报警</div>\n"
"            <div class=\"palette-item\" draggable=\"true\" ondragstart=\"onPaletteDragStart(event, 'feat_record')\" onclick=\"onPaletteClickAdd('feat_record')\">📋 记录</div>\n"
"            <div class=\"palette-item\" draggable=\"true\" ondragstart=\"onPaletteDragStart(event, 'feat_settings')\" onclick=\"onPaletteClickAdd('feat_settings')\">⚙️ 设置</div>\n"
"            <div class=\"palette-item\" draggable=\"true\" ondragstart=\"onPaletteDragStart(event, 'feat_ha')\" onclick=\"onPaletteClickAdd('feat_ha')\">🏠 智能家居</div>\n"
"            <div class=\"palette-item\" draggable=\"true\" ondragstart=\"onPaletteDragStart(event, 'feat_unlock')\" onclick=\"onPaletteClickAdd('feat_unlock')\">🔓 开锁</div>\n"
"            <div class=\"palette-item\" draggable=\"true\" ondragstart=\"onPaletteDragStart(event, 'clock')\" onclick=\"onPaletteClickAdd('clock')\">🕒 时钟</div>\n"
"            <div class=\"palette-item\" draggable=\"true\" ondragstart=\"onPaletteDragStart(event, 'weather')\" onclick=\"onPaletteClickAdd('weather')\">⛅ 天气</div>\n"
"            <div class=\"palette-item\" draggable=\"true\" ondragstart=\"onPaletteDragStart(event, 'entity')\" onclick=\"onPaletteClickAdd('entity')\">➕ 实体组件</div>\n"
"            <span style=\"font-size:11px;color:#64748b;\">点击或拖拽组件到下方画布网格中</span>\n"
"          </div>\n"
"\n"
"          <div class=\"editor-canvas\" id=\"editorCanvas\"\n"
"               ondragover=\"onCanvasDragOver(event)\" ondrop=\"onCanvasDrop(event)\" onclick=\"onCanvasClick(event)\">\n"
"            <!-- Live Screenshot Background -->\n"
"            <img id=\"editorBgImg\" src=\"\" alt=\"\" style=\"position:absolute;left:0;top:0;width:480px;height:281px;border-radius:18px;object-fit:cover;opacity:0.45;pointer-events:none;z-index:0;transition:opacity 0.3s;\" onerror=\"this.style.display='none'\" />\n"
"            <canvas id=\"gridOverlay\" width=\"480\" height=\"281\" style=\"position:absolute;left:0;top:0;width:480px;height:281px;pointer-events:none;z-index:1;\"></canvas>\n"
"            <div id=\"dropHighlight\"></div>\n"
"            <!-- Components rendered dynamically by renderEditorCanvas() -->\n"
"          </div>\n"
"\n"
"          <div style=\"margin-top: 16px; display: flex; gap: 8px; width: 100%;\">\n"
"            <button class=\"btn-primary\" style=\"flex:1;\" onclick=\"saveLayoutP0()\">💾 保存并应用到对讲机首页</button>\n"
"            <button class=\"btn-secondary\" onclick=\"resetLayoutDefaults()\">🔄 恢复默认布局</button>\n"
"          </div>\n"
"        </div>\n"
"\n"
"        <div class=\"control-panel\">\n"
"          <!-- Preset Layouts -->\n"
"          <div class=\"glass-card\">\n"
"            <div class=\"card-title\">\n"
"              <span>🌟 屏幕快捷预设 (应用到当前屏幕)</span>\n"
"            </div>\n"
"            <div style=\"display:grid; grid-template-columns: repeat(2, 1fr); gap: 10px;\">\n"
"              <button class=\"btn-secondary\" style=\"font-size:13px; padding:8px 12px; text-align:left;\" onclick=\"applyPreset('classic')\">🏛️ 默认极简横卡</button>\n"
"              <button class=\"btn-secondary\" style=\"font-size:13px; padding:8px 12px; text-align:left;\" onclick=\"applyPreset('grid')\">🔲 3宫格现代磁贴</button>\n"
"              <button class=\"btn-secondary\" style=\"font-size:13px; padding:8px 12px; text-align:left;\" onclick=\"applyPreset('analog')\">🧭 艺术表盘指针风</button>\n"
"              <button class=\"btn-secondary\" style=\"font-size:13px; padding:8px 12px; text-align:left;\" onclick=\"applyPreset('pills')\">💊 紧凑药丸胶囊排布</button>\n"
"            </div>\n"
"            <div style=\"margin-top:8px; font-size:12px; color:#94a3b8;\">🏠 Aqara 原厂布局模板(时钟+天气+实体瓦片, 采用 layout/ 背景图)</div>\n"
"            <div style=\"display:grid; grid-template-columns: repeat(2, 1fr); gap: 10px; margin-top:8px;\">\n"
"              <button class=\"btn-secondary\" style=\"font-size:13px; padding:8px 12px; text-align:left;\" onclick=\"applyLayoutPreset('1a')\">🟦 1格 (Aqara 1a)</button>\n"
"              <button class=\"btn-secondary\" style=\"font-size:13px; padding:8px 12px; text-align:left;\" onclick=\"applyLayoutPreset('2a')\">🟦 2格 (Aqara 2a)</button>\n"
"              <button class=\"btn-secondary\" style=\"font-size:13px; padding:8px 12px; text-align:left;\" onclick=\"applyLayoutPreset('3a')\">🟦 3格 (Aqara 3a)</button>\n"
"              <button class=\"btn-secondary\" style=\"font-size:13px; padding:8px 12px; text-align:left;\" onclick=\"applyLayoutPreset('4a')\">🟦 4格 (Aqara 4a)</button>\n"
"              <button class=\"btn-secondary\" style=\"font-size:13px; padding:8px 12px; text-align:left;\" onclick=\"applyLayoutPreset('5a')\">🟦 5格 (Aqara 5a)</button>\n"
"              <button class=\"btn-secondary\" style=\"font-size:13px; padding:8px 12px; text-align:left;\" onclick=\"applyLayoutPreset('6a')\">🟦 6格 (Aqara 6a)</button>\n"
"              <button class=\"btn-secondary\" style=\"font-size:13px; padding:8px 12px; text-align:left;\" onclick=\"applyLayoutPreset('9a')\">🟦 9格 整屏 (Aqara 9a)</button>\n"
"            </div>\n"
"          </div>\n"
"\n"
"          <!-- Component Inspector -->\n"
"          <div class=\"glass-card\" id=\"inspectorCard\">\n"
"            <div class=\"card-title\">\n"
"              <span id=\"inspectorTitle\">🛠️ 组件属性配置</span>\n"
"              <span class=\"slot-badge\" id=\"inspectorCompTag\">请点击画布中的组件</span>\n"
"            </div>\n"
"\n"
"            <div id=\"inspectorForm\" style=\"display:none;\">\n"
"              <div class=\"form-group\">\n"
"                <label class=\"form-label\">显示样式 (Style)</label>\n"
"                <select id=\"compStyleSelect\" class=\"form-select\" onchange=\"onCompStyleChange()\"></select>\n"
"              </div>\n"
"\n"
"              <!-- Entity group -->\n"
"              <div class=\"form-group\" id=\"entityGroup\" style=\"display:none;\">\n"
"                <div style=\"border:1px solid rgba(56,189,248,0.2);border-radius:10px;padding:12px;background:rgba(15,23,42,0.4);margin-bottom:4px;\">\n"
"                  <div style=\"font-size:13px;font-weight:600;color:#38bdf8;margin-bottom:10px;\">🧩 实体绑定</div>\n"
"                  <div class=\"form-group\">\n"
"                    <label class=\"form-label\">Domain 类型</label>\n"
"                    <select id=\"entityDomainSelect\" class=\"form-select\" onchange=\"onEntityFieldChange()\">\n"
"                      <option value=\"light\">light 灯光</option>\n"
"                      <option value=\"climate\">climate 空调</option>\n"
"                      <option value=\"cover\">cover 窗帘</option>\n"
"                      <option value=\"fan\">fan 风扇</option>\n"
"                      <option value=\"switch\">switch 开关</option>\n"
"                      <option value=\"water_heater\">water_heater 热水器</option>\n"
"                      <option value=\"sensor\">sensor 传感器</option>\n"
"                      <option value=\"scene\">scene 场景</option>\n"
"                      <option value=\"script\">script 脚本</option>\n"
"                      <option value=\"button\">button 按钮</option>\n"
"                      <option value=\"input_boolean\">input_boolean</option>\n"
"                      <option value=\"outlet\">outlet 插座</option>\n"
"                      <option value=\"binary_sensor\">binary_sensor</option>\n"
"                    </select>\n"
"                  </div>\n"
"                  <div class=\"form-group\" id=\"entityBindGroup\">\n"
"                    <label class=\"form-label\">绑定实体 (entity_id)</label>\n"
"                    <div style=\"display:flex;gap:8px;\">\n"
"                      <input type=\"text\" id=\"entityIdInput\" class=\"form-input\" placeholder=\"light.living_room\" onchange=\"onEntityFieldChange()\">\n"
"                      <button class=\"btn-secondary\" style=\"padding:8px 12px;white-space:nowrap;\" onclick=\"openLayoutEntityPicker()\">🔍 选择</button>\n"
"                    </div>\n"
"                  </div>\n"
"                  <div class=\"form-group\">\n"
"                    <label class=\"form-label\">显示名称 (可选, 覆盖默认)</label>\n"
"                    <input type=\"text\" id=\"entityNameInput\" class=\"form-input\" placeholder=\"客厅灯\" onchange=\"onEntityFieldChange()\">\n"
"                    <label style=\"display:flex;align-items:center;gap:8px;font-size:13px;color:#cbd5e1;cursor:pointer;margin-top:8px;\">\n"
"                      <input type=\"checkbox\" id=\"entityShowName\" onchange=\"onEntityFieldChange()\"> 显示名称文字\n"
"                    </label>\n"
"                    <div style=\"display:flex;gap:8px;align-items:center;flex-wrap:wrap;margin-top:8px;\">\n"
"                      <label style=\"display:flex;align-items:center;gap:6px;font-size:13px;color:#cbd5e1;cursor:pointer;\">\n"
"                        <input type=\"checkbox\" id=\"entityNameColorEnable\" onchange=\"onEntityFieldChange()\"> 名称颜色\n"
"                      </label>\n"
"                      <input type=\"color\" id=\"entityNameColor\" value=\"#ffffff\" onchange=\"syncEntityNameColorHex();onEntityFieldChange()\" style=\"width:44px;height:30px;padding:2px;background:rgba(15,23,42,0.6);border:1px solid #334155;border-radius:6px;cursor:pointer;\">\n"
"                      <input type=\"text\" id=\"entityNameHex\" class=\"form-input\" placeholder=\"#ffffff\" value=\"#ffffff\" style=\"width:96px;\" onchange=\"syncEntityNameColor();onEntityFieldChange()\">\n"
"                    </div>\n"
"                    <div style=\"font-size:11px;color:#64748b;margin-top:4px;\">默认显示; 关闭后该瓦片不显示名称。名称文字颜色默认白色 (无背景条), 勾选后可自定义。</div>\n"
"                  </div>\n"
"                  <div class=\"form-group\">\n"
"                    <label class=\"form-label\">图标 (可选择)</label>\n"
"                    <div class=\"icon-picker\" id=\"entityIconPicker\"></div>\n"
"                    <input type=\"hidden\" id=\"entityIconInput\" value=\"\">\n"
"                  </div>\n"
"                  <div class=\"form-group\">\n"
"                    <label class=\"form-label\">展示背景颜色 (可自定义 / 不设置则透明)</label>\n"
"                    <div style=\"display:flex;gap:8px;align-items:center;flex-wrap:wrap;\">\n"
"                      <label style=\"display:flex;align-items:center;gap:6px;font-size:13px;color:#cbd5e1;cursor:pointer;\">\n"
"                        <input type=\"checkbox\" id=\"entityBgEnable\" onchange=\"onEntityFieldChange()\"> 启用背景\n"
"                      </label>\n"
"                      <input type=\"color\" id=\"entityBgColor\" value=\"#2563eb\" onchange=\"syncEntityBgHex();onEntityFieldChange()\" style=\"width:44px;height:30px;padding:2px;background:rgba(15,23,42,0.6);border:1px solid #334155;border-radius:6px;cursor:pointer;\">\n"
"                      <input type=\"text\" id=\"entityBgHex\" class=\"form-input\" placeholder=\"#2563eb\" value=\"#2563eb\" style=\"width:96px;\" onchange=\"syncEntityBgColor();onEntityFieldChange()\">\n"
"                    </div>\n"
"                    <div style=\"font-size:11px;color:#64748b;margin-top:4px;\">开/开灯状态显示所选颜色, 关闭为深色; 不启用 = 透明无背景</div>\n"
"                  </div>\n"
"                  <div class=\"form-group\">\n"
"                    <label class=\"form-label\">外框颜色 (独立于背景, 可单独设置)</label>\n"
"                    <div style=\"display:flex;gap:8px;align-items:center;flex-wrap:wrap;\">\n"
"                      <label style=\"display:flex;align-items:center;gap:6px;font-size:13px;color:#cbd5e1;cursor:pointer;\">\n"
"                        <input type=\"checkbox\" id=\"entityBorderEnable\" onchange=\"onEntityFieldChange()\"> 启用外框\n"
"                      </label>\n"
"                      <input type=\"color\" id=\"entityBorderColor\" value=\"#38bdf8\" onchange=\"syncEntityBorderHex();onEntityFieldChange()\" style=\"width:44px;height:30px;padding:2px;background:rgba(15,23,42,0.6);border:1px solid #334155;border-radius:6px;cursor:pointer;\">\n"
"                      <input type=\"text\" id=\"entityBorderHex\" class=\"form-input\" placeholder=\"#38bdf8\" value=\"#38bdf8\" style=\"width:96px;\" onchange=\"syncEntityBorderColor();onEntityFieldChange()\">\n"
"                    </div>\n"
"                    <div style=\"font-size:11px;color:#64748b;margin-top:4px;\">设置后外框显示该颜色; 不启用 = 默认描边。仅设外框不设背景时 = 彩色描边透明框</div>\n"
"                  </div>\n"
"                  <div class=\"form-group\">\n"
"                    <label style=\"display:flex;align-items:center;gap:8px;font-size:13px;color:#cbd5e1;cursor:pointer;\">\n"
"                      <input type=\"checkbox\" id=\"entityStateBorder\" onchange=\"onEntityFieldChange()\"> 状态外框 (开启显示 / 关闭隐藏)\n"
"                    </label>\n"
"                    <div style=\"font-size:11px;color:#64748b;margin-top:4px;\">开启后: 该瓦片绑定的实体 (开关/灯等) 处于\"开\"时显示外框, 处于\"关\"时完全不画外框 (内容/图标不变)。不勾选 = 始终显示外框 (默认)。</div>\n"
"                  </div>\n"
"                  <div class=\"form-group\">\n"
"                    <label class=\"form-label\">背景图片 (可选, 优先于背景颜色)</label>\n"
"                    <div class=\"bgdd-wrap\" id=\"entityBgImagePicker\">\n"
"                      <div class=\"bgdd-btn\" id=\"entityBgImageBtn\" onclick=\"toggleBgImageList()\">\n"
"                        <img id=\"entityBgImageBtnThumb\" alt=\"\" style=\"visibility:hidden;\">\n"
"                        <span class=\"bgdd-btn-label\" id=\"entityBgImageBtnLabel\">无 (用背景颜色/透明)</span>\n"
"                        <span style=\"color:#64748b;\">▾</span>\n"
"                      </div>\n"
"                      <div class=\"bgdd-list\" id=\"entityBgImageList\"></div>\n"
"                    </div>\n"
"                    <div id=\"entityBgImageUploadRow\" style=\"display:none;margin-top:8px;\">\n"
"                      <input type=\"file\" id=\"entityBgImageFile\" accept=\"image/*\" style=\"color:#cbd5e1;font-size:12px;width:100%;\">\n"
"                      <button type=\"button\" class=\"btn btn-primary\" style=\"margin-top:6px;width:100%;\" onclick=\"uploadEntityBgImage()\">📤 上传并应用到组件</button>\n"
"                    </div>\n"
"                    <div id=\"entityBgImageHint\" style=\"font-size:11px;color:#64748b;margin-top:4px;\">内置卡片图自动适配开/关状态; 布局模板标注图片比例; 上传图片建议 ≤480×480 PNG, 自动缩放填满卡片</div>\n"
"                  </div>\n"
"                  <div class=\"form-group\">\n"
"                    <label class=\"form-label\">操作方式</label>\n"
"                    <div style=\"display:flex;gap:16px;flex-wrap:wrap;\">\n"
"                      <label style=\"display:flex;align-items:center;gap:6px;font-size:13px;color:#cbd5e1;\"><input type=\"radio\" name=\"entityActionMode\" value=\"0\" onchange=\"onEntityFieldChange()\"> 点按直接开关</label>\n"
"                      <label style=\"display:flex;align-items:center;gap:6px;font-size:13px;color:#cbd5e1;\"><input type=\"radio\" name=\"entityActionMode\" value=\"1\" onchange=\"onEntityFieldChange()\"> 点按打开详情</label>\n"
"                      <label style=\"display:flex;align-items:center;gap:6px;font-size:13px;color:#cbd5e1;\"><input type=\"radio\" name=\"entityActionMode\" value=\"2\" onchange=\"onEntityFieldChange()\"> 智能模式 (区域判断)</label>\n"
"                    </div>\n"
"                    <div style=\"font-size:11px;color:#64748b;margin-top:4px;line-height:1.5;\">\n"
"                      直接开关 / 打开详情 为单一模式:点主体即开关 / 即进详情,不做区域与设备类型判断。<br>\n"
"                      智能模式:点瓦片内子控件(滑杆/档位/动作按钮)直接操作;点主体时按设备类型自动选择开关或详情。\n"
"                    </div>\n"
"                  </div>\n"
"                  <div class=\"form-group\">\n"
"                    <label style=\"display:flex;align-items:center;gap:8px;font-size:13px;color:#cbd5e1;cursor:pointer;\">\n"
"                      <input type=\"checkbox\" id=\"entityShowActions\" onchange=\"onEntityFieldChange()\"> 内联操作按钮 (窗帘/晾衣架等)\n"
"                    </label>\n"
"                    <div style=\"font-size:11px;color:#64748b;margin-top:4px;\">勾选后设备端按域显示默认内联控制 (窗帘默认 开/停/关 三键; 灯为亮度等)。动作预设/自定义服务暂未启用,已移除。</div>\n"
"                  </div>\n"
"                </div>\n"
"              </div>\n"
"\n"
"              <!-- Feature group (intercom 功能入口) -->\n"
"              <div class=\"form-group\" id=\"featureGroup\" style=\"display:none;\">\n"
"                <div style=\"border:1px solid rgba(52,211,153,0.25);border-radius:10px;padding:12px;background:rgba(6,78,59,0.2);margin-bottom:4px;\">\n"
"                  <div style=\"font-size:13px;font-weight:600;color:#34d399;margin-bottom:10px;\">🔘 功能入口 (对讲机窗口)</div>\n"
"                  <div class=\"form-group\">\n"
"                    <label class=\"form-label\">显示名称</label>\n"
"                    <input type=\"text\" id=\"featNameInput\" class=\"form-input\" placeholder=\"对讲\" onchange=\"onFeatureFieldChange()\">\n"
"                  </div>\n"
"                  <div class=\"form-group\">\n"
"                    <label class=\"form-label\">触发目标窗口 (target)</label>\n"
"                    <select id=\"featTargetSelect\" class=\"form-select\" onchange=\"onFeatureFieldChange()\">\n"
"                      <option value=\"talk\">talk 对讲</option>\n"
"                      <option value=\"monitor\">monitor 监控</option>\n"
"                      <option value=\"elevator\">elevator 梯控</option>\n"
"                      <option value=\"alarm\">alarm 报警</option>\n"
"                      <option value=\"record\">record 记录</option>\n"
"                      <option value=\"settings\">settings 设置</option>\n"
"                      <option value=\"ha\">ha 智能家居</option>\n"
"                      <option value=\"unlock\">unlock 开锁(一键动作)</option>\n"
"                    </select>\n"
"                  </div>\n"
"                  <div class=\"form-group\">\n"
"                    <label class=\"form-label\">图标 (LV_SYMBOL 字形)</label>\n"
"                    <input type=\"text\" id=\"featIconInput\" class=\"form-input\" placeholder=\"\" onchange=\"onFeatureFieldChange()\">\n"
"                    <div style=\"font-size:11px;color:#64748b;margin-top:4px;\">填写设备字库中的 LV_SYMBOL 字形(如对讲  / 监控 )。显示名称/目标为空不保存。</div>\n"
"                  </div>\n"
"                  <div class=\"form-group\">\n"
"                    <label class=\"form-label\">强调色 (瓦片背景, options.bg)</label>\n"
"                    <div style=\"display:flex;gap:8px;align-items:center;flex-wrap:wrap;\">\n"
"                      <input type=\"color\" id=\"featBgColor\" value=\"#38bdf8\" onchange=\"syncFeatBgHex();onFeatureFieldChange()\" style=\"width:44px;height:30px;padding:2px;background:rgba(15,23,42,0.6);border:1px solid #334155;border-radius:6px;cursor:pointer;\">\n"
"                      <input type=\"text\" id=\"featBgHex\" class=\"form-input\" placeholder=\"#38bdf8\" value=\"#38bdf8\" style=\"width:96px;\" onchange=\"syncFeatBgColor();onFeatureFieldChange()\">\n"
"                    </div>\n"
"                  </div>\n"
"                </div>\n"
"              </div>\n"
"\n"
"\n"
"              <!-- Grid position & size (cells) -->\n"
"              <div class=\"form-group\">\n"
"                <label class=\"form-label\">网格位置与尺寸 (格数)</label>\n"
"                <div style=\"display:grid; grid-template-columns: repeat(2, 1fr); gap: 12px;\">\n"
"                  <div>\n"
"                    <label class=\"form-label\">列 Col</label>\n"
"                    <input type=\"number\" id=\"inpCompCol\" class=\"form-input\" min=\"0\" onchange=\"onGridCellInput()\">\n"
"                  </div>\n"
"                  <div>\n"
"                    <label class=\"form-label\">行 Row</label>\n"
"                    <input type=\"number\" id=\"inpCompRow\" class=\"form-input\" min=\"0\" onchange=\"onGridCellInput()\">\n"
"                  </div>\n"
"                  <div>\n"
"                    <label class=\"form-label\">宽 (格)</label>\n"
"                    <input type=\"number\" id=\"inpCompW\" class=\"form-input\" min=\"1\" onchange=\"onGridCellInput()\">\n"
"                  </div>\n"
"                  <div>\n"
"                    <label class=\"form-label\">高 (格)</label>\n"
"                    <input type=\"number\" id=\"inpCompH\" class=\"form-input\" min=\"1\" onchange=\"onGridCellInput()\">\n"
"                  </div>\n"
"                </div>\n"
"              </div>\n"
"\n"
"              <!-- Tablet & Mobile Touch Stepper & D-Pad Controller (grid cells) -->\n"
"              <div class=\"form-group\" style=\"background:rgba(15,23,42,0.6); padding:12px; border-radius:10px; border:1px solid rgba(255,255,255,0.08); margin-bottom:14px;\">\n"
"                <div style=\"display:flex; justify-content:space-between; align-items:center; margin-bottom:10px;\">\n"
"                  <span style=\"font-size:12px; font-weight:600; color:#38bdf8;\">📱 触控微调控制器 (以格为单位)</span>\n"
"                  <div style=\"display:flex; gap:4px;\" id=\"stepSizeGroup\">\n"
"                    <span class=\"step-badge active\" data-step=\"1\" onclick=\"setTouchStep(1)\">1格</span>\n"
"                    <span class=\"step-badge\" data-step=\"2\" onclick=\"setTouchStep(2)\">2格</span>\n"
"                    <span class=\"step-badge\" data-step=\"3\" onclick=\"setTouchStep(3)\">3格</span>\n"
"                    <span class=\"step-badge\" data-step=\"4\" onclick=\"setTouchStep(4)\">4格</span>\n"
"                  </div>\n"
"                </div>\n"
"\n"
"                <div style=\"display:grid; grid-template-columns: 1fr 1fr; gap:12px; align-items:center;\">\n"
"                  <!-- D-Pad Direction Buttons -->\n"
"                  <div class=\"dpad-container\" style=\"padding:8px;\">\n"
"                    <span style=\"font-size:11px; color:#94a3b8;\">位置微调 (列/行)</span>\n"
"                    <div class=\"dpad-grid\">\n"
"                      <div></div>\n"
"                      <button type=\"button\" class=\"dpad-btn\" onclick=\"stepCompPosition(0, -1)\">▲</button>\n"
"                      <div></div>\n"
"                      <button type=\"button\" class=\"dpad-btn\" onclick=\"stepCompPosition(-1, 0)\">◀</button>\n"
"                      <button type=\"button\" class=\"dpad-btn\" style=\"font-size:11px; background:#0284c7;\" onclick=\"centerComponentHorizontally()\" title=\"水平居中\">🎯</button>\n"
"                      <button type=\"button\" class=\"dpad-btn\" onclick=\"stepCompPosition(1, 0)\">▶</button>\n"
"                      <div></div>\n"
"                      <button type=\"button\" class=\"dpad-btn\" onclick=\"stepCompPosition(0, 1)\">▼</button>\n"
"                      <div></div>\n"
"                    </div>\n"
"                  </div>\n"
"\n"
"                  <!-- Size Stepper Buttons -->\n"
"                  <div style=\"display:flex; flex-direction:column; gap:6px;\">\n"
"                    <span style=\"font-size:11px; color:#94a3b8;\">尺寸缩放 (宽/高 格数)</span>\n"
"                    <div style=\"display:grid; grid-template-columns:1fr 1fr; gap:4px;\">\n"
"                      <button type=\"button\" class=\"btn-secondary\" style=\"padding:6px; font-size:11px;\" onclick=\"stepCompDimension(-1, 0)\">➖ 宽</button>\n"
"                      <button type=\"button\" class=\"btn-secondary\" style=\"padding:6px; font-size:11px;\" onclick=\"stepCompDimension(1, 0)\">➕ 宽</button>\n"
"                      <button type=\"button\" class=\"btn-secondary\" style=\"padding:6px; font-size:11px;\" onclick=\"stepCompDimension(0, -1)\">➖ 高</button>\n"
"                      <button type=\"button\" class=\"btn-secondary\" style=\"padding:6px; font-size:11px;\" onclick=\"stepCompDimension(0, 1)\">➕ 高</button>\n"
"                    </div>\n"
"                    <div style=\"display:grid; grid-template-columns:1fr 1fr; gap:4px; margin-top:2px;\">\n"
"                      <button type=\"button\" class=\"btn-secondary\" style=\"padding:5px; font-size:10px;\" onclick=\"alignCompTop()\">🔝 贴顶</button>\n"
"                      <button type=\"button\" class=\"btn-secondary\" style=\"padding:5px; font-size:10px;\" onclick=\"alignCompFullWidth()\">📏 整行宽</button>\n"
"                    </div>\n"
"                  </div>\n"
"                </div>\n"
"              </div>\n"
"\n"
"              <div style=\"display:flex; gap: 8px;\">\n"
"                <button class=\"btn-secondary\" style=\"font-size:12px; padding:6px 12px;\" onclick=\"centerComponentHorizontally()\">📐 水平居中</button>\n"
"                <button class=\"btn-secondary\" style=\"font-size:12px; padding:6px 12px;\" onclick=\"resetComponentDimensions()\">📏 恢复推荐大小</button>\n"
"              </div>\n"
"\n"
"              <div style=\"display:flex; gap:8px; margin-top:14px; padding-top:12px; border-top:1px solid rgba(255,255,255,0.08);\">\n"
"                <button id=\"deleteCompBtn\" class=\"btn-secondary\" style=\"flex:1; font-size:12px; padding:8px 12px; color:#fda4af; border-color:rgba(248,113,113,0.35); background:rgba(127,29,29,0.25);\" onclick=\"deleteComponent()\">🗑️ 删除此组件</button>\n"
"              </div>\n"
"            </div>\n"
"          </div>\n"
"        </div>\n"
"      </div>\n"
"\n"
"      <!-- ================= 首页状态栏编排(web 可配置:右区 chips + 环境项绑定 HA 实体) ================= -->\n"
"      <div style=\"margin-top:18px; padding:16px; border:1px solid rgba(255,255,255,0.08); border-radius:14px; background:rgba(15,23,42,0.45);\">\n"
"        <div style=\"display:flex; justify-content:space-between; align-items:center; margin-bottom:12px;\">\n"
"          <span style=\"font-size:14px; font-weight:600; color:var(--text-primary);\">📶 首页顶栏·状态栏编排</span>\n"
"          <button class=\"btn-secondary\" style=\"padding:4px 10px; font-size:11px;\" onclick=\"sbRefill()\">↻ 重新载入</button>\n"
"        </div>\n"
"        <div style=\"font-size:12px; color:#64748b; margin-bottom:12px;\">配置首页右上角显示哪些网络/环境项;每个环境项可绑定一个 HA sensor 实体,留空则自动推断。</div>\n"
"\n"
"        <!-- 右区网络芯片 -->\n"
"        <div style=\"display:flex; gap:20px; flex-wrap:wrap; margin-bottom:14px;\">\n"
"          <label style=\"display:flex; align-items:center; gap:6px; font-size:13px; color:#cbd5e1;\"><input type=\"checkbox\" id=\"sb_wifi\"> WiFi 联网状态</label>\n"
"          <label style=\"display:flex; align-items:center; gap:6px; font-size:13px; color:#cbd5e1;\"><input type=\"checkbox\" id=\"sb_eth\"> 有线联网状态</label>\n"
"          <label style=\"display:flex; align-items:center; gap:6px; font-size:13px; color:#cbd5e1;\"><input type=\"checkbox\" id=\"sb_bell\"> 静音铃</label>\n"
"        </div>\n"
"\n"
"        <!-- 环境项 -->\n"
"        <div id=\"sbEnvWrap\" style=\"display:grid; grid-template-columns:repeat(2,1fr); gap:12px;\"></div>\n"
"\n"
"        <div style=\"margin-top:14px; display:flex; gap:8px;\">\n"
"          <button class=\"btn-primary\" style=\"padding:8px 16px; font-size:13px;\" onclick=\"sbSave()\">💾 保存并推送</button>\n"
"        </div>\n"
"      </div>\n"
"    </div>\n"
"\n"
"    <!-- Tab 3: HA Dynamic Cards Manager -->\n"
"    <div id=\"tab-ha_config\" class=\"tab-content\">\n"
"      <!-- Home Assistant Server & Token Config Card -->\n"
"      <div class=\"card\" style=\"margin-bottom:20px;background:linear-gradient(135deg, rgba(30,58,138,0.25), rgba(15,23,42,0.7));border:1px solid rgba(56,189,248,0.3);\">\n"
"        <div style=\"display:flex;justify-content:space-between;align-items:center;margin-bottom:16px;\">\n"
"          <div>\n"
"            <h3 style=\"font-size:16px;font-weight:600;color:#f8fafc;display:flex;align-items:center;gap:8px;\">\n"
"              <span>🏠</span> Home Assistant 服务连接设置\n"
"            </h3>\n"
"            <span style=\"font-size:12px;color:#94a3b8;\">配置您的 Home Assistant 服务器局域网地址与长期访问令牌（配置动态保存至中控，无需写死）</span>\n"
"          </div>\n"
"          <div style=\"display:flex;gap:10px;\">\n"
"            <button class=\"btn-secondary\" style=\"padding:7px 14px;font-size:13px;\" onclick=\"testHaConnection()\">⚡ 测试连接</button>\n"
"            <button class=\"btn-primary\" style=\"padding:7px 14px;font-size:13px;\" onclick=\"saveHaConfig()\">💾 保存 HA 配置</button>\n"
"          </div>\n"
"        </div>\n"
"\n"
"        <div style=\"display:grid;grid-template-columns:1fr 2fr;gap:16px;margin-bottom:14px;\">\n"
"          <div class=\"form-group\" style=\"margin-bottom:0;\">\n"
"            <label class=\"form-label\" style=\"font-size:12px;\">HA 服务器地址 (URL / IP:Port)</label>\n"
"            <input type=\"text\" id=\"haUrlInput\" class=\"form-input\" placeholder=\"http://192.168.1.100:8123\" style=\"font-family:monospace;font-size:13px;\">\n"
"          </div>\n"
"          <div class=\"form-group\" style=\"margin-bottom:0;\">\n"
"            <label class=\"form-label\" style=\"font-size:12px;\">长期访问令牌 (Long-Lived Access Token)</label>\n"
"            <input type=\"password\" id=\"haTokenInput\" class=\"form-input\" placeholder=\"eyJhbGciOiJIUzI1NiIsInR5cCI6...\" style=\"font-family:monospace;font-size:13px;\">\n"
"          </div>\n"
"        </div>\n"
"\n"
"        <div style=\"border-top:1px solid rgba(56,189,248,0.2);padding-top:12px;margin-top:10px;\">\n"
"          <div style=\"display:flex;justify-content:space-between;align-items:center;margin-bottom:10px;flex-wrap:wrap;gap:8px;\">\n"
"            <div style=\"font-size:13px;font-weight:600;color:#38bdf8;display:flex;align-items:center;gap:6px;\">\n"
"              <span>🤖 对讲机自动暴露给 HA 的实体</span>\n"
"              <span class=\"badge\" style=\"background:#065f46;color:#6ee7b7;font-size:11px;\">经内置 HA 守护进程同步</span>\n"
"            </div>\n"
"          </div>\n"
"          <div style=\"font-size:12px;color:#94a3b8;line-height:1.8;\">\n"
"            <code style=\"color:#38bdf8;\">sensor.leelen_call_state</code> 呼叫状态 ·\n"
"            <code style=\"color:#38bdf8;\">switch.leelen_unlock</code> 远程开锁 ·\n"
"            <code style=\"color:#38bdf8;\">switch.leelen_dnd</code> 免扰 ·\n"
"            <code style=\"color:#38bdf8;\">sensor.leelen_key_event</code> 按键事件 ·\n"
"            <code style=\"color:#38bdf8;\">camera.*</code> 镜头实体。<br>\n"
"            下方卡片即为对讲机屏上 Dashboard 的设备卡片,可添加/排序/改类型。\n"
"          </div>\n"
"        </div>\n"
"      </div>\n"
"\n"
"      <div style=\"display:flex;justify-content:space-between;align-items:center;margin-bottom:20px;flex-wrap:wrap;gap:12px;\">\n"
"        <div>\n"
"          <h2 style=\"font-size:18px;\">📱 对讲机屏上 Dashboard 设备卡片</h2>\n"
"          <span style=\"font-size:13px;color:var(--text-muted);\" id=\"cardsSummary\">正在读取已配置卡片...</span>\n"
"        </div>\n"
"        <div style=\"display:flex;gap:10px;flex-wrap:wrap;align-items:center;\">\n"
"          <button class=\"btn-secondary\" style=\"border-color:#f43f5e;color:#fda4af;\" onclick=\"clearAllCards()\">🗑️ 清空所有卡片</button>\n"
"          <button class=\"btn-secondary\" onclick=\"openDiscoveryModal()\">🔍 发现并添加 HA 设备</button>\n"
"          <button class=\"btn-primary\" onclick=\"saveCardsConfig()\">💾 保存并推送到开关屏幕</button>\n"
"        </div>\n"
"      </div>\n"
"\n"
"      <div id=\"cardsContainer\" class=\"pages-grid\"></div>\n"
"    </div>\n"
"\n"
"    \n"
"    <!-- Discovery / entity picker modal (kept OUTSIDE tab-content so it overlays any active tab) -->\n"
"      <div id=\"discoveryModal\" style=\"display:none;position:fixed;top:0;left:0;right:0;bottom:0;background:rgba(0,0,0,0.85);z-index:200;backdrop-filter:blur(8px);align-items:center;justify-content:center;padding:20px;\">\n"
"        <div style=\"background:#0f172a;border:1px solid #334155;border-radius:20px;max-width:900px;width:100%;max-height:85vh;display:flex;flex-direction:column;box-shadow:0 20px 50px rgba(0,0,0,0.7);\">\n"
"          <div style=\"padding:20px 24px;border-bottom:1px solid #1e293b;display:flex;justify-content:space-between;align-items:center;\">\n"
"            <div>\n"
"              <h3 id=\"discoveryTitle\" style=\"font-size:16px;color:#fff;\">➕ 从 Home Assistant 添加智能设备卡片</h3>\n"
"              <span id=\"discoverySubtitle\" style=\"font-size:12px;color:#94a3b8;\">支持空调、灯具、窗帘、开关、风扇、净化器、热水器、传感器、场景等专属 UI</span>\n"
"            </div>\n"
"            <button class=\"btn-secondary\" style=\"padding:6px 12px;font-size:13px;\" onclick=\"closeDiscoveryModal()\">✕ 关闭</button>\n"
"          </div>\n"
"          \n"
"          <div style=\"padding:14px 24px;border-bottom:1px solid #1e293b;display:flex;flex-direction:column;gap:10px;\">\n"
"            <div style=\"display:flex;gap:12px;flex-wrap:wrap;align-items:center;justify-content:space-between;\">\n"
"              <div style=\"display:flex;gap:10px;align-items:center;flex-wrap:wrap;flex:1;\">\n"
"                <input type=\"text\" id=\"entSearchInput\" placeholder=\"🔍 搜索实体名称或 entity_id...\" class=\"form-input\" style=\"max-width:280px;padding:8px 12px;\" oninput=\"renderEntityList()\">\n"
"                <button id=\"toggleHideAddedBtn\" class=\"btn-secondary\" style=\"padding:6px 12px;font-size:12px;display:flex;align-items:center;gap:6px;background:#0284c7;color:#fff;border-color:#38bdf8;\" onclick=\"toggleHideAdded()\">\n"
"                  <span>🚫 隐藏已添加 (开启)</span>\n"
"                </button>\n"
"              </div>\n"
"              <div id=\"entityCountStats\" style=\"font-size:12px;color:#94a3b8;background:#1e293b;padding:5px 12px;border-radius:6px;border:1px solid #334155;\"></div>\n"
"            </div>\n"
"            <!-- Domain Filters -->\n"
"            <div style=\"display:flex;gap:6px;flex-wrap:wrap;align-items:center;\">\n"
"              <span style=\"font-size:12px;color:#94a3b8;font-weight:600;margin-right:4px;\">🏷️ 类型筛选:</span>\n"
"              <div id=\"domainFilters\" style=\"display:flex;gap:6px;flex-wrap:wrap;\">\n"
"                <button class=\"btn-secondary active\" style=\"padding:5px 10px;font-size:12px;\" onclick=\"filterDomain('all', this)\">全部类型</button>\n"
"                <button class=\"btn-secondary\" style=\"padding:5px 10px;font-size:12px;\" onclick=\"filterDomain('climate', this)\">❄️ 空调</button>\n"
"                <button class=\"btn-secondary\" style=\"padding:5px 10px;font-size:12px;\" onclick=\"filterDomain('light', this)\">💡 灯具</button>\n"
"                <button class=\"btn-secondary\" style=\"padding:5px 10px;font-size:12px;\" onclick=\"filterDomain('cover', this)\">🪟 窗帘</button>\n"
"                <button class=\"btn-secondary\" style=\"padding:5px 10px;font-size:12px;\" onclick=\"filterDomain('switch', this)\">🔌 开关</button>\n"
"                <button class=\"btn-secondary\" style=\"padding:5px 10px;font-size:12px;\" onclick=\"filterDomain('fan', this)\">🌀 风扇/净化器</button>\n"
"                <button class=\"btn-secondary\" style=\"padding:5px 10px;font-size:12px;\" onclick=\"filterDomain('water_heater', this)\">♨️ 热水器</button>\n"
"                <button class=\"btn-secondary\" style=\"padding:5px 10px;font-size:12px;\" onclick=\"filterDomain('sensor', this)\">📊 传感器</button>\n"
"                <button class=\"btn-secondary\" style=\"padding:5px 10px;font-size:12px;\" onclick=\"filterDomain('scene', this)\">✨ 场景</button>\n"
"              </div>\n"
"            </div>\n"
"            <!-- Area Filter Chips -->\n"
"            <div style=\"display:flex;gap:6px;align-items:center;flex-wrap:wrap;\">\n"
"              <span style=\"font-size:12px;color:#94a3b8;font-weight:600;margin-right:4px;\">📍 区域筛选:</span>\n"
"              <div id=\"areaFilters\" style=\"display:flex;gap:6px;flex-wrap:wrap;align-items:center;\">\n"
"                <button class=\"btn-secondary active\" style=\"padding:4px 9px;font-size:11px;\" onclick=\"filterArea('all', this)\">全部区域</button>\n"
"              </div>\n"
"            </div>\n"
"          </div>\n"
"\n"
"          <div id=\"entityListWrap\" style=\"flex:1;overflow-y:auto;padding:20px 24px;display:grid;grid-template-columns:repeat(auto-fill, minmax(260px, 1fr));gap:12px;\"></div>\n"
"        </div>\n"
"      </div>\n"
"    <!-- Tab 4: Settings -->\n"
"    <div id=\"tab-settings\" class=\"tab-content\">\n"
"      <div class=\"control-panel\" style=\"max-width:600px;\">\n"
"        <div class=\"glass-card\">\n"
"          <div class=\"card-title\"><span>💡 屏幕亮度调节</span><span id=\"txtBrightness\">80%</span></div>\n"
"          <input type=\"range\" id=\"rngBrightness\" min=\"5\" max=\"100\" value=\"80\" class=\"form-input\" oninput=\"document.getElementById('txtBrightness').innerText=this.value+'%'\" onchange=\"setBrightnessNow()\">\n"
"          <div style=\"font-size:11px;color:#94a3b8;margin-top:6px;\">松开发送即改即存 (POST /api/backlight · 仅运行时生效)</div>\n"
"        </div>\n"
"        <div class=\"glass-card\">\n"
"          <div class=\"card-title\"><span>🔄 系统重启</span></div>\n"
"          <div style=\"display:flex;gap:10px;flex-wrap:wrap;\">\n"
"            <button class=\"btn-secondary\" style=\"border-color:#eab308;color:#fef08a;\" onclick=\"confirmReboot()\">🔄 重启系统</button>\n"
"          </div>\n"
"          <div style=\"font-size:11px;color:#94a3b8;margin-top:8px;line-height:1.6;\">当前系统经内存(RAM)启动:重启后回到内存系统,不写入 SPI Flash,所有配置仍保存在 /etc/config/intercom。</div>\n"
"        </div>\n"
"        <div class=\"glass-card\">\n"
"          <div class=\"card-title\"><span>⬆️ 系统更新</span><span id=\"otaCurVer\" style=\"font-size:12px;color:var(--text-muted);\"></span></div>\n"
"          <div style=\"font-size:11px;color:#94a3b8;margin-bottom:10px;line-height:1.6;\">设备直连 GitHub 发布仓 leelen_v36_custom_gui(TLS 经 busybox ssl_client;下载 4.8MB 约需 1-3 分钟,取决于网络)。刷写为 APP 分区持久更新,完成后自动重启。</div>\n"
"          <div id=\"otaInfo\" style=\"font-size:12px;color:#cbd5e1;background:rgba(15,23,42,0.4);border:1px solid rgba(255,255,255,0.06);border-radius:8px;padding:10px;margin-bottom:10px;line-height:1.8;\">点击「检查更新」获取最新版本信息。</div>\n"
"          <div style=\"display:flex;gap:10px;flex-wrap:wrap;\">\n"
"            <button class=\"btn-secondary\" id=\"otaBtnCheck\" onclick=\"otaCheck()\">🔍 检查更新</button>\n"
"            <button class=\"btn-secondary\" id=\"otaBtnDl\" style=\"display:none;border-color:#38bdf8;color:#38bdf8;\" onclick=\"otaDownload()\">⬇️ 下载并安装</button>\n"
"          </div>\n"
"        </div>\n"
"      </div>\n"
"    </div>\n"
"    <!-- Tab: Network (WiFi / eth0) -->\n"
"    <div id=\"tab-network\" class=\"tab-content\">\n"
"      <div class=\"control-panel\" style=\"max-width:760px;\">\n"
"        <div class=\"glass-card\">\n"
"          <div class=\"card-title\"><span>📶 WiFi 无线联网</span><span id=\"netWifiState\" style=\"font-size:12px;color:#94a3b8;\">读取中...</span></div>\n"
"          <div class=\"net-info-grid\" id=\"netWifiInfo\">\n"
"            <div class=\"net-info-cell\"><div class=\"net-info-k\">名称 (SSID)</div><div class=\"net-info-v\" id=\"netWifiISsid\">--</div></div>\n"
"            <div class=\"net-info-cell\"><div class=\"net-info-k\">IP 地址</div><div class=\"net-info-v\" id=\"netWifiIIp\">--</div></div>\n"
"            <div class=\"net-info-cell\"><div class=\"net-info-k\">连接状态</div><div class=\"net-info-v\" id=\"netWifiIState\">--</div></div>\n"
"            <div class=\"net-info-cell\"><div class=\"net-info-k\">频段</div><div class=\"net-info-v\" id=\"netWifiIBand\">--</div></div>\n"
"            <div class=\"net-info-cell\"><div class=\"net-info-k\">加密方式</div><div class=\"net-info-v\" id=\"netWifiISec\">--</div></div>\n"
"            <div class=\"net-info-cell\"><div class=\"net-info-k\">信号 (RSSI)</div><div class=\"net-info-v\" id=\"netWifiIRssi\">--</div></div>\n"
"          </div>\n"
"          <div style=\"display:flex;gap:10px;margin-top:10px;flex-wrap:wrap;\">\n"
"            <input type=\"text\" id=\"netWifiSsid\" class=\"form-input\" placeholder=\"WiFi 名称 (SSID)\" style=\"flex:2;min-width:160px;\">\n"
"            <input type=\"password\" id=\"netWifiPsk\" class=\"form-input\" placeholder=\"密码 (开放网络留空)\" style=\"flex:2;min-width:160px;\">\n"
"            <button class=\"btn-primary\" onclick=\"wifiSave()\">连接</button>\n"
"            <button class=\"btn-secondary\" onclick=\"wifiScan()\">扫描</button>\n"
"          </div>\n"
"          <div id=\"netWifiList\" style=\"margin-top:10px;\"></div>\n"
"        </div>\n"
"        <div class=\"glass-card\">\n"
"          <div class=\"card-title\"><span>🔌 有线以太网 (eth0)</span><span id=\"netEthState\" style=\"font-size:12px;color:#34d399;\">--</span></div>\n"
"          <div class=\"net-info-grid\" id=\"netEthInfo\">\n"
"            <div class=\"net-info-cell\"><div class=\"net-info-k\">链路</div><div class=\"net-info-v\" id=\"netEthILink\">--</div></div>\n"
"            <div class=\"net-info-cell\"><div class=\"net-info-k\">IP 地址</div><div class=\"net-info-v\" id=\"netEthIIp\">--</div></div>\n"
"            <div class=\"net-info-cell\"><div class=\"net-info-k\">子网掩码</div><div class=\"net-info-v\" id=\"netEthIMask\">--</div></div>\n"
"            <div class=\"net-info-cell\"><div class=\"net-info-k\">网关</div><div class=\"net-info-v\" id=\"netEthIGw\">--</div></div>\n"
"            <div class=\"net-info-cell\"><div class=\"net-info-k\">MAC</div><div class=\"net-info-v\" id=\"netEthIMac\">--</div></div>\n"
"            <div class=\"net-info-cell\"><div class=\"net-info-k\">配置模式</div><div class=\"net-info-v\" id=\"netEthIMode\">--</div></div>\n"
"          </div>\n"
"          <div style=\"display:flex;gap:20px;margin:10px 0;flex-wrap:wrap;\">\n"
"            <label style=\"font-size:13px;color:#cbd5e1;\"><input type=\"radio\" name=\"netEthMode\" value=\"1\" checked> DHCP (自动)</label>\n"
"            <label style=\"font-size:13px;color:#cbd5e1;\"><input type=\"radio\" name=\"netEthMode\" value=\"0\"> 静态 IP</label>\n"
"          </div>\n"
"          <div style=\"display:grid;grid-template-columns:1fr 1fr;gap:10px;\">\n"
"            <input type=\"text\" id=\"netEthIp\" class=\"form-input\" placeholder=\"IP 地址\">\n"
"            <input type=\"text\" id=\"netEthMask\" class=\"form-input\" placeholder=\"子网掩码\">\n"
"            <input type=\"text\" id=\"netEthGw\" class=\"form-input\" placeholder=\"网关\">\n"
"            <input type=\"text\" id=\"netEthDns\" class=\"form-input\" placeholder=\"DNS\">\n"
"          </div>\n"
"          <div style=\"display:flex;gap:10px;margin-top:12px;\">\n"
"            <button class=\"btn-primary\" onclick=\"ethSave()\">应用</button>\n"
"            <button class=\"btn-secondary\" onclick=\"ethReload()\">刷新状态</button>\n"
"          </div>\n"
"        </div>\n"
"      </div>\n"
"    </div>\n"
"\n"
"    <!-- Tab 5: System -->\n"
"    <div id=\"tab-system\" class=\"tab-content\">\n"
"      <div class=\"control-panel\">\n"
"        <div class=\"glass-card\">\n"
"          <div class=\"card-title\"><span>📊 系统资源监视</span><span style=\"font-size:12px;color:#34d399;\">RAM 启动 · 零 Flash 写入</span></div>\n"
"          <div class=\"stats-grid\">\n"
"            <div class=\"stat-box\"><div class=\"stat-label\">对讲机固件版本</div><div class=\"stat-value\" id=\"statAppVersion\" style=\"color:#38bdf8;font-size:18px;\">读取中...</div></div>\n"
"            <div class=\"stat-box\"><div class=\"stat-label\">RAM 占用</div><div class=\"stat-value\" id=\"statMem\">--%</div></div>\n"
"            <div class=\"stat-box\"><div class=\"stat-label\">系统负载 (1/5/15m)</div><div class=\"stat-value\" id=\"statLoad\" style=\"font-size:14px;\">--</div></div>\n"
"            <div class=\"stat-box\"><div class=\"stat-label\">已运行</div><div class=\"stat-value\" id=\"statUptime\" style=\"font-size:14px;\">--</div></div>\n"
"            <div class=\"stat-box\"><div class=\"stat-label\">渲染引擎</div><div class=\"stat-value\" style=\"font-size:14px;\">LVGL v8 · Native ARM C</div></div>\n"
"          </div>\n"
"        </div>\n"
"        <div class=\"glass-card\">\n"
"          <div class=\"card-title\"><span>🔄 系统重启</span></div>\n"
"          <div style=\"display:flex;gap:10px;flex-wrap:wrap;align-items:center;\">\n"
"            <button class=\"btn-secondary\" style=\"border-color:#eab308;color:#fef08a;\" onclick=\"confirmReboot()\">🔄 重启系统</button>\n"
"            <span style=\"font-size:11px;color:#64748b;\">重启动作只发系统调用,不写 flash、不 saveenv</span>\n"
"          </div>\n"
"        </div>\n"
"      </div>\n"
"    </div>\n"
"\n"
"    <!-- Tab 8: 门禁监控 -->\n"
"    <div id=\"tab-door\" class=\"tab-content\">\n"
"      <div class=\"control-panel\">\n"
"        <div class=\"glass-card\">\n"
"          <div class=\"card-title\"><span>🔒 门禁(门口机)列表</span>\n"
"            <span style=\"font-size:12px;color:#64748b;\">现场网 SDP · 号码 → 监控 / 解锁</span></div>\n"
"          <div style=\"display:flex;gap:10px;flex-wrap:wrap;align-items:center;margin-bottom:12px;\">\n"
"            <button class=\"btn-primary\" onclick=\"doorOpenAdd()\">➕ 添加门禁</button>\n"
"            <span style=\"font-size:12px;color:#64748b;\">[监控] 弹窗看画面,窗内可 解锁 / 对讲 / 挂断;[编辑] 改 名称 / IP / 发起者</span>\n"
"          </div>\n"
"          <div id=\"doorList\" style=\"display:flex;flex-direction:column;gap:8px;\">读取中...</div>\n"
"        </div>\n"
"        <!-- 门禁表单弹窗(新增/编辑共用) -->\n"
"        <div id=\"doorFormModal\" class=\"custom-modal-overlay\" style=\"display:none;\" onclick=\"if(event.target===this) doorFormClose()\">\n"
"          <div class=\"custom-modal-box\" style=\"width:min(520px,92vw);\">\n"
"            <div class=\"custom-modal-title\" id=\"doorFormTitle\">添加门禁</div>\n"
"            <div class=\"custom-modal-message\" style=\"text-align:left;\">\n"
"              <div style=\"display:flex;flex-direction:column;gap:10px;\">\n"
"                <input id=\"doorFNum\" placeholder=\"门口机号码,如 0006-0001\" style=\"padding:8px 12px;border-radius:8px;border:1px solid var(--border);background:var(--surface);color:var(--text-primary);font-size:13px;\">\n"
"                <input id=\"doorFName\" placeholder=\"名称,如 单元门\" style=\"padding:8px 12px;border-radius:8px;border:1px solid var(--border);background:var(--surface);color:var(--text-primary);font-size:13px;\">\n"
"                <input id=\"doorFIp\" placeholder=\"IP(留空=按号码自动识别)\" style=\"padding:8px 12px;border-radius:8px;border:1px solid var(--border);background:var(--surface);color:var(--text-primary);font-size:13px;\">\n"
"                <input id=\"doorFFrom\" placeholder=\"发起者(留空=本机号码),跨域如 0012-9999\" style=\"padding:8px 12px;border-radius:8px;border:1px solid var(--border);background:var(--surface);color:var(--text-primary);font-size:13px;\">\n"
"              </div>\n"
"            </div>\n"
"            <div class=\"custom-modal-actions\">\n"
"              <button class=\"btn-secondary\" id=\"doorFormDelBtn\" onclick=\"doorFormDel()\" style=\"border-color:#f87171;color:#f87171;\">删除</button>\n"
"              <button class=\"btn-secondary\" onclick=\"doorFormClose()\">取消</button>\n"
"              <button class=\"btn-primary\" onclick=\"doorFormSave()\">保存</button>\n"
"            </div>\n"
"          </div>\n"
"        </div>\n"
"        <!-- 门禁监控弹窗:预览画面 + 解锁/对讲/挂断(2026-09-29 用户要求画面调大:720→980 宽) -->\n"
"        <div id=\"doorMonModal\" class=\"custom-modal-overlay\" style=\"display:none;\">\n"
"          <div class=\"custom-modal-box\" style=\"width:min(980px,96vw);\">\n"
"            <div class=\"custom-modal-title\" id=\"doorMonTitle\">门禁监控</div>\n"
"            <div class=\"custom-modal-message\">\n"
"              <img id=\"doorPreviewImg\" alt=\"门禁画面\" style=\"width:100%;height:520px;object-fit:contain;border-radius:10px;background:#000;display:none;\">\n"
"              <div id=\"doorPreviewHint\" style=\"font-size:12px;color:#64748b;padding:32px;\">正在取流...</div>\n"
"            </div>\n"
"            <div class=\"custom-modal-actions\">\n"
"              <button class=\"btn-secondary\" style=\"border-color:#34d399;color:#34d399;\" onclick=\"doorMonUnlock()\">🔓 解锁</button>\n"
"              <button class=\"btn-secondary\" style=\"border-color:#eab308;color:#fef08a;\" onclick=\"doorMonCall()\">📞 对讲</button>\n"
"              <button class=\"btn-secondary\" style=\"border-color:#f87171;color:#f87171;\" onclick=\"doorMonHangup()\">📴 挂断</button>\n"
"              <button class=\"btn-secondary\" onclick=\"doorMonClose()\">关闭</button>\n"
"            </div>\n"
"          </div>\n"
"        </div>\n"
"      </div>\n"
"    </div>\n"
"  </main>\n"
"\n"
"    <!-- Dedicated Screencast Fullscreen Studio Modal -->\n"
"  <div id=\"dedicatedScreencastModal\" class=\"screencast-modal-overlay\">\n"
"    <div class=\"screencast-box\">\n"
"      <!-- Modal Header (cast-* 类:移动端 ≤768px 三行堆叠,见样式 cast-head) -->\n"
"      <div class=\"cast-head\" style=\"display:flex;justify-content:space-between;align-items:center;width:100%;margin-bottom:14px;\">\n"
"        <div class=\"cast-head-left\" style=\"display:flex;align-items:center;gap:10px;\">\n"
"          <span style=\"font-size:22px;\">📱</span>\n"
"          <div class=\"cast-head-text\">\n"
"            <h3 style=\"margin:0;font-size:16px;font-weight:600;color:#fff;\">对讲机远程交互投屏</h3>\n"
"            <div class=\"cast-hint\" style=\"font-size:11px;color:#94a3b8;\">\n"
"              <span id=\"dedicatedFpsBadge\" style=\"color:#38bdf8;font-weight:600;\">🔴 30 FPS</span> |\n"
"              <span style=\"color:#10b981;\">🔒 网页防滚屏锁定已开启</span> |\n"
"              键盘方向键/触控直连\n"
"            </div>\n"
"          </div>\n"
"        </div>\n"
"        <div class=\"cast-ctrl\" style=\"display:flex;gap:8px;align-items:center;\">\n"
"          <select id=\"screencastScaleSelect\" class=\"form-select\" style=\"width:auto;padding:4px 10px;font-size:12px;background:#1e293b;border-color:#334155;color:#fff;\" onchange=\"setScreencastScale(this.value)\">\n"
"            <option value=\"1.0\">原尺寸 (1024x600)</option>\n"
"            <option value=\"1.15\">放大 115%</option>\n"
"            <option value=\"1.3\">放大 130%</option>\n"
"            <option value=\"fit\">自适应窗口</option>\n"
"          </select>\n"
"          <button class=\"btn-secondary\" style=\"padding:6px 12px;font-size:13px;background:rgba(239,68,68,0.2);color:#ef4444;border-color:rgba(239,68,68,0.4);\" onclick=\"closeDedicatedScreencast()\">✕ 退出投屏</button>\n"
"        </div>\n"
"      </div>\n"
"\n"
"      <!-- 设备边框与投屏画布 -->\n"
"      <div id=\"dedicatedFrame\" class=\"s1e-frame\">\n"
"        <canvas id=\"dedicatedScreenCanvas\" width=\"1024\" height=\"600\" style=\"width:100%;height:100%;object-fit:cover;cursor:crosshair;display:block;\"></canvas>\n"
"        <div id=\"touchRippleContainer\" style=\"position:absolute;inset:0;pointer-events:none;\"></div>\n"
"      </div>\n"
"\n"
"      <!-- 快捷键工具栏 -->\n"
"      <div style=\"margin-top:16px;display:flex;gap:8px;flex-wrap:wrap;justify-content:center;max-width:540px;\">\n"
"        <button class=\"btn-secondary\" style=\"padding:6px 12px;font-size:12px;\" onclick=\"goHome()\" title=\"返回首页/解锁(任意界面真回首页)\">🏠 返回主页</button>\n"
"        <button class=\"btn-secondary\" style=\"padding:6px 12px;font-size:12px;\" onclick=\"pageStep('prev')\" title=\"首页上一页\">◀ 上一页</button>\n"
"        <button class=\"btn-secondary\" style=\"padding:6px 12px;font-size:12px;\" onclick=\"pageStep('next')\" title=\"首页下一页\">下一页 ▶</button>\n"
"        <button class=\"btn-secondary\" style=\"padding:6px 12px;font-size:12px;color:#f59e0b;\" onclick=\"setScreenPower(0)\" title=\"熄灭屏幕\">🌙 熄屏</button>\n"
"        <button class=\"btn-secondary\" style=\"padding:6px 12px;font-size:12px;color:#06b6d4;\" onclick=\"updateSnapshot()\" title=\"下载屏幕截图\">📷 截图</button>\n"
"      </div>\n"
"    </div>\n"
"  </div>\n"
"\n"
"  <div id=\"toast\"></div>\n"
"\n"
"  <script>\n"
"    let g_entities = [];\n"
"    let g_config = {};\n"
"    let g_layoutP0 = {\n"
"      version: 2,\n"
"      theme: 'dark_modern',\n"
"      default_screen: 's1',\n"
"      screens: [\n"
"        {\n"
"          id: 's1',\n"
"          name: '主页',\n"
"          grid: { cols: 3, rows: 3 },\n"
"          components: [\n"
"            { id: 'c1', type: 'clock', style: 'digital_minimal', enabled: true, col: 0, row: 0, w: 2, h: 1 },\n"
"            { id: 'c2', type: 'weather', style: 'stock_illustrated', enabled: true, col: 2, row: 0, w: 1, h: 1 }\n"
"          ]\n"
"        }\n"
"      ]\n"
"    };\n"
"    let g_activeScreenId = 's1';\n"
"    let g_layoutEntityPicker = false;\n"
"    let g_selectedComp = null;\n"
"    let isDragging = false;\n"
"    let isResizing = false;\n"
"    let resizeDir = '';\n"
"    let dragStartX = 0, dragStartY = 0;\n"
"    let initCompCol = 0, initCompRow = 0, initCompW = 0, initCompH = 0;\n"
"\n"
"    let _toastTimer = null, _toastBarInterval = null;\n"
"    function showToast(msg, isError) {\n"
"      const t = document.getElementById('toast');\n"
"      if (!t) return;\n"
"\n"
"      // Cancel any running timers and clear inline style overrides\n"
"      if (_toastTimer) { clearTimeout(_toastTimer); _toastTimer = null; }\n"
"      if (_toastBarInterval) { clearInterval(_toastBarInterval); _toastBarInterval = null; }\n"
"      t.style.display = '';\n"
"\n"
"      // Reset classes\n"
"      t.className = isError ? 'toast-error' : '';\n"
"      void t.offsetWidth; // force reflow\n"
"\n"
"      // Set content & click to dismiss\n"
"      t.innerHTML = msg.replace(/</g, '&lt;') + '<div id=\"toast-bar\" style=\"width:100%\"></div>';\n"
"      t.onclick = () => {\n"
"        if (_toastTimer) { clearTimeout(_toastTimer); _toastTimer = null; }\n"
"        if (_toastBarInterval) { clearInterval(_toastBarInterval); _toastBarInterval = null; }\n"
"        t.classList.remove('toast-show');\n"
"      };\n"
"\n"
"      // Show toast\n"
"      t.classList.add('toast-show');\n"
"\n"
"      // Animate progress bar\n"
"      const dur = 3500;\n"
"      const bar = t.querySelector('#toast-bar');\n"
"      const step = 50;\n"
"      let elapsed = 0;\n"
"      _toastBarInterval = setInterval(() => {\n"
"        elapsed += step;\n"
"        const pct = Math.max(0, 100 - (elapsed / dur) * 100);\n"
"        if (bar) bar.style.width = pct + '%';\n"
"        if (elapsed >= dur) {\n"
"          clearInterval(_toastBarInterval);\n"
"          _toastBarInterval = null;\n"
"        }\n"
"      }, step);\n"
"\n"
"      // Auto hide after dur\n"
"      _toastTimer = setTimeout(() => {\n"
"        t.classList.remove('toast-show');\n"
"        _toastTimer = null;\n"
"      }, dur);\n"
"    }\n"
"\n"
"    let g_activeTab = 'screen';\n"
"    let _statsPollTimer = null;\n"
"    let _statesPollTimer = null;\n"
"\n"
"    function switchTab(tab, btn) {\n"
"      const prevTab = g_activeTab;\n"
"      g_activeTab = tab;\n"
"      document.querySelectorAll('.tab-btn').forEach(b => b.classList.remove('active'));\n"
"      document.querySelectorAll('.tab-content').forEach(c => c.classList.remove('active'));\n"
"      if (btn) {\n"
"        btn.classList.add('active');\n"
"      } else {\n"
"        const matchingBtn = document.querySelector(`.tab-btn[onclick*=\"'${tab}'\"]`);\n"
"        if (matchingBtn) matchingBtn.classList.add('active');\n"
"      }\n"
"      const targetTab = document.getElementById('tab-' + tab);\n"
"      if (targetTab) targetTab.classList.add('active');\n"
"\n"
"      if (tab === 'editor') {\n"
"        loadLayoutP0();\n"
"        sbRefill();          /* 状态栏编排:载入当前配置 + 建 sensor 下拉 */\n"
"      } else if (tab === 'ha_config') {\n"
"        loadCards();\n"
"      } else if (tab === 'settings') {\n"
"        loadHardwareSettings();\n"
"      } else if (tab === 'network') {\n"
"        initNetworkTab();\n"
"      } else if (tab === 'system') {\n"
"        refreshStats();\n"
"      } else if (tab === 'door') {\n"
"        doorLoad();\n"
"      }\n"
"      /* 离开门禁 tab:关监控弹窗 + 停 MJPEG 流(浏览器关连接,服务端停流回收线程) */\n"
"      if (prevTab === 'door' && tab !== 'door') {\n"
"        const dm = document.getElementById('doorMonModal');\n"
"        if (dm && dm.style.display !== 'none') doorMonClose();\n"
"        else doorPreviewStop();\n"
"      }\n"
"    }\n"
"\n"
"    let _streamRunning = true;\n"
"    let _frameCount = 0;\n"
"    let _lastFpsTime = performance.now();\n"
"    let _actualFps = 0;\n"
"    let _isDedicatedScreencastOpen = false;\n"
"\n"
"    function sendTouch(x1, y1, x2, y2) {\n"
"      const sx = v => Math.round(v); // 设备坐标 1024×600 原生, 不再缩放\n"
"      const sy = v => Math.round(v);\n"
"      const X1 = Math.max(0, Math.min(1023, sx(x1))), Y1 = Math.max(0, Math.min(599, sy(y1)));\n"
"      const X2 = Math.max(0, Math.min(1023, sx(x2))), Y2 = Math.max(0, Math.min(599, sy(y2)));\n"
"      fetch('/api/touch', { method: 'POST', headers: { 'Content-Type': 'application/json' }, body: JSON.stringify({ x: X1, y: Y1, down: 1 }) }).catch(() => {});\n"
"      setTimeout(() => {\n"
"        fetch('/api/touch', { method: 'POST', headers: { 'Content-Type': 'application/json' }, body: JSON.stringify({ x: X2, y: Y2, down: 0 }) }).catch(() => {});\n"
"      }, 80);\n"
"    }\n"
"\n"
"    /* 返回首页/解锁:走设备侧 /api/act home(解锁 + 清导航栈 + 直切 HOME,\n"
"     * 任意深度/锁屏都真回首页 —— 2026-09-28 修旧实现只弹一层栈)。\n"
"     * **不注入触点** —— 注入的\"上滑\"(512,540→512,160)只有 PR/REL\n"
"     * 两点,LVGL 判成 press 点对象的 CLICKED,(512,540) 落在首页磁贴上就是一次\n"
"     * 实体开关(2026-09-28 用户报\"每次刷新网页会开关筒灯\")。sendTouch 仅留给\n"
"     * 投屏画布的真实远程点按/拖动。 */\n"
"    function goHome() {\n"
"      fetch('/api/act', { method: 'POST', headers: { 'Content-Type': 'application/json' }, body: JSON.stringify({ op: 'home' }) }).catch(() => {});\n"
"    }\n"
"\n"
"    /* 首页翻页(op=prev|next):不在首页时设备端先回首页再翻;单屏首页 no-op。 */\n"
"    function pageStep(dir) {\n"
"      fetch('/api/act', { method: 'POST', headers: { 'Content-Type': 'application/json' }, body: JSON.stringify({ op: dir === 'next' ? 'next' : 'prev' }) }).catch(() => {});\n"
"    }\n"
"\n"
"    function openDedicatedScreencast() {\n"
"      const modal = document.getElementById('dedicatedScreencastModal');\n"
"      if (!modal) return;\n"
"      modal.classList.add('active');\n"
"      document.body.style.overflow = 'hidden';\n"
"      _isDedicatedScreencastOpen = true;\n"
"      // 手机(≤768px)默认\"自适应窗口\":原尺寸 1024px 宽的画布在手机上必然溢出,\n"
"      // 与 S1E 控制台同口径(用户可手动切回固定倍率)。\n"
"      const sel = document.getElementById('screencastScaleSelect');\n"
"      if (sel && window.innerWidth <= 768 && sel.value === '1.0') sel.value = 'fit';\n"
"      setScreencastScale(sel?.value || '1.0');\n"
"      // 专属画布无内置基线:打开即用 /api/snap 打底,避免设备静止时 mode2\n"
"      // 无帧可画 → 专属画布全黑。(帧流会在设备变化时继续 mode1/3 更新它。)\n"
"      const c2 = document.getElementById('dedicatedScreenCanvas');\n"
"      const x2 = c2 && c2.getContext('2d', { alpha: false });\n"
"      if (x2) {\n"
"        // /api/snap 恒出硬件 JPEG(~0.3s),浏览器直接可解码。\n"
"        fetch('/api/snap', { cache: 'no-store' })\n"
"          .then(r => r.ok ? r.blob() : null)\n"
"          .then(blob => blob ? createImageBitmap(blob).then(bmp => { x2.drawImage(bmp, 0, 0, 1024, 600); bmp.close(); }) : null)\n"
"          .catch(() => {});\n"
"      }\n"
"    }\n"
"\n"
"    function closeDedicatedScreencast() {\n"
"      const modal = document.getElementById('dedicatedScreencastModal');\n"
"      if (!modal) return;\n"
"      modal.classList.remove('active');\n"
"      document.body.style.overflow = '';\n"
"      _isDedicatedScreencastOpen = false;\n"
"    }\n"
"\n"
"    function setScreencastScale(val) {\n"
"      const frame = document.getElementById('dedicatedFrame');\n"
"      if (!frame) return;\n"
"      const aspect = 1024 / 600;\n"
"      if (val === 'fit') {\n"
"        const maxH = window.innerHeight - 190;\n"
"        const maxW = window.innerWidth - 48;\n"
"        const w = Math.max(320, Math.min(maxW, maxH * aspect, 840));\n"
"        frame.style.width = w + 'px';\n"
"        frame.style.height = Math.round(w / aspect) + 'px';\n"
"      } else {\n"
"        const mult = parseFloat(val) || 1.0;\n"
"        const w = Math.round(760 * mult);\n"
"        frame.style.width = w + 'px';\n"
"        frame.style.height = Math.round(w / aspect) + 'px';\n"
"      }\n"
"    }\n"
"\n"
"    // 专属投屏下的键盘绑定: Esc 退出 / ↑ 返回主页\n"
"    window.addEventListener('keydown', (e) => {\n"
"      if (!_isDedicatedScreencastOpen) return;\n"
"      if (e.key === 'Escape') {\n"
"        closeDedicatedScreencast();\n"
"      } else if (e.key === 'ArrowUp') {\n"
"        e.preventDefault();\n"
"        goHome();\n"
"      }\n"
"    });\n"
"\n"
"    function attachTouchController(canvasElement, rippleContainerId) {\n"
"      if (!canvasElement) return;\n"
"      let isTouching = false;\n"
"      let startX = 0, startY = 0;\n"
"      let lastX = 0, lastY = 0;\n"
"\n"
"      function getCoords(e) {\n"
"        const rect = canvasElement.getBoundingClientRect();\n"
"        const clientX = e.touches ? (e.touches[0] ? e.touches[0].clientX : (e.changedTouches ? e.changedTouches[0].clientX : 0)) : e.clientX;\n"
"        const clientY = e.touches ? (e.touches[0] ? e.touches[0].clientY : (e.changedTouches ? e.changedTouches[0].clientY : 0)) : e.clientY;\n"
"        const scaleX = 1024 / rect.width;\n"
"        const scaleY = 600 / rect.height;\n"
"        return {\n"
"          x: Math.min(1023, Math.max(0, Math.round((clientX - rect.left) * scaleX))),\n"
"          y: Math.min(599, Math.max(0, Math.round((clientY - rect.top) * scaleY))),\n"
"          rawX: clientX - rect.left,\n"
"          rawY: clientY - rect.top\n"
"        };\n"
"      }\n"
"\n"
"      function spawnRipple(rawX, rawY) {\n"
"        if (!rippleContainerId) return;\n"
"        const container = document.getElementById(rippleContainerId);\n"
"        if (!container) return;\n"
"        const rip = document.createElement('div');\n"
"        rip.className = 'touch-ripple';\n"
"        rip.style.left = rawX + 'px';\n"
"        rip.style.top = rawY + 'px';\n"
"        container.appendChild(rip);\n"
"        setTimeout(() => rip.remove(), 500);\n"
"      }\n"
"\n"
"      canvasElement.addEventListener('mousedown', (e) => {\n"
"        e.preventDefault();\n"
"        const pos = getCoords(e);\n"
"        isTouching = true;\n"
"        startX = pos.x; startY = pos.y;\n"
"        lastX = pos.x; lastY = pos.y;\n"
"        spawnRipple(pos.rawX, pos.rawY);\n"
"      });\n"
"\n"
"      window.addEventListener('mousemove', (e) => {\n"
"        if (!isTouching) return;\n"
"        const pos = getCoords(e);\n"
"        lastX = pos.x; lastY = pos.y;\n"
"      });\n"
"\n"
"      window.addEventListener('mouseup', (e) => {\n"
"        if (!isTouching) return;\n"
"        isTouching = false;\n"
"        const pos = getCoords(e);\n"
"        const dist = Math.hypot(pos.x - startX, pos.y - startY);\n"
"        if (dist < 6) {\n"
"          sendTouch(startX, startY, startX, startY);\n"
"        } else {\n"
"          sendTouch(startX, startY, pos.x, pos.y);\n"
"        }\n"
"      });\n"
"\n"
"      canvasElement.addEventListener('touchstart', (e) => {\n"
"        e.preventDefault();\n"
"        e.stopPropagation();\n"
"        const pos = getCoords(e);\n"
"        isTouching = true;\n"
"        startX = pos.x; startY = pos.y;\n"
"        lastX = pos.x; lastY = pos.y;\n"
"        spawnRipple(pos.rawX, pos.rawY);\n"
"      }, { passive: false });\n"
"\n"
"      canvasElement.addEventListener('touchmove', (e) => {\n"
"        e.preventDefault();\n"
"        e.stopPropagation();\n"
"        if (!isTouching) return;\n"
"        const pos = getCoords(e);\n"
"        lastX = pos.x; lastY = pos.y;\n"
"      }, { passive: false });\n"
"\n"
"      canvasElement.addEventListener('touchend', (e) => {\n"
"        e.preventDefault();\n"
"        e.stopPropagation();\n"
"        if (!isTouching) return;\n"
"        isTouching = false;\n"
"        const pos = getCoords(e);\n"
"        const dist = Math.hypot(pos.x - startX, pos.y - startY);\n"
"        if (dist < 6) {\n"
"          sendTouch(startX, startY, startX, startY);\n"
"        } else {\n"
"          sendTouch(startX, startY, pos.x, pos.y);\n"
"        }\n"
"      }, { passive: false });\n"
"\n"
"      canvasElement.addEventListener('touchcancel', (e) => {\n"
"        isTouching = false;\n"
"      }, { passive: false });\n"
"    }\n"
"\n"
"    function startLiveStream() {\n"
"      const canvas1 = document.getElementById('liveScreenCanvas');\n"
"      const canvas2 = document.getElementById('dedicatedScreenCanvas');\n"
"      if (!canvas1) return;\n"
"      const ctx1 = canvas1.getContext('2d', { alpha: false });\n"
"      const ctx2 = canvas2 ? canvas2.getContext('2d', { alpha: false }) : null;\n"
"\n"
"      // 防滚动触控同时挂到两画布(主画布 + 专属画布)\n"
"      attachTouchController(canvas1, null);\n"
"      if (canvas2) attachTouchController(canvas2, 'touchRippleContainer');\n"
"\n"
"      let busy = false;\n"
"\n"
"      function drawBmp(bmp) {\n"
"        ctx1.drawImage(bmp, 0, 0, 1024, 600);\n"
"        if (_isDedicatedScreencastOpen && ctx2) ctx2.drawImage(bmp, 0, 0, 1024, 600);\n"
"      }\n"
"\n"
"      // raw RGBA 载荷(mode0/1,每像素4字节 R,G,B,A)与 ImageData 同布局 → putImageData 原位贴。\n"
"      function drawRaw(ox, oy, ow, oh, arr) {\n"
"        ctx1.putImageData(new ImageData(new Uint8ClampedArray(arr), ow, oh), ox, oy);\n"
"        if (_isDedicatedScreencastOpen && ctx2)\n"
"          ctx2.putImageData(new ImageData(new Uint8ClampedArray(arr), ow, oh), ox, oy);\n"
"      }\n"
"\n"
"      function bumpFps() {\n"
"        _frameCount++;\n"
"        const now = performance.now();\n"
"        if (now - _lastFpsTime >= 1000) {\n"
"          _actualFps = Math.round((_frameCount * 1000) / (now - _lastFpsTime));\n"
"          _frameCount = 0;\n"
"          _lastFpsTime = now;\n"
"          const badge1 = document.getElementById('streamFps');\n"
"          if (badge1) badge1.innerText = `🔴 ${_actualFps} FPS 实时投屏`;\n"
"          const badge2 = document.getElementById('dedicatedFpsBadge');\n"
"          if (badge2) badge2.innerText = `🔴 ${_actualFps} FPS`;\n"
"        }\n"
"      }\n"
"\n"
"      // 打底:首帧用 /api/snap(硬件 JPEG,~0.3s)立刻画当前屏,避免服务端判\n"
"      // \"无变化\"(mode2,9 字节头)时画布永远黑。之后靠帧流增量更新。\n"
"      fetch('/api/snap', { cache: 'no-store' })\n"
"        .then(r => r.ok ? r.blob() : null)\n"
"        .then(blob => blob ? createImageBitmap(blob).then(bmp => { drawBmp(bmp); bmp.close(); }) : null)\n"
"        .catch(() => {});\n"
"\n"
"      // 唤醒保活:设备 30s 无操作自动锁屏(待机页很暗,预览会照成\"黑屏\")。\n"
"      // 打开/刷新预览时调 /api/act wake 把它唤醒(只解锁/亮屏/刷活动,**不注入\n"
"      // 触点** —— 旧版自动注入\"上滑\"触点,press 点落在首页磁贴上,每次刷新都会\n"
"      // 点一次实体开关),之后 /api/frame 轮询持续重置闲置计时(ic_ui_activity),\n"
"      // 预览可见期间设备不再睡觉。先打底再唤醒,避免与首帧渲染竞争。\n"
"      setTimeout(() => {\n"
"        if (_isDedicatedScreencastOpen) return;          /* 若已打开则不再打扰 */\n"
"        fetch('/api/act', { method: 'POST', headers: { 'Content-Type': 'application/json' }, body: JSON.stringify({ op: 'wake' }) }).catch(() => {});\n"
"      }, 600);\n"
"\n"
"      async function streamLoop() {\n"
"        while (_streamRunning) {\n"
"          const tabScreen = document.getElementById('tab-screen');\n"
"          const isVisible = _isDedicatedScreencastOpen || (tabScreen && tabScreen.classList.contains('active') && !document.hidden);\n"
"          if (!isVisible) {\n"
"            await new Promise(r => setTimeout(r, 1000));\n"
"            continue;\n"
"          }\n"
"          if (busy) { await new Promise(r => setTimeout(r, 200)); continue; }\n"
"          busy = true;\n"
"          try {\n"
"            const res = await fetch('/api/frame?t=' + Date.now(), { cache: 'no-store' });\n"
"            if (res.ok) {\n"
"              const buf = await res.arrayBuffer();\n"
"              // 协议头 9 字节:[u8 mode][u16 x][u16 y][u16 w][u16 h] 小端。\n"
"              // mode0=raw整帧 mode1=脏区raw mode2=无变化(跳过) mode3=JPEG整帧。\n"
"              if (buf.byteLength >= 9) {\n"
"                const v = new DataView(buf);\n"
"                const mode = v.getUint8(0);   /* buf 是 ArrayBuffer,不能 buf[0] 下标(恒 undefined) */\n"
"                const ox = v.getUint16(1, true), oy = v.getUint16(3, true);\n"
"                const ow = v.getUint16(5, true), oh = v.getUint16(7, true);\n"
"                const payload = new Uint8Array(buf, 9);\n"
"                if (mode === 0 || mode === 1) {           // raw → 原位贴 RGBA\n"
"                  drawRaw(ox, oy, ow, oh, payload);\n"
"                  bumpFps();\n"
"                } else if (mode === 3) {                  // JPEG 整帧\n"
"                  const blob = new Blob([payload], { type: 'image/jpeg' });\n"
"                  const bmp = await createImageBitmap(blob);\n"
"                  drawBmp(bmp); bmp.close(); bumpFps();\n"
"                }\n"
"                // mode2 = 无变化:跳过,保持上一帧。\n"
"              }\n"
"            }\n"
"          } catch (e) {}\n"
"          busy = false;\n"
"          await new Promise(r => setTimeout(r, 250));\n"
"        }\n"
"      }\n"
"\n"
"      streamLoop();\n"
"    }\n"
"\n"
"    function updateSnapshot() {\n"
"      window.open('/api/snap?t=' + Date.now(), '_blank');\n"
"    }\n"
"\n"
"\n"
"    function refreshStats() {\n"
"      if (document.hidden) return;\n"
"      fetch('/api/stat', { cache: 'no-store' })\n"
"        .then(res => res.json())\n"
"        .then(data => {\n"
"          const mem = document.getElementById('statMem');\n"
"          if (mem && data.mem_pct !== undefined) mem.innerText = data.mem_pct + '%';\n"
"          const ver = document.getElementById('statAppVersion');\n"
"          if (ver && data.version) ver.innerText = data.version;\n"
"          const cpu = document.getElementById('statCpuTemp');\n"
"          if (cpu && data.cpu_temp) cpu.innerText = data.cpu_temp;\n"
"          const loadEl = document.getElementById('statLoad');\n"
"          if (loadEl && data.load1 !== undefined) loadEl.innerText = `${data.load1} / ${data.load5} / ${data.load15}`;\n"
"          const upEl = document.getElementById('statUptime');\n"
"          if (upEl && data.uptime) upEl.innerText = data.uptime;\n"
"        }).catch(() => {});\n"
"    }\n"
"\n"
"    function loadNotifyHistoryUI() {\n"
"      const con = document.getElementById('notifyHistoryContainer');\n"
"      if (!con) return;\n"
"      fetch('/api/records', { cache: 'no-store' })\n"
"        .then(res => res.json())\n"
"        .then(data => {\n"
"          const call = Array.isArray(data.call) ? data.call : [];\n"
"          const alarm = Array.isArray(data.alarm) ? data.alarm : [];\n"
"          if (call.length === 0 && alarm.length === 0) {\n"
"            con.innerHTML = '<div style=\"color:var(--text-secondary);text-align:center;padding:12px;\">暂无呼叫/报警记录</div>';\n"
"            return;\n"
"          }\n"
"          let html = '';\n"
"          if (call.length) {\n"
"            html += '<div style=\"font-size:11px;font-weight:700;color:#38bdf8;margin:4px 0 2px;flex:0 0 auto;\">📞 门禁呼叫 (' + call.length + ')</div>';\n"
"            html += call.map(l => '<div style=\"background:rgba(15,23,42,0.4);border:1px solid rgba(255,255,255,0.06);border-radius:6px;padding:4px 8px;font-family:monospace;font-size:11px;color:#cbd5e1;overflow:hidden;text-overflow:ellipsis;white-space:nowrap;flex:0 0 auto;max-width:100%;\">' + String(l).replace(/</g, '&lt;') + '</div>').join('');\n"
"          }\n"
"          if (alarm.length) {\n"
"            html += '<div style=\"font-size:11px;font-weight:700;color:#f87171;margin:6px 0 2px;flex:0 0 auto;\">🚨 报警 (' + alarm.length + ')</div>';\n"
"            html += alarm.map(l => '<div style=\"background:rgba(127,29,29,0.3);border:1px solid rgba(239,68,68,0.2);border-radius:6px;padding:4px 8px;font-family:monospace;font-size:11px;color:#fecaca;overflow:hidden;text-overflow:ellipsis;white-space:nowrap;flex:0 0 auto;max-width:100%;\">' + String(l).replace(/</g, '&lt;') + '</div>').join('');\n"
"          }\n"
"          con.innerHTML = html;\n"
"        }).catch(() => {\n"
"          con.innerHTML = '<div style=\"color:#ef4444;text-align:center;padding:10px;\">加载记录失败</div>';\n"
"        });\n"
"    }\n"
"\n"
"    function deleteNotifyItemUI(id, idx) { loadNotifyHistoryUI(); }\n"
"\n"
"    function clearNotifyHistoryUI() {\n"
"      showModalConfirm(\n"
"        '清空呼叫/报警记录',\n"
"        '确认清空设备上所有门禁呼叫与报警记录吗？',\n"
"        () => {\n"
"          fetch('/api/records/clear', { method: 'POST' })\n"
"            .then(res => res.json())\n"
"            .then(() => {\n"
"              showToast('已清空全部呼叫/报警记录！');\n"
"              loadNotifyHistoryUI();\n"
"            }).catch(() => loadNotifyHistoryUI());\n"
"        },\n"
"        true,\n"
"        '🗑️'\n"
"      );\n"
"    }\n"
"\n"
"    function refreshEditorBg() {\n"
"      const img = document.getElementById('editorBgImg');\n"
"      if (!img) return;\n"
"      // Load snapshot with cache-bust so it always refreshes\n"
"      img.src = '/api/snap?t=' + Date.now();\n"
"      img.style.display = 'block';\n"
"      img.style.opacity = '0.45';\n"
"    }\n"
"\n"
"    // ---- Grid math (SHARED with device: margin=12, gap=12) ----\n"
"    function layoutGridMetrics(screen) {\n"
"      const cols = Math.max(1, Math.min(8, screen.grid ? Number(screen.grid.cols) || 3 : 3));\n"
"      const rows = Math.max(1, Math.min(8, screen.grid ? Number(screen.grid.rows) || 3 : 3));\n"
"      const cellW = (480 - 24 - (cols - 1) * 12) / cols;\n"
"      const cellH = (281 - 24 - (rows - 1) * 12) / rows;\n"
"      return { cols, rows, cellW, cellH };\n"
"    }\n"
"\n"
"    function compRectToPx(screen, col, row, w, h) {\n"
"      const m = layoutGridMetrics(screen);\n"
"      const x = 12 + col * (m.cellW + 12);\n"
"      const y = 12 + row * (m.cellH + 12);\n"
"      return { x: Math.round(x), y: Math.round(y), w: Math.round(w * m.cellW + (w - 1) * 12), h: Math.round(h * m.cellH + (h - 1) * 12) };\n"
"    }\n"
"\n"
"    function pxToGridCell(screen, offsetX, offsetY) {\n"
"      const m = layoutGridMetrics(screen);\n"
"      let col = Math.floor((offsetX - 12) / (m.cellW + 12));\n"
"      let row = Math.floor((offsetY - 12) / (m.cellH + 12));\n"
"      col = Math.max(0, Math.min(m.cols - 1, col));\n"
"      row = Math.max(0, Math.min(m.rows - 1, row));\n"
"      return { col, row };\n"
"    }\n"
"\n"
"    // ---- State helpers ----\n"
"    function layoutActiveScreen() {\n"
"      if (!g_layoutP0 || !Array.isArray(g_layoutP0.screens)) return null;\n"
"      return g_layoutP0.screens.find(s => s.id === g_activeScreenId) || g_layoutP0.screens[0] || null;\n"
"    }\n"
"\n"
"    function findCompById(compId) {\n"
"      const screen = layoutActiveScreen();\n"
"      if (!screen || !Array.isArray(screen.components)) return null;\n"
"      return screen.components.find(c => c.id === compId) || null;\n"
"    }\n"
"\n"
"    function clampCompToGrid(screen, comp) {\n"
"      if (!comp) return;\n"
"      const cols = Math.max(1, Math.min(8, screen.grid ? Number(screen.grid.cols) || 3 : 3));\n"
"      const rows = Math.max(1, Math.min(8, screen.grid ? Number(screen.grid.rows) || 3 : 3));\n"
"      comp.col = Math.max(0, Math.min(cols - 1, Math.floor(Number(comp.col)) || 0));\n"
"      comp.row = Math.max(0, Math.min(rows - 1, Math.floor(Number(comp.row)) || 0));\n"
"      comp.w = Math.max(1, Math.floor(Number(comp.w)) || 1);\n"
"      comp.h = Math.max(1, Math.floor(Number(comp.h)) || 1);\n"
"      if (comp.col + comp.w > cols) comp.w = cols - comp.col;\n"
"      if (comp.row + comp.h > rows) comp.h = rows - comp.row;\n"
"      if (comp.w < 1) comp.w = 1;\n"
"      if (comp.h < 1) comp.h = 1;\n"
"    }\n"
"\n"
"    function genCompId() {\n"
"      const screen = layoutActiveScreen();\n"
"      const ids = new Set(screen && Array.isArray(screen.components) ? screen.components.map(c => c.id) : []);\n"
"      let n = 1;\n"
"      while (ids.has('c' + n)) n++;\n"
"      return 'c' + n;\n"
"    }\n"
"\n"
"    function defaultStyleFor(type) {\n"
"      if (type === 'clock') return 'digital_minimal';\n"
"      if (type === 'weather') return 'stock_illustrated';\n"
"      return '';\n"
"    }\n"
"\n"
"    // 立林对讲机主页功能入口(可编排)。icon 用设备 LV_SYMBOL 字形(U+Exxx),device 直接渲染;\n"
"    // color 为强调色,序列化时写入 options.bg。\n"
"    const IC_FEATURES = {\n"
"      feat_talk:     { target: 'talk',     label: '对讲',   icon: '', color: '#38bdf8' },\n"
"      feat_monitor:  { target: 'monitor',  label: '监控',   icon: '', color: '#2dd4bf' },\n"
"      feat_elevator: { target: 'elevator', label: '梯控',   icon: '', color: '#a78bfa' },\n"
"      feat_alarm:    { target: 'alarm',    label: '报警',   icon: '', color: '#f87171' },\n"
"      feat_record:   { target: 'record',   label: '记录',   icon: '', color: '#34d399' },\n"
"      feat_settings: { target: 'settings', label: '设置',   icon: '', color: '#38bdf8' },\n"
"      feat_ha:       { target: 'ha',       label: '智能家居', icon: '', color: '#fbbf24' },\n"
"      feat_unlock:   { target: 'unlock',   label: '开锁',   icon: '', color: '#f87171' }\n"
"    };\n"
"\n"
"    function newComp(type) {\n"
"      const comp = {\n"
"        id: genCompId(),\n"
"        type: type,\n"
"        style: defaultStyleFor(type),\n"
"        enabled: true,\n"
"        col: 0, row: 0, w: 1, h: 1\n"
"      };\n"
"      if (type.indexOf('feat_') === 0) {\n"
"        const f = IC_FEATURES[type] || { target: 'talk', label: '功能', icon: '', color: '#38bdf8' };\n"
"        comp.type = 'feature';\n"
"        comp.name = f.label;\n"
"        comp.target = f.target;\n"
"        comp.icon = f.icon || '';\n"
"        comp.entity_id = '';\n"
"        comp.options = { bg: f.color };\n"
"      }\n"
"      else if (type === 'clock') { comp.w = 2; comp.h = 1; }\n"
"      else if (type === 'entity') {\n"
"        comp.entity_id = '';\n"
"        comp.domain = 'light';\n"
"        comp.name = '';\n"
"        comp.icon = '';\n"
"        // Default 内联操作按钮 ON for a fresh light tile: the device draws a size-driven\n"
"        // brightness/CCT slider for lights when show_actions is set (auto-checked default).\n"
"        comp.options = { show_actions: 1, action_mode: 0, motor_layout: 0, show_light: 0, light_entity_id: '', bg: '', border: '', bg_image: '', actions: [] };\n"
"      }\n"
"      return comp;\n"
"    }\n"
"\n"
"\n"
"    function esc(s) {\n"
"      return String(s == null ? '' : s).replace(/&/g, '&amp;').replace(/</g, '&lt;').replace(/>/g, '&gt;').replace(/\"/g, '&quot;');\n"
"    }\n"
"\n"
"    // ---- Screen management ----\n"
"    // Built-in Aqara theme wallpapers served from /tmp/www/bg/<key>.png (device web root).\n"
"    // Key = PNG filename without extension, resolved on-device to\n"
"    // /usr/share/aqgui/theme/theme_default/homepage/screen/<key>.png\n"
"    const BUILTIN_BACKGROUNDS = [\n"
"      { key: '', name: '无 (纯色深色底)' },\n"
"      { key: 'time_6_6_digitalbackground_1', name: '🖼️ 数字时钟壁纸 1' },\n"
"      { key: 'time_6_6_digitalbackground_2', name: '🖼️ 数字时钟壁纸 2' },\n"
"      { key: 'time_6_6_analogbackground_1', name: '🕐 模拟时钟壁纸 1' },\n"
"      { key: 'time_6_6_analogbackground_2', name: '🕐 模拟时钟壁纸 2' },\n"
"      { key: 'time_6_6_analogbackground_3', name: '🕐 模拟时钟壁纸 3' }\n"
"    ];\n"
"\n"
"    // Built-in device card arts used as ENTITY tile backgrounds (screen/<key>_nor/_abnor.png).\n"
"    // Keys = filename stem; on-device resolved to the theme dir, editor preview via bg/<key>_nor.png.\n"
"    const BUILTIN_ENTITY_BG = [\n"
"      { key: 'light_bulb', name: '💡 灯泡' },\n"
"      { key: 'chandelier_a', name: '💎 吊灯 A' },\n"
"      { key: 'chandelier_b', name: '💎 吊灯 B' },\n"
"      { key: 'chandelier_c', name: '💎 吊灯 C' },\n"
"      { key: 'ceiling_light', name: '🔆 吸顶灯' },\n"
"      { key: 'ceiling_light_a', name: '🔆 吸顶灯 A' },\n"
"      { key: 'spotlight_a', name: '🔦 射灯 A' },\n"
"      { key: 'spotlight_b', name: '🔦 射灯 B' },\n"
"      { key: 'downlights_light', name: '🔻 筒灯' },\n"
"      { key: 'strip_light', name: '✨ 灯带' },\n"
"      { key: 'string_light', name: '🎄 串灯' },\n"
"      { key: 'track_lighting', name: '🛤️ 轨道灯' },\n"
"      { key: 'panel_light', name: '⬜ 面板灯' },\n"
"      { key: 'column_light', name: '🗼 柱灯' },\n"
"      { key: 'table_lamp_a', name: '🛋️ 台灯 A' },\n"
"      { key: 'table_lamp_b', name: '🛋️ 台灯 B' },\n"
"      { key: 'floor_lamp', name: '💡 落地灯' },\n"
"      { key: 'floor_lamp_a', name: '💡 落地灯 A' },\n"
"      { key: 'light_group', name: '🕯️ 灯组' },\n"
"      { key: 'air_conditioning', name: '❄️ 空调' },\n"
"      { key: 'air_conditioning_vertical', name: '❄️ 空调(立式)' },\n"
"      { key: 'central_air_conditioning', name: '❄️ 中央空调' },\n"
"      { key: 'radiator_thermostat', name: '♨️ 暖气恒温器' },\n"
"      { key: 'thermostat', name: '🌡️ 恒温器' },\n"
"      { key: 'curtain_glass', name: '🪟 玻璃窗帘' }\n"
"    ];\n"
"\n"
"    // Aqara original layout-template tile art used as ENTITY tile backgrounds.\n"
"    // key lay_<tpl>_<tile> -> on-device layout/layout_<tpl>/tile_<tile>_{nor,abnor}.png,\n"
"    // editor preview via bg/lay_<tpl>_<tile>_nor.png (mirrored into /tmp/www/bg at app boot).\n"
"    // Tile indices per template; tile_1 is the clock/weather slot in most templates, so no art.\n"
"    const LAYOUT_TILE_BG = [\n"
"      ['1a', [2]],\n"
"      ['2a', [2, 3]],\n"
"      ['3a', [2, 3, 4]],\n"
"      ['3b', [1, 2, 4]],\n"
"      ['4a', [1, 3, 4, 5]],\n"
"      ['5a', [2, 3, 4, 5, 6]],\n"
"      ['6a', [2, 3, 4, 5, 6, 7]],\n"
"      ['7a', [2, 3, 4, 5, 6, 7, 8]],\n"
"      ['8a', [1, 2, 3, 4, 5, 6, 7, 8]],\n"
"      ['9a', [1, 2, 3, 4, 5, 6, 7, 8, 9]]\n"
"    ];\n"
"    const layoutTileBgKey = (tpl, n) => 'lay_' + tpl + '_' + n;\n"
"\n"
"    // Art aspect ratios for the layout-template tiles (from the PNG dimensions; most are 1:1).\n"
"    // e.g. lay_1a_2 is 476x157 (~3:1), lay_3b_2 is 316x316 (2x2), lay_4a_1 is 156x316 (1:2).\n"
"    const LAYOUT_TILE_RATIO = {\n"
"      'lay_1a_2': '3:1', 'lay_2a_2': '2:1', 'lay_3b_2': '2:2', 'lay_3b_4': '2:1',\n"
"      'lay_4a_1': '1:2', 'lay_6a_3': '1:2', 'lay_8a_3': '1:2'\n"
"    };\n"
"    const layoutTileRatio = k => LAYOUT_TILE_RATIO[k] || '1:1';\n"
"\n"
"    // Editor preview URL for a bg_image key (upload -> localStorage data URL; 内置钥 -> 空,避免破图)\n"
"    const bgImageThumbUrl = key => {\n"
"      if (!key) return '';\n"
"      if (key.indexOf('up:') === 0) {\n"
"        try { const m = JSON.parse(localStorage.getItem('ic_layout_bg') || '{}'); return m[key.slice(3)] || ''; }\n"
"        catch (e) { return ''; }\n"
"      }\n"
"      return '';\n"
"    };\n"
"\n"
"    // Theme art usable as an ENTITY tile ICON. stored key = exact file stem so the\n"
"    // panel's ic_theme_get() resolves it directly: entity art -> <key>_nor,\n"
"    // control glyphs -> bare key (<key>.png in homepage/screen/).\n"
"    const THEME_ICON_KEYS = [\n"
"      ...[].concat(...BUILTIN_ENTITY_BG.map(b => [{ k: b.key + '_nor', label: b.name, art: true }])),\n"
"      { k: 'control_switch_on',   label: '开关 (开)' },\n"
"      { k: 'control_switch_off',  label: '开关 (关)' },\n"
"      { k: 'control_curtain_open',  label: '窗帘 (开)',  aq2: true },\n"
"      { k: 'control_curtain_pause', label: '窗帘 (停)',  aq2: true },\n"
"      { k: 'control_curtain_close', label: '窗帘 (关)',  aq2: true },\n"
"      { k: 'control_ac_cool',  label: '空调 (制冷)' },\n"
"      { k: 'control_ac_warm',  label: '空调 (制热)' },\n"
"      { k: 'control_ac_fan',   label: '空调 (送风)' },\n"
"      { k: 'control_ac_dry',   label: '空调 (除湿)' }\n"
"    ];\n"
"    // Icon picker thumbnail: theme art thumbnails live at bg/<fullkey>.png\n"
"    // (entity art '<key>_nor' resolves to the same file as bg/<key>_nor.png).\n"
"    const themeIconThumb = key => 'bg/' + key + '.png';\n"
"\n"
"    function genScreenId() {\n"
"      const ids = new Set(g_layoutP0.screens.map(s => s.id));\n"
"      let n = 1;\n"
"      while (ids.has('s' + n)) n++;\n"
"      return 's' + n;\n"
"    }\n"
"\n"
"    function renderScreenTabs() {\n"
"      const wrap = document.getElementById('screenTabs');\n"
"      if (!wrap || !g_layoutP0 || !Array.isArray(g_layoutP0.screens)) return;\n"
"      wrap.innerHTML = g_layoutP0.screens.map(s => {\n"
"        const active = (s.id === g_activeScreenId) ? ' active' : '';\n"
"        const star = (s.id === g_layoutP0.default_screen) ? ' <span class=\"screen-def-star\" title=\"默认屏幕\">⭐</span>' : '';\n"
"        return '<div class=\"screen-tab' + active + '\" onclick=\"activateScreen(\\'' + s.id + '\\')\">' + esc(s.name) + star + '</div>';\n"
"      }).join('');\n"
"    }\n"
"\n"
"    function activateScreen(id) {\n"
"      const screen = g_layoutP0.screens.find(s => s.id === id);\n"
"      if (!screen) return;\n"
"      g_activeScreenId = id;\n"
"      g_selectedComp = null;\n"
"      renderScreenTabs();\n"
"      renderGridConfig();\n"
"      renderEditorCanvas();\n"
"      updateInspector();\n"
"\n"
"    }\n"
"\n"
"    function addScreen() {\n"
"      const screen = { id: genScreenId(), name: '屏幕' + (g_layoutP0.screens.length + 1), grid: { cols: 3, rows: 3 }, components: [] };\n"
"      g_layoutP0.screens.push(screen);\n"
"      g_activeScreenId = screen.id;\n"
"      g_selectedComp = null;\n"
"      renderScreenTabs();\n"
"      renderGridConfig();\n"
"      renderEditorCanvas();\n"
"      updateInspector();\n"
"      showToast('已新增屏幕「' + screen.name + '」，从上方拖拽组件到画布进行编排');\n"
"    }\n"
"\n"
"    function renameScreen() {\n"
"      const screen = layoutActiveScreen();\n"
"      if (!screen) return;\n"
"      const newName = prompt('输入新的屏幕名称：', screen.name);\n"
"      if (newName === null) return;\n"
"      const trimmed = newName.trim();\n"
"      if (!trimmed) { showToast('名称不能为空', true); return; }\n"
"      screen.name = trimmed.slice(0, 48);\n"
"      renderScreenTabs();\n"
"      showToast('屏幕已重命名为「' + screen.name + '」');\n"
"    }\n"
"\n"
"    function deleteScreen() {\n"
"      if (!g_layoutP0.screens || g_layoutP0.screens.length <= 1) {\n"
"        showToast('至少需要保留一个屏幕', true);\n"
"        return;\n"
"      }\n"
"      const screen = layoutActiveScreen();\n"
"      if (!screen) return;\n"
"      if (!confirm('确定删除屏幕「' + screen.name + '」及其全部组件？')) return;\n"
"      g_layoutP0.screens.splice(g_layoutP0.screens.indexOf(screen), 1);\n"
"      if (g_layoutP0.default_screen === screen.id) g_layoutP0.default_screen = g_layoutP0.screens[0].id;\n"
"      g_activeScreenId = g_layoutP0.screens[0].id;\n"
"      g_selectedComp = null;\n"
"      renderScreenTabs();\n"
"      renderGridConfig();\n"
"      renderEditorCanvas();\n"
"      updateInspector();\n"
"\n"
"      showToast('屏幕已删除');\n"
"    }\n"
"\n"
"    function setDefaultScreen() {\n"
"      const screen = layoutActiveScreen();\n"
"      if (!screen) return;\n"
"      g_layoutP0.default_screen = screen.id;\n"
"      renderScreenTabs();\n"
"\n"
"      refreshDefaultPageDropdowns();\n"
"      // Persist BOTH halves of the default so the S1E actually boots here:\n"
"      //  - saveLayoutP0() writes default_screen into the device layout (drives\n"
"      //    the device's g_default_screen)\n"
"      //  - setAsDefaultPage(0, ...) writes default_page_type=0 to sys settings\n"
"      const idx = g_layoutP0.screens.findIndex(s => s.id === screen.id);\n"
"      setAsDefaultPage(0, \"\", `屏幕 ${screen.name || screen.id}${idx >= 0 ? ` (Page ${idx})` : ''}`);\n"
"      saveLayoutP0();\n"
"    }\n"
"\n"
"    // ---- Grid config ----\n"
"    function renderGridConfig() {\n"
"      const screen = layoutActiveScreen();\n"
"      if (!screen) return;\n"
"      const cols = screen.grid ? screen.grid.cols : 3;\n"
"      const rows = screen.grid ? screen.grid.rows : 3;\n"
"      const preset = (cols === 2 && rows === 2) ? '2x2' : (cols === 3 && rows === 3) ? '3x3' : (cols === 4 && rows === 4) ? '4x4' : (cols === 6 && rows === 6) ? '6x6' : 'custom';\n"
"      const sel = document.getElementById('gridPresetSelect');\n"
"      if (sel) sel.value = preset;\n"
"      const ci = document.getElementById('gridColsInput');\n"
"      const ri = document.getElementById('gridRowsInput');\n"
"      if (ci) ci.value = cols;\n"
"      if (ri) ri.value = rows;\n"
"      refreshScreenBgSelect();\n"
"    }\n"
"\n"
"    function refreshScreenBgSelect() {\n"
"      const sel = document.getElementById('screenBgSelect');\n"
"      if (!sel) return;\n"
"      const screen = layoutActiveScreen();\n"
"      const cur = (screen && screen.background) ? screen.background : '';\n"
"      sel.innerHTML = BUILTIN_BACKGROUNDS.map(b => '<option value=\"' + b.key + '\"' + (b.key === cur ? ' selected' : '') + '>' + b.name + '</option>').join('');\n"
"    }\n"
"\n"
"    function onScreenBgChange() {\n"
"      const sel = document.getElementById('screenBgSelect');\n"
"      const screen = layoutActiveScreen();\n"
"      if (!sel || !screen) return;\n"
"      screen.background = sel.value;\n"
"      renderEditorCanvas();\n"
"      showToast(screen.background ? '已选择背景图「' + sel.options[sel.selectedIndex].text + '」,点击 💾 保存并应用生效' : '已清除背景图,点击 💾 保存生效');\n"
"    }\n"
"\n"
"    function onGridPresetChange() {\n"
"      const sel = document.getElementById('gridPresetSelect');\n"
"      if (!sel || sel.value === 'custom') return;\n"
"      const parts = sel.value.split('x');\n"
"      applyGridSize(Number(parts[0]), Number(parts[1]));\n"
"    }\n"
"\n"
"    function onGridCustomChange() {\n"
"      const c = Math.max(1, Math.min(8, parseInt(document.getElementById('gridColsInput').value, 10) || 3));\n"
"      const r = Math.max(1, Math.min(8, parseInt(document.getElementById('gridRowsInput').value, 10) || 3));\n"
"      document.getElementById('gridColsInput').value = c;\n"
"      document.getElementById('gridRowsInput').value = r;\n"
"    }\n"
"\n"
"    function applyGridSize(c, r) {\n"
"      const screen = layoutActiveScreen();\n"
"      if (!screen) return;\n"
"      if (c === undefined || c === null) c = parseInt(document.getElementById('gridColsInput').value, 10) || 3;\n"
"      if (r === undefined || r === null) r = parseInt(document.getElementById('gridRowsInput').value, 10) || 3;\n"
"      c = Math.max(1, Math.min(8, c));\n"
"      r = Math.max(1, Math.min(8, r));\n"
"      if (!screen.grid) screen.grid = {};\n"
"      screen.grid.cols = c;\n"
"      screen.grid.rows = r;\n"
"      (screen.components || []).forEach(comp => clampCompToGrid(screen, comp));\n"
"      renderGridConfig();\n"
"      renderEditorCanvas();\n"
"      updateInspector();\n"
"\n"
"      showToast('已应用网格 ' + c + '×' + r);\n"
"    }\n"
"\n"
"    // ---- Palette drag & drop ----\n"
"    let g_dragType = null;\n"
"\n"
"    function onPaletteDragStart(e, type) {\n"
"      g_dragType = type;\n"
"      if (e.dataTransfer) {\n"
"        e.dataTransfer.effectAllowed = 'copy';\n"
"        try { e.dataTransfer.setData('text/plain', type); } catch (_) {}\n"
"      }\n"
"    }\n"
"\n"
"    function onPaletteClickAdd(type) {\n"
"      // Click-to-add: place at first free cell (placeComponentAt auto-scans & opens picker for entity).\n"
"      placeComponentAt(type, 0, 0);\n"
"    }\n"
"\n"
"    function getDropCellFromEvent(e) {\n"
"      const canvas = document.getElementById('editorCanvas');\n"
"      if (!canvas) return null;\n"
"      const rect = canvas.getBoundingClientRect();\n"
"      const x = (e.clientX || 0) - rect.left;\n"
"      const y = (e.clientY || 0) - rect.top;\n"
"      const screen = layoutActiveScreen();\n"
"      if (!screen) return null;\n"
"      return pxToGridCell(screen, x, y);\n"
"    }\n"
"\n"
"    function showDropHighlight(col, row) {\n"
"      const screen = layoutActiveScreen();\n"
"      const hl = document.getElementById('dropHighlight');\n"
"      if (!screen || !hl) return;\n"
"      const rect = compRectToPx(screen, col, row, 1, 1);\n"
"      hl.style.display = 'block';\n"
"      hl.style.left = rect.x + 'px';\n"
"      hl.style.top = rect.y + 'px';\n"
"      hl.style.width = rect.w + 'px';\n"
"      hl.style.height = rect.h + 'px';\n"
"    }\n"
"\n"
"    function hideDropHighlight() {\n"
"      const hl = document.getElementById('dropHighlight');\n"
"      if (hl) hl.style.display = 'none';\n"
"    }\n"
"\n"
"    function onCanvasDragOver(e) {\n"
"      e.preventDefault();\n"
"      if (e.dataTransfer) e.dataTransfer.dropEffect = 'copy';\n"
"      const cell = getDropCellFromEvent(e);\n"
"      if (cell) showDropHighlight(cell.col, cell.row);\n"
"    }\n"
"\n"
"    function onCanvasDrop(e) {\n"
"      e.preventDefault();\n"
"      hideDropHighlight();\n"
"      let type = (e.dataTransfer && e.dataTransfer.getData) ? e.dataTransfer.getData('text/plain') : '';\n"
"      if (!type) type = g_dragType;\n"
"      g_dragType = null;\n"
"      if (!type) return;\n"
"      const cell = getDropCellFromEvent(e);\n"
"      if (!cell) return;\n"
"      placeComponentAt(type, cell.col, cell.row);\n"
"    }\n"
"\n"
"    function placeComponentAt(type, col, row) {\n"
"      const screen = layoutActiveScreen();\n"
"      if (!screen) return;\n"
"      const m = layoutGridMetrics(screen);\n"
"      const w = (type === 'clock') ? 2 : 1;\n"
"      let h = 1;\n"
"      const fits = (c, r, ww, hh) => c + ww <= m.cols && r + hh <= m.rows &&\n"
"        !(screen.components || []).some(o => o.col < c + ww && o.col + o.w > c && o.row < r + hh && o.row + o.h > r);\n"
"      let nc = col, nr = row;\n"
"      if (!fits(col, row, w, h)) {\n"
"        let placed = false;\n"
"        // First try requested height\n"
"        for (let rr = 0; rr <= m.rows - h && !placed; rr++) {\n"
"          for (let cc = 0; cc <= m.cols - w; cc++) {\n"
"            if (fits(cc, rr, w, h)) { nc = cc; nr = rr; placed = true; break; }\n"
"          }\n"
"        }\n"
"        // If 1x2 didn't fit, try 1x1\n"
"        if (!placed && h > 1) {\n"
"          h = 1;\n"
"          for (let rr = 0; rr <= m.rows - h && !placed; rr++) {\n"
"            for (let cc = 0; cc <= m.cols - w; cc++) {\n"
"              if (fits(cc, rr, w, h)) { nc = cc; nr = rr; placed = true; break; }\n"
"            }\n"
"          }\n"
"        }\n"
"        if (!placed) { showToast('画布已满，无法放置更多组件（请先删除或缩小现有组件，或调大网格）', true); return; }\n"
"      }\n"
"      const comp = newComp(type);\n"
"      comp.col = nc; comp.row = nr; comp.w = w; comp.h = h;\n"
"      if (!Array.isArray(screen.components)) screen.components = [];\n"
"      screen.components.push(comp);\n"
"      renderEditorCanvas();\n"
"      renderScreenTabs();\n"
"      selectComponent(comp.id);\n"
"      if (type === 'entity') openLayoutEntityPicker();\n"
"    }\n"
"\n"
"    function deleteComponent() {\n"
"      const screen = layoutActiveScreen();\n"
"      if (!screen || !g_selectedComp) { showToast('请先选中要删除的组件', true); return; }\n"
"      const idx = (Array.isArray(screen.components) ? screen.components : []).findIndex(c => c.id === g_selectedComp);\n"
"      if (idx < 0) return;\n"
"      const comp = screen.components[idx];\n"
"      const label = (comp.type === 'entity') ? (comp.name || comp.entity_id || '实体组件') : (comp.type === 'feature' ? (comp.name || '功能入口') : ({ clock: '时钟', weather: '天气' }[comp.type] || comp.type));\n"
"      screen.components.splice(idx, 1);\n"
"      g_selectedComp = null;\n"
"      renderEditorCanvas();\n"
"      renderScreenTabs();\n"
"      updateInspector();\n"
"\n"
"      showToast('🗑️ 已删除组件: ' + label);\n"
"    }\n"
"\n"
"    // ---- Grid canvas rendering ----\n"
"    function renderGridOverlay() {\n"
"      const cv = document.getElementById('gridOverlay');\n"
"      if (!cv) return;\n"
"      const ctx = cv.getContext('2d');\n"
"      ctx.clearRect(0, 0, 480, 281);\n"
"      const screen = layoutActiveScreen();\n"
"      if (!screen) return;\n"
"      const m = layoutGridMetrics(screen);\n"
"      ctx.strokeStyle = 'rgba(56,189,248,0.28)';\n"
"      ctx.lineWidth = 1;\n"
"      ctx.beginPath();\n"
"      for (let i = 0; i <= m.cols; i++) {\n"
"        const x = Math.round(12 + i * (m.cellW + 12)) + 0.5;\n"
"        ctx.moveTo(x, 0); ctx.lineTo(x, 281);\n"
"      }\n"
"      for (let j = 0; j <= m.rows; j++) {\n"
"        const y = Math.round(12 + j * (m.cellH + 12)) + 0.5;\n"
"        ctx.moveTo(0, y); ctx.lineTo(480, y);\n"
"      }\n"
"      ctx.stroke();\n"
"    }\n"
"\n"
"    function compPreviewHtml(c, rect) {\n"
"      const labels = { clock: '🕒 时钟', weather: '⛅ 天气', entity: '🧩 实体', feature: '🔘 功能' };\n"
"      if (c.type === 'feature') {\n"
"        const name = c.name || (c.target || '功能');\n"
"        const glyph = c.icon || '';\n"
"        const bg = (c.options && c.options.bg && /^#[0-9a-fA-F]{6}$/.test(c.options.bg.trim()))\n"
"          ? c.options.bg.trim().toLowerCase() : '#14b8a6';\n"
"        return '<span class=\"comp-badge\">🔘 功能</span>' +\n"
"          '<div style=\"pointer-events:none;display:flex;flex-direction:column;align-items:center;justify-content:center;height:100%;padding:4px;\">' +\n"
"          '  <div style=\"width:42px;height:42px;border-radius:12px;background:' + bg + ';display:flex;align-items:center;justify-content:center;margin-bottom:6px;box-shadow:0 2px 8px rgba(0,0,0,0.35);\">' +\n"
"          '    <span style=\"font-size:22px;color:#0b1220;\">' + esc(glyph) + '</span>' +\n"
"          '  </div>' +\n"
"          '  <div style=\"font-size:13px;font-weight:600;color:#f8fafc;text-align:center;word-break:break-all;line-height:1.2;\">' + esc(name) + '</div>' +\n"
"          '</div>';\n"
"      }\n"
"      if (c.type === 'entity') {\n"
"        let name, icon;\n"
"        name = (c.name || (c.entity_id ? c.entity_id : '未绑定实体'));\n"
"        icon = c.icon || (c.domain === 'light' ? '💡' : (c.domain === 'cover' ? '🪟' : (c.domain === 'fan' ? '🌀' : (c.domain === 'climate' ? '❄️' : '🧩'))));\n"
"        const badge = '<span class=\"comp-badge\">' + (labels[c.type] || esc(c.type)) + '</span>';\n"
"        const rw = rect ? rect.w : 140;\n"
"        const rh = rect ? rect.h : 140;\n"
"        const isTallNarrow = (rw < 140 && rh >= 170);\n"
"        const isWide = (rw >= 160 && (rw / rh) >= 1.35);\n"
"        const showNm = (c.options && c.options.show_name !== undefined) ? !!c.options.show_name : true;\n"
"        const nameText = esc(name);\n"
"        const nameCol = (c.options && c.options.name_color && /^#[0-9a-fA-F]{6}$/.test(c.options.name_color.trim())) ? c.options.name_color.trim().toLowerCase() : '#f8fafc';\n"
"        const nameHtml = showNm\n"
"          ? '<div style=\"font-size:13px;font-weight:500;color:' + nameCol + ';text-align:center;word-break:break-all;line-height:1.2;max-width:100%;\">' + nameText + '</div>'\n"
"          : '';\n"
"        // Mirror the device: inline sub-controls (cover buttons / climate temp+chips / light\n"
"        // sliders / fan speed) are drawn ONLY when the editor's \"内联操作按钮\" (show_actions) is\n"
"        // checked AND tap mode allows sub-controls (直接开关=0 or 智能模式=2). Strict \"打开详情\"\n"
"        // (1) tiles are compact launcher cards, so no sub-controls — exactly like on the panel.\n"
"        const amPreview = c.options ? Number(c.options.action_mode || 0) : 0;\n"
"        const showActs = !!(c.options && c.options.show_actions) && (amPreview === 0 || amPreview === 2);\n"
"\n"
"        if (c.domain === 'cover' && showActs) {\n"
"          if (isTallNarrow) {\n"
"            return badge +\n"
"              '<div style=\"pointer-events:none;display:flex;flex-direction:column;justify-content:center;align-items:center;height:100%;padding:10px 8px;gap:10px;\">' +\n"
"              '  <div style=\"display:flex;flex-direction:column;align-items:center;margin-bottom:4px;\">' +\n"
"              '    <div style=\"width:34px;height:34px;border-radius:50%;background:#222e42;border:1px solid #2d3e58;display:flex;align-items:center;justify-content:center;margin-bottom:4px;\">' +\n"
"              '      <span style=\"font-size:15px;\">' + esc(icon) + '</span>' +\n"
"              '    </div>' +\n"
"              (showNm ? '    <div style=\"font-size:12px;font-weight:500;color:' + nameCol + ';text-align:center;line-height:1.2;\">' + nameText + '</div>' : '') +\n"
"              '  </div>' +\n"
"              '  <div style=\"display:flex;flex-direction:column;gap:8px;width:100%;\">' +\n"
"              '    <div style=\"background:#1e293b;border:1px solid #334155;border-radius:8px;text-align:center;padding:7px 0;font-size:13px;color:#cbd5e1;display:flex;align-items:center;justify-content:center;\">⇥ ⇤</div>' +\n"
"              '    <div style=\"background:#1e293b;border:1px solid #334155;border-radius:8px;text-align:center;padding:7px 0;font-size:13px;color:#cbd5e1;display:flex;align-items:center;justify-content:center;\">❚❚</div>' +\n"
"              '    <div style=\"background:#1e293b;border:1px solid #334155;border-radius:8px;text-align:center;padding:7px 0;font-size:13px;color:#cbd5e1;display:flex;align-items:center;justify-content:center;\">⇤ ⇥</div>' +\n"
"              '  </div>' +\n"
"              '</div>';\n"
"          }\n"
"          if (rw >= 140 && rh >= 65) {\n"
"            return badge +\n"
"              '<div style=\"pointer-events:none;display:flex;flex-direction:column;justify-content:space-between;height:100%;padding:8px 8px;\">' +\n"
"              '  <div style=\"display:flex;align-items:center;gap:6px;\">' +\n"
"              '    <div style=\"width:28px;height:28px;border-radius:50%;background:#222e42;border:1px solid #2d3e58;display:flex;align-items:center;justify-content:center;flex-shrink:0;\">' +\n"
"              '      <span style=\"font-size:14px;\">' + esc(icon) + '</span>' +\n"
"              '    </div>' +\n"
"              (showNm ? '    <div style=\"font-size:13px;font-weight:500;color:' + nameCol + ';overflow:hidden;text-overflow:ellipsis;white-space:nowrap;\">' + nameText + '</div>' : '') +\n"
"              '  </div>' +\n"
"              '  <div style=\"display:flex;gap:6px;width:100%;\">' +\n"
"              '    <div style=\"flex:1;background:#1e293b;border:1px solid #334155;border-radius:6px;text-align:center;padding:4px 0;font-size:12px;color:#cbd5e1;\">⇥ ⇤</div>' +\n"
"              '    <div style=\"flex:1;background:#1e293b;border:1px solid #334155;border-radius:6px;text-align:center;padding:4px 0;font-size:12px;color:#cbd5e1;\">❚❚</div>' +\n"
"              '    <div style=\"flex:1;background:#1e293b;border:1px solid #334155;border-radius:6px;text-align:center;padding:4px 0;font-size:12px;color:#cbd5e1;\">⇤ ⇥</div>' +\n"
"              '  </div>' +\n"
"              '</div>';\n"
"          }\n"
"        }\n"
"        if (c.domain === 'climate' && showActs && rw >= 160) {\n"
"          const showChips = (rh >= 160);\n"
"          const showSlider = (rh >= 120);\n"
"          return badge +\n"
"            '<div style=\"pointer-events:none;display:flex;flex-direction:column;justify-content:space-between;height:100%;padding:10px 10px;\">' +\n"
"            '  <div style=\"display:flex;align-items:center;justify-content:space-between;\">' +\n"
"            '    <div style=\"display:flex;align-items:center;gap:6px;\">' +\n"
"            '      <div style=\"width:30px;height:30px;border-radius:50%;background:#222e42;border:1px solid #2d3e58;display:flex;align-items:center;justify-content:center;flex-shrink:0;\">' +\n"
"            '        <span style=\"font-size:14px;\">' + esc(icon) + '</span>' +\n"
"            '      </div>' +\n"
"            (showNm ? '      <div style=\"font-size:13px;font-weight:500;color:' + nameCol + ';\">' + nameText + '</div>' : '') +\n"
"            '    </div>' +\n"
"            '    <div style=\"width:36px;height:20px;border-radius:10px;background:#0284c7;border:1px solid #38bdf8;\"></div>' +\n"
"            '  </div>' +\n"
"            '  <div style=\"display:flex;align-items:center;justify-content:center;gap:14px;margin:auto 0;\">' +\n"
"            '    <div style=\"width:40px;height:32px;background:#1e293b;border:1px solid #334155;border-radius:8px;display:flex;align-items:center;justify-content:center;color:#fff;\">−</div>' +\n"
"            '    <div style=\"font-size:24px;font-weight:700;color:#38bdf8;\">26°</div>' +\n"
"            '    <div style=\"width:40px;height:32px;background:#1e293b;border:1px solid #334155;border-radius:8px;display:flex;align-items:center;justify-content:center;color:#fff;\">+</div>' +\n"
"            '  </div>' +\n"
"            (showSlider ?\n"
"            '  <div style=\"margin:4px 0;background:#1e293b;height:12px;border-radius:6px;position:relative;border:1px solid #334155;\">' +\n"
"            '    <div style=\"background:#38bdf8;width:50%;height:100%;border-radius:6px;\"></div>' +\n"
"            '  </div>' : '') +\n"
"            (showChips ?\n"
"            '  <div style=\"display:flex;gap:4px;width:100%;margin-bottom:2px;\">' +\n"
"            '    <div style=\"flex:1;background:#2563eb;border:1px solid #60a5fa;border-radius:6px;text-align:center;padding:3px 0;font-size:11px;color:#fff;\">制冷</div>' +\n"
"            '    <div style=\"flex:1;background:#1e293b;border:1px solid #334155;border-radius:6px;text-align:center;padding:3px 0;font-size:11px;color:#cbd5e1;\">制热</div>' +\n"
"            '    <div style=\"flex:1;background:#1e293b;border:1px solid #334155;border-radius:6px;text-align:center;padding:3px 0;font-size:11px;color:#cbd5e1;\">送风</div>' +\n"
"            '    <div style=\"flex:1;background:#1e293b;border:1px solid #334155;border-radius:6px;text-align:center;padding:3px 0;font-size:11px;color:#cbd5e1;\">除湿</div>' +\n"
"            '  </div>' : '') +\n"
"            '</div>';\n"
"        }\n"
"        if (c.domain === 'fan' && showActs && rw >= 160) {\n"
"          const isLarge = (rh >= 160);\n"
"          return badge +\n"
"            '<div style=\"pointer-events:none;display:flex;flex-direction:column;justify-content:space-between;height:100%;padding:10px 10px;\">' +\n"
"            '  <div style=\"display:flex;align-items:center;justify-content:space-between;\">' +\n"
"            '    <div style=\"display:flex;align-items:center;gap:6px;\">' +\n"
"            '      <div style=\"width:30px;height:30px;border-radius:50%;background:#222e42;border:1px solid #2d3e58;display:flex;align-items:center;justify-content:center;flex-shrink:0;\">' +\n"
"            '        <span style=\"font-size:14px;\">' + esc(icon) + '</span>' +\n"
"            '      </div>' +\n"
"            '      <div style=\"font-size:13px;font-weight:500;color:#f8fafc;max-width:' + (rw - 100) + 'px;overflow:hidden;text-overflow:ellipsis;white-space:nowrap;\">' + esc(name) + '</div>' +\n"
"            '    </div>' +\n"
"            '    <div style=\"width:36px;height:20px;border-radius:10px;background:#0284c7;border:1px solid #38bdf8;\"></div>' +\n"
"            '  </div>' +\n"
"            (isLarge ? '<div style=\"font-size:11px;color:#38bdf8;text-align:center;margin-top:auto;\">⚡ 风速: 75%</div>' : '') +\n"
"            '  <div style=\"margin:auto 0;background:#1e293b;height:12px;border-radius:6px;position:relative;border:1px solid #334155;\">' +\n"
"            '    <div style=\"background:#38bdf8;width:75%;height:100%;border-radius:6px;\"></div>' +\n"
"            '  </div>' +\n"
"            (rh >= 120 ?\n"
"            '  <div style=\"display:flex;gap:4px;width:100%;margin-bottom:2px;\">' +\n"
"            '    <div style=\"flex:1;background:#1e293b;border:1px solid #334155;border-radius:6px;text-align:center;padding:4px 0;font-size:11px;color:#cbd5e1;\">25%</div>' +\n"
"            '    <div style=\"flex:1;background:#1e293b;border:1px solid #334155;border-radius:6px;text-align:center;padding:4px 0;font-size:11px;color:#cbd5e1;\">50%</div>' +\n"
"            '    <div style=\"flex:1;background:#2563eb;border:1px solid #60a5fa;border-radius:6px;text-align:center;padding:4px 0;font-size:11px;color:#fff;\">75%</div>' +\n"
"            '    <div style=\"flex:1;background:#1e293b;border:1px solid #334155;border-radius:6px;text-align:center;padding:4px 0;font-size:11px;color:#cbd5e1;\">100%</div>' +\n"
"            '  </div>' : '') +\n"
"            '</div>';\n"
"        }\n"
"        if (c.domain === 'light' && showActs && rw >= 130 && rh >= 100) {\n"
"          // Level 2/3 inline sliders — device draws brightness (+CCT) or speed slider when the\n"
"          // tile has vertical room; chips row only on genuinely large tiles. Mock mirrors gating.\n"
"          const headName = showNm\n"
"            ? '    <div style=\"font-size:13px;font-weight:500;color:' + nameCol + ';overflow:hidden;text-overflow:ellipsis;white-space:nowrap;\">' + nameText + '</div>'\n"
"            : '';\n"
"          const sliderBar = function (label, fillPct, c1, c2) {\n"
"            return '    <div style=\"display:flex;align-items:center;gap:6px;\">' +\n"
"              '      <span style=\"width:22px;font-size:10px;color:#94a3b8;text-align:right;flex-shrink:0;\">' + label + '</span>' +\n"
"              '      <div style=\"flex:1;height:12px;border-radius:6px;background:#0f172a;border:1px solid #334155;position:relative;overflow:hidden;\">' +\n"
"              '        <div style=\"position:absolute;left:0;top:0;bottom:0;width:' + fillPct + '%;background:linear-gradient(90deg,' + c1 + ',' + c2 + ');\"></div>' +\n"
"              '      </div>' +\n"
"              '    </div>';\n"
"          };\n"
"          const isLight = (c.domain === 'light');\n"
"          // Device chips need avail_w>=160 and (light: avail_h>=100 / fan: avail_h>=60).\n"
"          // Non-wide header ≈62px + paddings -> ~90px lost to header; wide header ≈36px -> ~64px.\n"
"          const chipMinH = isLight ? 190 : 150;\n"
"          const chipOk = (rw >= 180) && (rh >= chipMinH || (isWide && rh >= chipMinH - 26));\n"
"          let chipsHtml = '';\n"
"          if (chipOk) {\n"
"            if (isLight) {\n"
"              chipsHtml = '    <div style=\"display:flex;gap:4px;width:100%;\">' +\n"
"                '      <div style=\"flex:1;background:#1e293b;border:1px solid #38bdf8;border-radius:6px;text-align:center;padding:3px 0;font-size:11px;color:#fff;\">白光</div>' +\n"
"                '      <div style=\"flex:1;background:#1e293b;border:1px solid #334155;border-radius:6px;text-align:center;padding:3px 0;font-size:11px;color:#cbd5e1;\">暖光</div>' +\n"
"                '      <div style=\"flex:1;background:#1e293b;border:1px solid #334155;border-radius:6px;text-align:center;padding:3px 0;font-size:11px;color:#cbd5e1;\">夜灯</div>' +\n"
"                '      <div style=\"flex:1;background:#1e293b;border:1px solid #334155;border-radius:6px;text-align:center;padding:3px 0;font-size:11px;color:#cbd5e1;\">彩光</div>' +\n"
"                '    </div>';\n"
"            } else {\n"
"              chipsHtml = '    <div style=\"display:flex;gap:4px;width:100%;\">' +\n"
"                '      <div style=\"flex:1;background:#1e293b;border:1px solid #38bdf8;border-radius:6px;text-align:center;padding:3px 0;font-size:11px;color:#fff;\">低速</div>' +\n"
"                '      <div style=\"flex:1;background:#1e293b;border:1px solid #334155;border-radius:6px;text-align:center;padding:3px 0;font-size:11px;color:#cbd5e1;\">中速</div>' +\n"
"                '      <div style=\"flex:1;background:#1e293b;border:1px solid #334155;border-radius:6px;text-align:center;padding:3px 0;font-size:11px;color:#cbd5e1;\">高速</div>' +\n"
"                '      <div style=\"flex:1;background:#1e293b;border:1px solid #334155;border-radius:6px;text-align:center;padding:3px 0;font-size:11px;color:#cbd5e1;\">自动</div>' +\n"
"                '    </div>';\n"
"            }\n"
"          }\n"
"          let body = '';\n"
"          if (isLight) {\n"
"            body = sliderBar('亮度', 72, '#fbbf24', '#f59e0b');\n"
"            // Device shows the CCT (color-temp) second slider only when avail_h>=60:\n"
"            // wide cards reach that at ~124px tall, centered cards at ~150px.\n"
"            const hasCct = (rh >= 150) || (isWide && rh >= 124);\n"
"            if (hasCct) body += sliderBar('色温', 40, '#7dd3fc', '#0ea5e9');\n"
"          } else {\n"
"            body = sliderBar('风速', 55, '#22d3ee', '#0ea5e9');\n"
"          }\n"
"          return badge +\n"
"            '<div style=\"pointer-events:none;display:flex;flex-direction:column;justify-content:center;height:100%;padding:8px 10px;gap:7px;\">' +\n"
"            '  <div style=\"display:flex;align-items:center;gap:6px;justify-content:space-between;margin-bottom:2px;\">' +\n"
"            '    <div style=\"display:flex;align-items:center;gap:6px;min-width:0;\">' +\n"
"            '      <div style=\"width:30px;height:30px;border-radius:50%;background:#222e42;border:1px solid #2d3e58;display:flex;align-items:center;justify-content:center;flex-shrink:0;\">' +\n"
"            '        <span style=\"font-size:14px;\">' + esc(icon) + '</span>' +\n"
"            '      </div>' +\n"
"            headName +\n"
"            '    </div>' +\n"
"            (rw >= 180\n"
"              ? '    <div style=\"width:40px;height:20px;border-radius:10px;background:#0284c7;border:1px solid #38bdf8;flex-shrink:0;\"></div>'\n"
"              : '') +\n"
"            '  </div>' +\n"
"            body +\n"
"            chipsHtml +\n"
"            '</div>';\n"
"        }\n"
"        if (rw >= 180 || isWide) {\n"
"          return badge +\n"
"            '<div style=\"pointer-events:none;display:flex;align-items:center;justify-content:flex-start;height:100%;padding:6px 10px;gap:8px;\">' +\n"
"            '  <div style=\"width:32px;height:32px;border-radius:50%;background:#222e42;border:1px solid #2d3e58;display:flex;align-items:center;justify-content:center;flex-shrink:0;\">' +\n"
"            '    <span style=\"font-size:15px;\">' + esc(icon) + '</span>' +\n"
"            '  </div>' +\n"
"            (showNm ? '  <div style=\"font-size:13px;font-weight:500;color:' + nameCol + ';overflow:hidden;text-overflow:ellipsis;white-space:nowrap;\">' + nameText + '</div>' : '') +\n"
"            '</div>';\n"
"        }\n"
"        return badge +\n"
"          '<div style=\"pointer-events:none;display:flex;flex-direction:column;align-items:center;justify-content:center;height:100%;padding:4px;\">' +\n"
"          '  <div style=\"width:36px;height:36px;border-radius:50%;background:#222e42;border:1px solid #2d3e58;display:flex;align-items:center;justify-content:center;margin-bottom:6px;\">' +\n"
"          '    <span style=\"font-size:16px;\">' + esc(icon) + '</span>' +\n"
"          '  </div>' +\n"
"          nameHtml +\n"
"          '</div>';\n"
"      }\n"
"      const badge = '<span class=\"comp-badge\">' + (labels[c.type] || esc(c.type)) + '</span>';\n"
"      return badge + '<div style=\"pointer-events:none;font-size:12px;color:#94a3b8;display:flex;align-items:center;justify-content:center;height:100%;\">' + c.w + '×' + c.h + '</div>';\n"
"    }\n"
"\n"
"    function resizeHandleHtml(compId) {\n"
"      const dirs = ['se', 'sw', 'ne', 'nw'];\n"
"      let html = '';\n"
"      for (let i = 0; i < dirs.length; i++) {\n"
"        const d = dirs[i];\n"
"        html += '<div class=\"resize-handle handle-' + d + '\" onpointerdown=\"startGridResize(\\'' + compId + '\\', \\'' + d + '\\', event)\" onmousedown=\"startGridResize(\\'' + compId + '\\', \\'' + d + '\\', event)\" ontouchstart=\"startGridResize(\\'' + compId + '\\', \\'' + d + '\\', event)\"></div>';\n"
"      }\n"
"      return html;\n"
"    }\n"
"\n"
"    function renderEditorCanvas() {\n"
"      const canvas = document.getElementById('editorCanvas');\n"
"      if (!canvas) return;\n"
"      canvas.querySelectorAll('.editor-comp').forEach(el => el.remove());\n"
"      renderGridOverlay();\n"
"      const screen = layoutActiveScreen();\n"
"      if (!screen) return;\n"
"      // wallpaper preview: show the built-in bg image on the canvas; hide the live\n"
"      // device screenshot layer while a background is set (it would double-up).\n"
"      const bgKey = screen.background ? String(screen.background) : '';\n"
"      if (bgKey) {\n"
"        canvas.style.backgroundImage = \"url('bg/\" + bgKey + \".png')\";\n"
"        canvas.style.backgroundSize = '100% 100%';\n"
"        canvas.style.backgroundRepeat = 'no-repeat';\n"
"      } else {\n"
"        canvas.style.backgroundImage = '';\n"
"      }\n"
"      const bgImg = document.getElementById('editorBgImg');\n"
"      if (bgImg) bgImg.style.display = bgKey ? 'none' : '';\n"
"      const comps = Array.isArray(screen.components) ? screen.components : [];\n"
"      comps.forEach(c => {\n"
"        clampCompToGrid(screen, c);\n"
"        const rect = compRectToPx(screen, c.col, c.row, c.w, c.h);\n"
"        const el = document.createElement('div');\n"
"        el.className = 'editor-comp' + (g_selectedComp === c.id ? ' active' : '');\n"
"        el.setAttribute('data-comp-id', c.id);\n"
"        el.style.left = rect.x + 'px';\n"
"        el.style.top = rect.y + 'px';\n"
"        el.style.width = rect.w + 'px';\n"
"        el.style.height = rect.h + 'px';\n"
"        el.style.zIndex = '2';\n"
"        el.style.borderRadius = '14px';\n"
"        // apply user-configured bg/border/bg_image so editor preview matches device rendering\n"
"        const copts = c.options || {};\n"
"        const isFrameless = (c.type === 'clock' || c.type === 'weather');\n"
"        if (copts.bg) el.style.background = copts.bg;\n"
"        else if (!copts.bg_image) {\n"
"          el.style.background = isFrameless ? 'transparent' : '#141c2b';\n"
"        }\n"
"        if (copts.border) el.style.border = '2px solid ' + copts.border;\n"
"        else {\n"
"          el.style.border = isFrameless ? '1px dashed rgba(255,255,255,0.18)' : '1px solid #253347';\n"
"        }\n"
"        const bgImgKey = copts.bg_image ? String(copts.bg_image) : '';\n"
"        if (bgImgKey) {\n"
"          // built-in art -> bg/<key>_nor.png (mirrored from theme dir); upload -> bg/<filename>\n"
"          const imgUrl = (bgImgKey.indexOf('up:') === 0) ? ('bg/' + bgImgKey.slice(3)) : ('bg/' + bgImgKey + '_nor.png');\n"
"          el.style.backgroundImage = \"url('\" + imgUrl + \"')\";\n"
"          el.style.backgroundSize = 'cover';\n"
"          el.style.backgroundPosition = 'center';\n"
"          el.style.backgroundRepeat = 'no-repeat';\n"
"        }\n"
"        el.innerHTML = compPreviewHtml(c, rect) + resizeHandleHtml(c.id);\n"
"        el.addEventListener('pointerdown', (ev) => onCompPointerDown(c.id, ev));\n"
"        el.addEventListener('mousedown', (ev) => onCompPointerDown(c.id, ev));\n"
"        el.addEventListener('touchstart', (ev) => onCompPointerDown(c.id, ev), { passive: false });\n"
"        el.addEventListener('click', (ev) => { ev.stopPropagation(); selectComponent(c.id, ev); });\n"
"        canvas.appendChild(el);\n"
"      });\n"
"      // keep selection valid & inspector inputs in sync\n"
"      if (g_selectedComp) {\n"
"        const comp = findCompById(g_selectedComp);\n"
"        const badge = document.getElementById('canvasCoordsBadge');\n"
"        if (comp && badge) badge.innerText = '选中: ' + comp.id + ' [' + comp.col + ', ' + comp.row + '] ' + comp.w + '×' + comp.h + '格';\n"
"        syncInspectorInputs();\n"
"      }\n"
"    }\n"
"\n"
"    function syncInspectorInputs() {\n"
"      const comp = g_selectedComp ? findCompById(g_selectedComp) : null;\n"
"      if (!comp) return;\n"
"      const colInp = document.getElementById('inpCompCol');\n"
"      const rowInp = document.getElementById('inpCompRow');\n"
"      const wInp = document.getElementById('inpCompW');\n"
"      const hInp = document.getElementById('inpCompH');\n"
"      if (colInp) colInp.value = comp.col;\n"
"      if (rowInp) rowInp.value = comp.row;\n"
"      if (wInp) wInp.value = comp.w;\n"
"      if (hInp) hInp.value = comp.h;\n"
"    }\n"
"\n"
"    function selectComponent(compId, e) {\n"
"      if (e) e.stopPropagation();\n"
"      g_selectedComp = compId;\n"
"      document.querySelectorAll('.editor-comp').forEach(c => c.classList.remove('active'));\n"
"      const el = document.querySelector('.editor-comp[data-comp-id=\"' + compId + '\"]');\n"
"      if (el) el.classList.add('active');\n"
"      updateInspector();\n"
"    }\n"
"\n"
"    function updateInspector() {\n"
"      const form = document.getElementById('inspectorForm');\n"
"      const comp = g_selectedComp ? findCompById(g_selectedComp) : null;\n"
"      const title = document.getElementById('inspectorTitle');\n"
"      const tag = document.getElementById('inspectorCompTag');\n"
"      if (!comp) {\n"
"        if (title) title.innerText = '🛠️ 组件属性配置';\n"
"        if (tag) tag.innerText = '请点击画布中的组件，或从此处添加组件';\n"
"        if (form) form.style.display = 'none';\n"
"        const badge = document.getElementById('canvasCoordsBadge');\n"
"        if (badge) badge.innerText = '未选中组件';\n"
"        return;\n"
"      }\n"
"      if (title) title.innerText = '🛠️ 属性: ' + comp.type.toUpperCase() + ' (' + comp.id + ')';\n"
"      if (tag) tag.innerText = comp.col + ',' + comp.row + ' · ' + comp.w + '×' + comp.h + '格';\n"
"      if (form) form.style.display = 'block';\n"
"\n"
"      // Style select\n"
"      const selStyle = document.getElementById('compStyleSelect');\n"
"      if (selStyle && selStyle.parentElement) {\n"
"        selStyle.parentElement.style.display = (comp.type === 'entity' || comp.type === 'feature') ? 'none' : 'block';\n"
"      }\n"
"      selStyle.innerHTML = '';\n"
"      if (comp.type === 'clock') {\n"
"        selStyle.innerHTML = '<option value=\"digital_minimal\">极简轻量数字 (Stock Digital Minimal)</option><option value=\"digital_card_2_4\">原厂主题 2×4 磁贴数字 (Theme 2x4)</option><option value=\"digital_card\">玻璃磨砂卡片 (Digital Glass Card)</option><option value=\"analog_clock\">原厂机械指针表盘 (Stock Analog Dial)</option>';\n"
"      } else if (comp.type === 'weather') {\n"
"        selStyle.innerHTML = '<option value=\"stock_illustrated\">原厂艺术图鉴 + 实时温度 (Stock Illustrated)</option><option value=\"weather_capsule\">动态极光玻璃胶囊 (Weather Capsule)</option><option value=\"weather_compact\">紧凑无边框行 (Weather Compact)</option>';\n"
"      } else {\n"
"        selStyle.innerHTML = '<option value=\"\">默认</option>';\n"
"      }\n"
"      selStyle.value = comp.style || (selStyle.options[0] ? selStyle.options[0].value : '');\n"
"\n"
"      // Group visibility\n"
"      const entGrp = document.getElementById('entityGroup');\n"
"      const featGrp = document.getElementById('featureGroup');\n"
"      if (entGrp) entGrp.style.display = (comp.type === 'entity') ? 'block' : 'none';\n"
"      if (featGrp) featGrp.style.display = (comp.type === 'feature') ? 'block' : 'none';\n"
"      if (comp.type === 'entity') fillEntityForm(comp);\n"
"      if (comp.type === 'feature') fillFeatureForm(comp);\n"
"      syncInspectorInputs();\n"
"    }\n"
"\n"
"    // ---- Feature form (intercom 功能入口) ----\n"
"    function fillFeatureForm(comp) {\n"
"      const nameInp = document.getElementById('featNameInput');\n"
"      if (nameInp) nameInp.value = comp.name || '';\n"
"      const tSel = document.getElementById('featTargetSelect');\n"
"      if (tSel) tSel.value = comp.target || 'talk';\n"
"      const iconInp = document.getElementById('featIconInput');\n"
"      if (iconInp) iconInp.value = comp.icon || '';\n"
"      const o = comp.options || {};\n"
"      const bgv = (o.bg || '').trim();\n"
"      const bgColor = document.getElementById('featBgColor');\n"
"      const bgHex = document.getElementById('featBgHex');\n"
"      if (bgColor && bgHex) {\n"
"        if (/^#[0-9a-fA-F]{6}$/.test(bgv)) { bgColor.value = bgv.toLowerCase(); bgHex.value = bgv.toLowerCase(); }\n"
"        else { bgColor.value = '#38bdf8'; bgHex.value = '#38bdf8'; }\n"
"      }\n"
"    }\n"
"\n"
"    function onFeatureFieldChange() {\n"
"      const comp = g_selectedComp ? findCompById(g_selectedComp) : null;\n"
"      if (!comp || comp.type !== 'feature') return;\n"
"      comp.name = document.getElementById('featNameInput').value.trim();\n"
"      comp.target = document.getElementById('featTargetSelect').value;\n"
"      comp.icon = document.getElementById('featIconInput').value;\n"
"      if (!comp.options) comp.options = {};\n"
"      const bgv = document.getElementById('featBgHex').value.trim();\n"
"      comp.options.bg = /^#[0-9a-fA-F]{6}$/.test(bgv) ? bgv.toLowerCase() : ((comp.options.bg || '').length ? comp.options.bg : '');\n"
"      renderEditorCanvas();\n"
"      renderScreenTabs();\n"
"    }\n"
"\n"
"    function syncFeatBgHex() {\n"
"      const bgColor = document.getElementById('featBgColor');\n"
"      const bgHex = document.getElementById('featBgHex');\n"
"      if (bgColor && bgHex) bgHex.value = bgColor.value.toLowerCase();\n"
"    }\n"
"    function syncFeatBgColor() {\n"
"      const bgColor = document.getElementById('featBgColor');\n"
"      const bgHex = document.getElementById('featBgHex');\n"
"      if (bgColor && bgHex) bgColor.value = bgHex.value.toLowerCase();\n"
"    }\n"
"\n"
"    // ---- Entity form ----\n"
"    function fillEntityForm(comp) {\n"
"      const domSel = document.getElementById('entityDomainSelect');\n"
"      if (domSel) domSel.value = comp.domain || 'light';\n"
"      const idInp = document.getElementById('entityIdInput');\n"
"      if (idInp) idInp.value = comp.entity_id || '';\n"
"      const nameInp = document.getElementById('entityNameInput');\n"
"      if (nameInp) nameInp.value = comp.name || '';\n"
"      const iconInp = document.getElementById('entityIconInput');\n"
"      if (iconInp) iconInp.value = comp.icon || '';\n"
"      buildEntityIconPicker(comp.icon || '');\n"
"      const opts = comp.options || {};\n"
"      const bgEnable = document.getElementById('entityBgEnable');\n"
"      const bgColor = document.getElementById('entityBgColor');\n"
"      const bgHex = document.getElementById('entityBgHex');\n"
"      const bgv = (opts.bg || '').trim();\n"
"      if (bgEnable && bgColor && bgHex) {\n"
"        if (/^#[0-9a-fA-F]{6}$/.test(bgv)) {\n"
"          bgEnable.checked = true;\n"
"          bgColor.value = bgv.toLowerCase();\n"
"          bgHex.value = bgv.toLowerCase();\n"
"        } else {\n"
"          bgEnable.checked = false;\n"
"          bgHex.value = '';\n"
"        }\n"
"      }\n"
"      const borderEnable = document.getElementById('entityBorderEnable');\n"
"      const borderColor = document.getElementById('entityBorderColor');\n"
"      const borderHex = document.getElementById('entityBorderHex');\n"
"      const borderV = (opts.border || '').trim();\n"
"      if (borderEnable && borderColor && borderHex) {\n"
"        if (/^#[0-9a-fA-F]{6}$/.test(borderV)) {\n"
"          borderEnable.checked = true;\n"
"          borderColor.value = borderV.toLowerCase();\n"
"          borderHex.value = borderV.toLowerCase();\n"
"        } else {\n"
"          borderEnable.checked = false;\n"
"          borderHex.value = '';\n"
"        }\n"
"      }\n"
"      const nameColorEnable = document.getElementById('entityNameColorEnable');\n"
"      const nameColorEl = document.getElementById('entityNameColor');\n"
"      const nameHex = document.getElementById('entityNameHex');\n"
"      const nameColorV = (opts.name_color || '').trim();\n"
"      if (nameColorEnable && nameColorEl && nameHex) {\n"
"        if (/^#[0-9a-fA-F]{6}$/.test(nameColorV)) {\n"
"          nameColorEnable.checked = true;\n"
"          nameColorEl.value = nameColorV.toLowerCase();\n"
"          nameHex.value = nameColorV.toLowerCase();\n"
"        } else {\n"
"          nameColorEnable.checked = false;\n"
"          nameHex.value = '';\n"
"        }\n"
"      }\n"
"      refreshEntityBgImagePicker();\n"
"      const am = (opts.action_mode === undefined || opts.action_mode === null) ? 0 : Number(opts.action_mode);\n"
"      document.querySelectorAll('input[name=\"entityActionMode\"]').forEach(r => { r.checked = (Number(r.value) === am); });\n"
"      const showActs = document.getElementById('entityShowActions');\n"
"      if (showActs) showActs.checked = !!opts.show_actions;\n"
"      const showName = document.getElementById('entityShowName');\n"
"      if (showName) showName.checked = (opts.show_name === undefined || opts.show_name) ? true : !!opts.show_name;\n"
"      const stateBorder = document.getElementById('entityStateBorder');\n"
"      if (stateBorder) stateBorder.checked = !!opts.state_border;\n"
"    }\n"
"\n"
"\n"
"    function onEntityFieldChange() {\n"
"      const comp = g_selectedComp ? findCompById(g_selectedComp) : null;\n"
"      if (!comp || comp.type !== 'entity') return;\n"
"      comp.domain = document.getElementById('entityDomainSelect').value;\n"
"      comp.entity_id = document.getElementById('entityIdInput').value.trim();\n"
"      comp.name = document.getElementById('entityNameInput').value.trim();\n"
"      comp.icon = document.getElementById('entityIconInput').value.trim();\n"
"      if (!comp.options) comp.options = {};\n"
"      const amInput = document.querySelector('input[name=\"entityActionMode\"]:checked');\n"
"      comp.options.action_mode = amInput ? Number(amInput.value) : 0;\n"
"      comp.options.show_actions = document.getElementById('entityShowActions').checked ? 1 : 0;\n"
"      const showNameEl = document.getElementById('entityShowName');\n"
"      comp.options.show_name = (showNameEl && !showNameEl.checked) ? 0 : 1;\n"
"      const stateBorderEl = document.getElementById('entityStateBorder');\n"
"      comp.options.state_border = (stateBorderEl && stateBorderEl.checked) ? 1 : 0;\n"
"      // 动作预设/自定义动作服务已移除 (动作预设暂未启用): retire any legacy values so old configs\n"
"      // can't leave stale action lists on device. Device side falls back to default per-domain keys.\n"
"      comp.options.actions = [];\n"
"      // motor_layout / show_light / light_entity_id no longer have editor UI (电机方向由瓦片宽高自动适配;\n"
"      // 晾衣架附加灯按钮已移除). Retire any legacy values so old configs can't leave orphan buttons on device.\n"
"      comp.options.motor_layout = 0;\n"
"      comp.options.show_light = 0;\n"
"      comp.options.light_entity_id = '';\n"
"      const bgEnable = document.getElementById('entityBgEnable');\n"
"      let bgv = '';\n"
"      if (bgEnable && bgEnable.checked) {\n"
"        const hexInp = document.getElementById('entityBgHex');\n"
"        let v = (hexInp ? hexInp.value : '').trim();\n"
"        if (!/^#[0-9a-fA-F]{6}$/.test(v)) {\n"
"          const colorInp = document.getElementById('entityBgColor');\n"
"          if (colorInp && colorInp.value) v = colorInp.value;\n"
"        }\n"
"        if (/^#[0-9a-fA-F]{6}$/.test(v)) bgv = v.toLowerCase();\n"
"      }\n"
"      comp.options.bg = bgv;\n"
"      const borderEnable = document.getElementById('entityBorderEnable');\n"
"      let borderv = '';\n"
"      if (borderEnable && borderEnable.checked) {\n"
"        const hexInp = document.getElementById('entityBorderHex');\n"
"        let v = (hexInp ? hexInp.value : '').trim();\n"
"        if (!/^#[0-9a-fA-F]{6}$/.test(v)) {\n"
"          const colorInp = document.getElementById('entityBorderColor');\n"
"          if (colorInp && colorInp.value) v = colorInp.value;\n"
"        }\n"
"        if (/^#[0-9a-fA-F]{6}$/.test(v)) borderv = v.toLowerCase();\n"
"      }\n"
"      comp.options.border = borderv;\n"
"      const nameColorEnable = document.getElementById('entityNameColorEnable');\n"
"      let nameColorv = '';\n"
"      if (nameColorEnable && nameColorEnable.checked) {\n"
"        const hexInp = document.getElementById('entityNameHex');\n"
"        let v = (hexInp ? hexInp.value : '').trim();\n"
"        if (!/^#[0-9a-fA-F]{6}$/.test(v)) {\n"
"          const colorInp = document.getElementById('entityNameColor');\n"
"          if (colorInp && colorInp.value) v = colorInp.value;\n"
"        }\n"
"        if (/^#[0-9a-fA-F]{6}$/.test(v)) nameColorv = v.toLowerCase();\n"
"      }\n"
"      comp.options.name_color = nameColorv;\n"
"      // bg_image is committed directly by the custom bg-image picker (see toggleBgImageList); no re-sync here.\n"
"      renderEditorCanvas();\n"
"      renderScreenTabs();\n"
"    }\n"
"\n"
"    // ── Custom bg-image dropdown: inline per-option thumbnails + hover big-preview + ratios ──\n"
"    function bgImageLabelFor(key) {\n"
"      if (!key) return '无 (用背景颜色/透明)';\n"
"      if (key.indexOf('up:') === 0) return '📄 我的上传: ' + key.slice(3);\n"
"      if (key.indexOf('lay_') === 0) {\n"
"        const m = /^lay_(.+)_(\\d+)$/.exec(key);\n"
"        if (m) return '🟦 Aqara ' + m[1].toUpperCase() + ' 第' + m[2] + '块 · ' + layoutTileRatio(key);\n"
"        return '🟦 ' + key;\n"
"      }\n"
"      const b = BUILTIN_ENTITY_BG.find(x => x.key === key);\n"
"      return b ? b.name : key;\n"
"    }\n"
"\n"
"    function refreshEntityBgImagePicker() {\n"
"      const comp = g_selectedComp ? findCompById(g_selectedComp) : null;\n"
"      const list = document.getElementById('entityBgImageList');\n"
"      const uploadRow = document.getElementById('entityBgImageUploadRow');\n"
"      if (!list) return;\n"
"      const cur = (comp && comp.options && comp.options.bg_image) ? String(comp.options.bg_image) : '';\n"
"\n"
"      const btnThumb = document.getElementById('entityBgImageBtnThumb');\n"
"      const btnLabel = document.getElementById('entityBgImageBtnLabel');\n"
"      if (btnThumb) { btnThumb.src = bgImageThumbUrl(cur); btnThumb.style.visibility = cur ? 'visible' : 'hidden'; }\n"
"      if (btnLabel) btnLabel.textContent = bgImageLabelFor(cur);\n"
"      if (uploadRow) uploadRow.style.display = 'none';\n"
"\n"
"      const rows = [{ v: '', label: '无 (用背景颜色/透明)', g: '' }];\n"
"      for (const b of BUILTIN_ENTITY_BG) rows.push({ v: b.key, label: b.name, g: '🖼️ 内置卡片图 (开/关两态)' });\n"
"      for (const tpl of LAYOUT_TILE_BG) for (const n of tpl[1]) {\n"
"        const k = layoutTileBgKey(tpl[0], n);\n"
"        rows.push({ v: k, label: tpl[0].toUpperCase() + ' 第' + n + '块', g: '📐 Aqara 布局模板 (瓦片比例)', ratio: layoutTileRatio(k) });\n"
"      }\n"
"      if (cur.indexOf('up:') === 0) rows.push({ v: cur, label: '📄 当前: ' + cur.slice(3), g: '📤 我的上传' });\n"
"      rows.push({ v: '__upload', label: '＋ 上传新图片...', g: '📤 我的上传', upload: true });\n"
"\n"
"      let html = '<div class=\"bgdd-preview-wrap\"><img id=\"entityBgImageBigPreview\" alt=\"\" onerror=\"this.style.display=\\'none\\'\"><span class=\"bgdd-preview-ph\" id=\"entityBgImageBigPh\" style=\"display:none\">🖼 悬停选项查看大图预览</span></div>';\n"
"      html += '<div class=\"bgdd-scroll\">';\n"
"      let lastGroup = null;\n"
"      for (const r of rows) {\n"
"        if (r.g && r.g !== lastGroup) { html += '<div class=\"bgdd-group\">' + r.g + '</div>'; lastGroup = r.g; }\n"
"        const sel = (r.v === cur && !r.upload) ? ' bgdd-row-sel' : '';\n"
"        html += '<div class=\"bgdd-row' + sel + '\" data-v=\"' + r.v + '\" data-upload=\"' + (r.upload ? '1' : '0') + '\">';\n"
"        html += r.v ? '<img src=\"' + bgImageThumbUrl(r.v) + '\" alt=\"\">' : '<span class=\"bgdd-empty\"></span>';\n"
"        html += '<span class=\"bgdd-label\">' + esc(r.label) + '</span>';\n"
"        if (r.ratio) html += '<span class=\"bgdd-ratio\">' + r.ratio + '</span>';\n"
"        html += '</div>';\n"
"      }\n"
"      html += '</div>';\n"
"      list.innerHTML = html;\n"
"      list.dataset.cur = cur;\n"
"      // preview frame is always present: show current selection on open,\n"
"      // placeholder hint when nothing selected yet\n"
"      const big = document.getElementById('entityBgImageBigPreview');\n"
"      const ph = document.getElementById('entityBgImageBigPh');\n"
"      const t = bgImageThumbUrl(cur);\n"
"      if (big && t) { big.src = t; big.style.display = 'block'; if (ph) ph.style.display = 'none'; }\n"
"      else if (ph) { ph.style.display = 'block'; }\n"
"    }\n"
"\n"
"    function toggleBgImageList() {\n"
"      const list = document.getElementById('entityBgImageList');\n"
"      if (!list) return;\n"
"      const open = (list.style.display === 'block');\n"
"      document.querySelectorAll('.bgdd-list').forEach(l => l.style.display = 'none');\n"
"      if (!open) {\n"
"        refreshEntityBgImagePicker();\n"
"        list.style.display = 'block';\n"
"      }\n"
"    }\n"
"\n"
"    function onBgImageRowClick(ev) {\n"
"      const row = ev.target.closest('.bgdd-row');\n"
"      if (!row) return;\n"
"      const v = row.getAttribute('data-v');\n"
"      const list = document.getElementById('entityBgImageList');\n"
"      const uploadRow = document.getElementById('entityBgImageUploadRow');\n"
"      const comp = g_selectedComp ? findCompById(g_selectedComp) : null;\n"
"      const wasUpload = (row.getAttribute('data-upload') === '1');\n"
"      list.style.display = 'none';\n"
"      if (wasUpload) {\n"
"        if (uploadRow) uploadRow.style.display = 'block';\n"
"        return;   // keep current bg_image; user picks a file next\n"
"      }\n"
"      if (!comp || comp.type !== 'entity' || !comp.options) return;\n"
"      comp.options.bg_image = v;\n"
"      refreshEntityBgImagePicker();\n"
"      renderEditorCanvas();\n"
"      renderScreenTabs();\n"
"      if (uploadRow) uploadRow.style.display = 'none';\n"
"    }\n"
"\n"
"    function onBgImageRowHover(ev) {\n"
"      const row = ev.target.closest('.bgdd-row');\n"
"      const big = document.getElementById('entityBgImageBigPreview');\n"
"      const ph = document.getElementById('entityBgImageBigPh');\n"
"      if (!big) return;\n"
"      const img = row ? row.querySelector('img') : null;\n"
"      if (img && img.src) { big.src = img.src; big.style.display = 'block'; if (ph) ph.style.display = 'none'; }\n"
"      // else: keep the current preview — the frame stays put, no flicker\n"
"    }\n"
"\n"
"    function uploadEntityBgImage() {\n"
"      const input = document.getElementById('entityBgImageFile');\n"
"      if (!input || !input.files || !input.files[0]) { showToast('⚠️ 请先选择图片文件', true); return; }\n"
"      const file = input.files[0];\n"
"      const reader = new FileReader();\n"
"      reader.onload = function(e) {\n"
"        const img = new Image();\n"
"        img.onload = function() {\n"
"          const maxDim = 480;\n"
"          let w = img.naturalWidth, h = img.naturalHeight;\n"
"          if (!w || !h) { showToast('⚠️ 无法读取该图片', true); return; }\n"
"          const scale = Math.min(1, maxDim / Math.max(w, h));\n"
"          if (scale < 1) { w = Math.round(w * scale); h = Math.round(h * scale); }\n"
"          const cv = document.createElement('canvas');\n"
"          cv.width = w; cv.height = h;\n"
"          const ctx = cv.getContext('2d');\n"
"          ctx.fillStyle = '#000'; ctx.fillRect(0, 0, w, h);\n"
"          ctx.drawImage(img, 0, 0, w, h);\n"
"          cv.toBlob(function(blob) {\n"
"            if (!blob) { showToast('⚠️ 图片转换失败', true); return; }\n"
"            const fname = 'bg_' + Date.now().toString(36) + '.png';\n"
"            // 对讲机无 upload_file 后端: data URL 存 localStorage(编辑器预览用)\n"
"            const rd = new FileReader();\n"
"            rd.onload = function(ev) {\n"
"              const comp = g_selectedComp ? findCompById(g_selectedComp) : null;\n"
"              if (comp && comp.type === 'entity') {\n"
"                if (!comp.options) comp.options = {};\n"
"                comp.options.bg_image = 'up:' + fname;\n"
"                try {\n"
"                  const m = JSON.parse(localStorage.getItem('ic_layout_bg') || '{}');\n"
"                  m[fname] = ev.target.result;\n"
"                  localStorage.setItem('ic_layout_bg', JSON.stringify(m));\n"
"                } catch (e) {}\n"
"              }\n"
"              refreshEntityBgImagePicker();\n"
"              showToast('📤 背景图片已本地保存(仅编辑器预览)');\n"
"              renderEditorCanvas();\n"
"              renderScreenTabs();\n"
"            };\n"
"            rd.onerror = function() { showToast('⚠️ 图片转换失败', true); };\n"
"            rd.readAsDataURL(blob);\n"
"          // (原 \"}, 'image/png');\" 闭合 cv.toBlob 由保留的 end_marker 提供)\n"
"          }, 'image/png');\n"
"        };\n"
"        img.onerror = function() { showToast('⚠️ 无法读取该图片', true); };\n"
"        img.src = e.target.result;\n"
"      };\n"
"      reader.readAsDataURL(file);\n"
"    }\n"
"\n"
"    function openLayoutEntityPicker() {\n"
"      const comp = g_selectedComp ? findCompById(g_selectedComp) : null;\n"
"      if (!comp || comp.type !== 'entity') {\n"
"        showToast('请先选中一个实体组件，再选择实体', true);\n"
"        return;\n"
"      }\n"
"      g_layoutEntityPicker = true;\n"
"      openDiscoveryModal(false);\n"
"      document.getElementById('discoveryTitle').innerText = '🔗 选择 Home Assistant 实体绑定到组件';\n"
"      document.getElementById('discoverySubtitle').innerText = '选择实体后将自动填入 domain / entity_id 并显示状态';\n"
"      const hideBtn = document.getElementById('toggleHideAddedBtn');\n"
"      if (hideBtn) hideBtn.style.display = 'none';\n"
"    }\n"
"\n"
"    // ---- Inspector grid cell input ----\n"
"    function onGridCellInput() {\n"
"      const comp = g_selectedComp ? findCompById(g_selectedComp) : null;\n"
"      if (!comp) return;\n"
"      const screen = layoutActiveScreen();\n"
"      if (!screen) return;\n"
"      const colInp = document.getElementById('inpCompCol');\n"
"      const rowInp = document.getElementById('inpCompRow');\n"
"      const wInp = document.getElementById('inpCompW');\n"
"      const hInp = document.getElementById('inpCompH');\n"
"      comp.col = parseInt(colInp.value, 10);\n"
"      comp.row = parseInt(rowInp.value, 10);\n"
"      comp.w = parseInt(wInp.value, 10);\n"
"      comp.h = parseInt(hInp.value, 10);\n"
"      if (!Number.isFinite(comp.col)) comp.col = 0;\n"
"      if (!Number.isFinite(comp.row)) comp.row = 0;\n"
"      if (!Number.isFinite(comp.w)) comp.w = 1;\n"
"      if (!Number.isFinite(comp.h)) comp.h = 1;\n"
"      clampCompToGrid(screen, comp);\n"
"      renderEditorCanvas();\n"
"      updateInspector();\n"
"    }\n"
"\n"
"    function onCompStyleChange() {\n"
"      const comp = g_selectedComp ? findCompById(g_selectedComp) : null;\n"
"      if (!comp) return;\n"
"      comp.style = document.getElementById('compStyleSelect').value;\n"
"      renderEditorCanvas();\n"
"    }\n"
"\n"
"    // ---- Presets (screen-level) ----\n"
"    function placePresetComp(screen, type, style, w, h, extra) {\n"
"      const m = layoutGridMetrics(screen);\n"
"      w = Math.max(1, Math.min(m.cols, w));\n"
"      h = Math.max(1, Math.min(m.rows, h));\n"
"      const fits = (c, r, ww, hh) => c + ww <= m.cols && r + hh <= m.rows &&\n"
"        !(screen.components || []).some(o => o.col < c + ww && o.col + o.w > c && o.row < r + hh && o.row + o.h > r);\n"
"      let placed = false;\n"
"      for (let r = 0; r <= m.rows - h && !placed; r++) {\n"
"        for (let c = 0; c <= m.cols - w; c++) {\n"
"          if (fits(c, r, w, h)) {\n"
"            const comp = { id: genCompId(), type: type, style: style, enabled: true, col: c, row: r, w: w, h: h };\n"
"            if (extra) Object.assign(comp, extra);\n"
"            screen.components.push(comp);\n"
"            placed = true;\n"
"            break;\n"
"          }\n"
"        }\n"
"      }\n"
"      if (!placed && (screen.components || []).length < 24) {\n"
"        const comp = { id: genCompId(), type: type, style: style, enabled: true, col: 0, row: 0, w: w, h: h };\n"
"        if (extra) Object.assign(comp, extra);\n"
"        screen.components.push(comp);\n"
"      }\n"
"    }\n"
"\n"
"    function applyPreset(preset) {\n"
"      const screen = layoutActiveScreen();\n"
"      if (!screen) return;\n"
"      screen.components = [];\n"
"      if (preset === 'classic' || preset === 'grid' || preset === 'analog' || preset === 'pills') {\n"
"        const clockStyle = (preset === 'analog') ? 'digital_card' : 'digital_minimal';\n"
"        const weatherStyle = (preset === 'classic') ? 'stock_illustrated' : (preset === 'grid' ? 'weather_compact' : 'weather_capsule');\n"
"        placePresetComp(screen, 'clock', clockStyle, Math.min(2, screen.grid.cols), 1);\n"
"        placePresetComp(screen, 'weather', weatherStyle, 1, 1);\n"
"        if (preset === 'pills') {\n"
"          for (let n = 0; n < 3; n++) {\n"
"            placePresetComp(screen, 'entity', '', screen.grid.cols, 1, {\n"
"              domain: 'light', name: '', icon: '',\n"
"              options: { show_actions: 1, action_mode: 0, motor_layout: 0, show_light: 0, light_entity_id: '', bg: '', border: '', bg_image: '', actions: [] }\n"
"            });\n"
"          }\n"
"        } else {\n"
"          const colW = Math.max(1, Math.floor(screen.grid.cols / 3));\n"
"          const colH = Math.max(1, Math.min(2, screen.grid.rows - 1));\n"
"          for (let n = 0; n < 3; n++) {\n"
"            placePresetComp(screen, 'entity', '', colW, colH, {\n"
"              domain: 'light', name: '', icon: '',\n"
"              options: { show_actions: 1, action_mode: 0, motor_layout: 0, show_light: 0, light_entity_id: '', bg: '', border: '', bg_image: '', actions: [] }\n"
"            });\n"
"          }\n"
"        }\n"
"      } else {\n"
"        return;\n"
"      }\n"
"      g_selectedComp = null;\n"
"      renderEditorCanvas();\n"
"      renderScreenTabs();\n"
"      updateInspector();\n"
"\n"
"      showToast('已套用预设: ' + preset);\n"
"    }\n"
"\n"
"    // ---- Aqara layout-template presets ----\n"
"    // Follow the default design (clock 2x1 + weather 1x1 on row 0, tiles below in rows 1-2);\n"
"    // each tile is a blank entity comp whose bg_image uses the template's original tile art.\n"
"    // 9a fills the whole 3x3 grid with tiles (no clock/weather slot). Positions are our own\n"
"    // mapping (the theme stores no grid coordinates), tile sizes follow the art dimensions.\n"
"    const LAYOUT_PRESET_PLACEMENT = {\n"
"      '1a': [{ n: 2, x: 0, y: 1, w: 3, h: 1 }],\n"
"      '2a': [{ n: 2, x: 0, y: 1, w: 2, h: 1 }, { n: 3, x: 2, y: 1, w: 1, h: 1 }],\n"
"      '3a': [{ n: 2, x: 0, y: 1 }, { n: 3, x: 1, y: 1 }, { n: 4, x: 2, y: 1 }],\n"
"      '4a': [{ n: 1, x: 0, y: 1, w: 1, h: 2 }, { n: 3, x: 1, y: 1 }, { n: 4, x: 2, y: 1 }, { n: 5, x: 1, y: 2 }],\n"
"      '5a': [{ n: 2, x: 0, y: 1 }, { n: 3, x: 1, y: 1 }, { n: 4, x: 2, y: 1 }, { n: 5, x: 0, y: 2 }, { n: 6, x: 1, y: 2 }],\n"
"      '6a': [{ n: 2, x: 0, y: 1 }, { n: 3, x: 1, y: 1 }, { n: 4, x: 2, y: 1 }, { n: 5, x: 0, y: 2 }, { n: 6, x: 1, y: 2 }, { n: 7, x: 2, y: 2 }],\n"
"      '9a': []\n"
"    };\n"
"    for (let n = 1; n <= 9; n++) LAYOUT_PRESET_PLACEMENT['9a'].push({ n: n, x: (n - 1) % 3, y: Math.floor((n - 1) / 3) });\n"
"\n"
"    function layoutPresetEntityComp(tpl, tile, x, y, w, h) {\n"
"      return {\n"
"        id: genCompId(), type: 'entity', style: '', enabled: true,\n"
"        col: x, row: y, w: w, h: h,\n"
"        entity_id: '', domain: 'light', name: '', icon: '',\n"
"        options: { show_actions: 0, action_mode: 0, motor_layout: 0, show_light: 0, light_entity_id: '', actions: [], bg: '', border: '', bg_image: layoutTileBgKey(tpl, tile) }\n"
"      };\n"
"    }\n"
"\n"
"    function applyLayoutPreset(tpl) {\n"
"      const screen = layoutActiveScreen();\n"
"      if (!screen) return;\n"
"      const placements = LAYOUT_PRESET_PLACEMENT[tpl];\n"
"      if (!placements) return;\n"
"      screen.grid = { cols: 3, rows: 3 };\n"
"      screen.components = [];\n"
"      if (tpl !== '9a') {\n"
"        screen.components.push({ id: genCompId(), type: 'clock', style: 'digital_minimal', enabled: true, col: 0, row: 0, w: 2, h: 1 });\n"
"        screen.components.push({ id: genCompId(), type: 'weather', style: 'stock_illustrated', enabled: true, col: 2, row: 0, w: 1, h: 1 });\n"
"      }\n"
"      for (const p of placements) {\n"
"        screen.components.push(layoutPresetEntityComp(tpl, p.n, p.x, p.y, p.w || 1, p.h || 1));\n"
"      }\n"
"      g_selectedComp = null;\n"
"      renderEditorCanvas();\n"
"      renderScreenTabs();\n"
"      updateInspector();\n"
"\n"
"      showToast('已套用 Aqara 布局模板: ' + tpl.toUpperCase());\n"
"    }\n"
"\n"
"    function resetLayoutDefaults() {\n"
"      applyPreset('classic');\n"
"    }\n"
"\n"
"    // ---- Save / Load (v2 JSON, matches C writer format) ----\n"
"    function serializeLayoutV2() {\n"
"      const screens = g_layoutP0.screens.map(s => {\n"
"        const cols = Math.max(1, Math.min(8, s.grid ? Number(s.grid.cols) || 3 : 3));\n"
"        const rows = Math.max(1, Math.min(8, s.grid ? Number(s.grid.rows) || 3 : 3));\n"
"        const components = (Array.isArray(s.components) ? s.components : []).map(c => {\n"
"          const out = {\n"
"            id: c.id || 'c1',\n"
"            type: c.type,\n"
"            style: c.style || '',\n"
"            enabled: (c.enabled !== false),\n"
"            col: Math.max(0, Math.min(cols - 1, Math.floor(Number(c.col)) || 0)),\n"
"            row: Math.max(0, Math.min(rows - 1, Math.floor(Number(c.row)) || 0)),\n"
"            w: Math.max(1, Math.floor(Number(c.w)) || 1),\n"
"            h: Math.max(1, Math.floor(Number(c.h)) || 1)\n"
"          };\n"
"          if (out.col + out.w > cols) out.w = cols - out.col;\n"
"          if (out.row + out.h > rows) out.h = rows - out.row;\n"
"          if (out.w < 1) out.w = 1;\n"
"          if (out.h < 1) out.h = 1;\n"
"          if (c.type === 'feature') {\n"
"            out.name = c.name || '';\n"
"            out.icon = c.icon || '';\n"
"            out.target = c.target || 'talk';\n"
"            const fOpts = c.options || {};\n"
"            if (out.target) out.options = { bg: (typeof fOpts.bg === 'string' && /^#[0-9a-fA-F]{6}$/.test(fOpts.bg.trim())) ? fOpts.bg.trim().toLowerCase() : '' };\n"
"            else out.options = {};\n"
"          }\n"
"          if (c.type === 'entity') {\n"
"            out.entity_id = c.entity_id || '';\n"
"            out.domain = c.domain || 'light';\n"
"            out.name = c.name || '';\n"
"            out.icon = c.icon || '';\n"
"            const opts = c.options || {};\n"
"            out.options = {\n"
"              show_actions: opts.show_actions ? 1 : 0,\n"
"              show_name: (opts.show_name === undefined || opts.show_name) ? 1 : 0,\n"
"              state_border: opts.state_border ? 1 : 0,\n"
"              action_mode: Math.min(2, Math.max(0, (opts.action_mode === undefined || opts.action_mode === null) ? 0 : Number(opts.action_mode))),\n"
"              motor_layout: opts.motor_layout ? 1 : 0,\n"
"              show_light: opts.show_light ? 1 : 0,\n"
"              light_entity_id: opts.light_entity_id || '',\n"
"              bg: (typeof opts.bg === 'string' && /^#[0-9a-fA-F]{6}$/.test(opts.bg.trim())) ? opts.bg.trim().toLowerCase() : '',\n"
"              border: (typeof opts.border === 'string' && /^#[0-9a-fA-F]{6}$/.test(opts.border.trim())) ? opts.border.trim().toLowerCase() : '',\n"
"              name_color: (typeof opts.name_color === 'string' && /^#[0-9a-fA-F]{6}$/.test(opts.name_color.trim())) ? opts.name_color.trim().toLowerCase() : '',\n"
"              bg_image: (typeof opts.bg_image === 'string' && /^(up:[\\w.\\-]{1,60}|[a-z0-9_]{1,48})$/.test(opts.bg_image.trim())) ? opts.bg_image.trim() : '',\n"
"              actions: (Array.isArray(opts.actions) ? opts.actions : []).slice(0, 6)\n"
"            };\n"
"          }\n"
"          return out;\n"
"        });\n"
"        return {\n"
"          id: s.id || 's1',\n"
"          name: s.name || '屏幕',\n"
"          grid: { cols: cols, rows: rows },\n"
"          background: (typeof s.background === 'string' && s.background) ? s.background : '',\n"
"          components: components\n"
"        };\n"
"      });\n"
"      return {\n"
"        version: 2,\n"
"        theme: 'dark_modern',\n"
"        default_screen: g_layoutP0.default_screen,\n"
"        screens: screens\n"
"      };\n"
"    }\n"
"\n"
"    function saveLayoutP0() {\n"
"      if (!g_layoutP0 || !Array.isArray(g_layoutP0.screens) || g_layoutP0.screens.length === 0) {\n"
"        showToast('没有可保存的屏幕', true);\n"
"        return;\n"
"      }\n"
"      if (!g_layoutP0.screens.some(s => s.id === g_layoutP0.default_screen)) {\n"
"        g_layoutP0.default_screen = g_layoutP0.screens[0].id;\n"
"      }\n"
"      const payload = serializeLayoutV2();\n"
"      fetch('/api/home_layout', {\n"
"        method: 'POST',\n"
"        headers: { 'Content-Type': 'application/json' },\n"
"        body: JSON.stringify(payload)\n"
"      })\n"
"        .then(res => res.json())\n"
"        .then(res => {\n"
"          if (!res || !res.ok) throw new Error((res && res.msg) || '设备未确认写入');\n"
"          showToast('🎉 首页布局已保存并推送到对讲机,重新进入首页即生效！');\n"
"          setTimeout(refreshEditorBg, 500);\n"
"        }).catch(e => showToast('保存失败: ' + e, true));\n"
"    }\n"
"\n"
"    function defaultLayoutV2() {\n"
"      // 立林对讲机默认首页:单屏 4×2,八个功能入口(与设备 ic_home_layout_default 一致,向后兼容)。\n"
"      const keys = ['feat_talk', 'feat_monitor', 'feat_elevator', 'feat_alarm',\n"
"                    'feat_record', 'feat_settings', 'feat_ha', 'feat_unlock'];\n"
"      const components = keys.map((k, i) => {\n"
"        const f = IC_FEATURES[k];\n"
"        return { id: 'f' + (i + 1), type: 'feature', style: '', enabled: true,\n"
"                 col: i % 4, row: Math.floor(i / 4), w: 1, h: 1,\n"
"                 name: f.label, icon: f.icon, target: f.target, options: { bg: f.color } };\n"
"      });\n"
"      return {\n"
"        version: 2,\n"
"        theme: 'dark_modern',\n"
"        default_screen: 's1',\n"
"        screens: [{ id: 's1', name: '主页', grid: { cols: 4, rows: 2 }, components: components }]\n"
"      };\n"
"    }\n"
"\n"
"    function migrateV1toV2(data) {\n"
"      const c = data.components || {};\n"
"      const cellSpan = 66 + 12; // 6x6 grid: cell 66px + gap 12px\n"
"      const pxToGrid = (px) => Math.round((px - 12) / cellSpan);\n"
"      const pxToCells = (px) => Math.round((px + 12) / cellSpan);\n"
"      const comps = [];\n"
"      const addFromPixel = (key, type, styleDefault, extra) => {\n"
"        const o = c[key];\n"
"        if (!o || typeof o !== 'object') return;\n"
"        const col = Math.max(0, Math.min(5, pxToGrid(Number(o.x) || 12)));\n"
"        const row = Math.max(0, Math.min(5, pxToGrid(Number(o.y) || 12)));\n"
"        let w = Math.max(1, Math.min(6 - col, pxToCells(Number(o.w) || 66)));\n"
"        let h = Math.max(1, Math.min(6 - row, pxToCells(Number(o.h) || 66)));\n"
"        const comp = { id: key === 'clock' ? 'c1' : (key === 'weather' ? 'c2' : 'c3'), type: type, style: o.style || styleDefault, enabled: o.enabled !== false, col: col, row: row, w: w, h: h };\n"
"        if (extra) extra(comp, o);\n"
"        comps.push(comp);\n"
"      };\n"
"      addFromPixel('clock', 'clock', 'digital_minimal');\n"
"      addFromPixel('weather', 'weather', 'stock_illustrated');\n"
"      return {\n"
"        version: 2,\n"
"        theme: data.theme || 'dark_modern',\n"
"        default_screen: 's1',\n"
"        screens: [{ id: 's1', name: '主页', grid: { cols: 6, rows: 6 }, components: comps }]\n"
"      };\n"
"    }\n"
"\n"
"    function sanitizeLayoutV2(data) {\n"
"      const screens = (Array.isArray(data.screens) ? data.screens : []).map((s, i) => {\n"
"        const cols = Math.max(1, Math.min(8, s.grid ? Number(s.grid.cols) || 3 : 3));\n"
"        const rows = Math.max(1, Math.min(8, s.grid ? Number(s.grid.rows) || 3 : 3));\n"
"        const rawComps = Array.isArray(s.components) ? s.components : [];\n"
"        const components = [];\n"
"        rawComps.forEach((c, k) => {\n"
"          const comp = {\n"
"            id: String(c.id || ('c' + (k + 1))),\n"
"            type: c.type || 'clock',\n"
"            style: c.style || defaultStyleFor(c.type || 'clock'),\n"
"            enabled: c.enabled !== false,\n"
"            col: Math.max(0, Math.min(cols - 1, Number(c.col) || 0)),\n"
"            row: Math.max(0, Math.min(rows - 1, Number(c.row) || 0)),\n"
"            w: Math.max(1, Math.min(cols - (Number(c.col) || 0), Number(c.w) || 1)),\n"
"            h: Math.max(1, Math.min(rows - (Number(c.row) || 0), Number(c.h) || 1))\n"
"          };\n"
"          if (c.type === 'feature') {\n"
"            comp.type = 'feature';\n"
"            comp.name = c.name || '';\n"
"            comp.icon = c.icon || '';\n"
"            comp.target = c.target || 'talk';\n"
"            comp.entity_id = '';\n"
"            const fo = c.options || {};\n"
"            comp.options = { bg: (typeof fo.bg === 'string' && /^#[0-9a-fA-F]{6}$/.test(fo.bg.trim())) ? fo.bg.trim().toLowerCase() : '' };\n"
"          }\n"
"          if (c.type === 'entity') {\n"
"            comp.entity_id = c.entity_id || '';\n"
"            comp.domain = (c.domain === 'relay') ? 'light' : (c.domain || 'light');\n"
"            comp.name = c.name || '';\n"
"            comp.icon = c.icon || '';\n"
"            const o = c.options || {};\n"
"            // show_actions auto-defaults ON for inline-control domains when the field is absent\n"
"            // (older files predating the checkbox) so existing tiles keep their size-driven\n"
"            // controls; an explicit stored 0/1 (user opt-out/opt-in) is preserved verbatim.\n"
"            const ctrlDom = { cover: 1, climate: 1, light: 1, fan: 1 };\n"
"            comp.options = {\n"
"              show_actions: (o.show_actions === undefined && ctrlDom[comp.domain]) ? 1 : (o.show_actions ? 1 : 0),\n"
"              show_name: (o.show_name === undefined || o.show_name) ? 1 : 0,\n"
"              state_border: o.state_border ? 1 : 0,\n"
"              action_mode: Math.min(2, Math.max(0, (o.action_mode === undefined || o.action_mode === null) ? 0 : Number(o.action_mode))),\n"
"              motor_layout: o.motor_layout ? 1 : 0,\n"
"              show_light: o.show_light ? 1 : 0,\n"
"              light_entity_id: o.light_entity_id || '',\n"
"              bg: (typeof o.bg === 'string' && /^#[0-9a-fA-F]{6}$/.test(o.bg.trim())) ? o.bg.trim().toLowerCase() : '',\n"
"              border: (typeof o.border === 'string' && /^#[0-9a-fA-F]{6}$/.test(o.border.trim())) ? o.border.trim().toLowerCase() : '',\n"
"              name_color: (typeof o.name_color === 'string' && /^#[0-9a-fA-F]{6}$/.test(o.name_color.trim())) ? o.name_color.trim().toLowerCase() : '',\n"
"              bg_image: (typeof o.bg_image === 'string' && /^(up:[\\w.\\-]{1,60}|[a-z0-9_]{1,48})$/.test(o.bg_image.trim())) ? o.bg_image.trim() : '',\n"
"              actions: []\n"
"            };\n"
"          }\n"
"          components.push(comp);\n"
"        });\n"
"        return { id: String(s.id || ('s' + (i + 1))), name: String(s.name || ('屏幕' + (i + 1))), grid: { cols: cols, rows: rows }, background: String(s.background || ''), components: components };\n"
"      });\n"
"      if (screens.length === 0) screens.push(defaultLayoutV2().screens[0]);\n"
"      return {\n"
"        version: 2,\n"
"        theme: data.theme || 'dark_modern',\n"
"        default_screen: String(data.default_screen || screens[0].id),\n"
"        screens: screens\n"
"      };\n"
"    }\n"
"\n"
"    function applyLayoutToUI() {\n"
"      if (!g_layoutP0.screens.some(s => s.id === g_layoutP0.default_screen)) {\n"
"        g_layoutP0.default_screen = g_layoutP0.screens[0].id;\n"
"      }\n"
"      g_activeScreenId = g_layoutP0.default_screen;\n"
"      g_selectedComp = null;\n"
"      renderScreenTabs();\n"
"      renderGridConfig();\n"
"      renderEditorCanvas();\n"
"      updateInspector();\n"
"\n"
"      // Layout just arrived -> the default-page dropdowns can now list the\n"
"      // screens (they may have rendered before loadLayoutP0 finished).\n"
"      refreshDefaultPageDropdowns();\n"
"    }\n"
"\n"
"    function loadLayoutP0() {\n"
"      refreshEditorBg();\n"
"      fetch('/api/home_layout', { cache: 'no-store' })\n"
"        .then(res => res.ok ? res.json() : null)\n"
"        .then(data => {\n"
"          if (data && Array.isArray(data.screens) && data.screens.length > 0) {\n"
"            g_layoutP0 = sanitizeLayoutV2(data);\n"
"          } else {\n"
"            g_layoutP0 = defaultLayoutV2();\n"
"          }\n"
"          applyLayoutToUI();\n"
"        })\n"
"        .catch(() => {\n"
"          try { g_layoutP0 = sanitizeLayoutV2(JSON.parse(localStorage.getItem('ic_layout_p0') || 'null')) || defaultLayoutV2(); }\n"
"          catch (e) { g_layoutP0 = defaultLayoutV2(); }\n"
"          applyLayoutToUI();\n"
"        });\n"
"    }\n"
"\n"
"\n"
"    // -------------------------------------------------------------------\n"
"    // Touch & Pointer Drag / Resize Engine (grid cells, for Mobile/Tablet/Desktop)\n"
"    // -------------------------------------------------------------------\n"
"    let g_touchStep = 1;\n"
"\n"
"    function setTouchStep(step) {\n"
"      g_touchStep = step;\n"
"      document.querySelectorAll('#stepSizeGroup .step-badge').forEach(b => {\n"
"        b.classList.toggle('active', Number(b.getAttribute('data-step')) === Number(step));\n"
"      });\n"
"    }\n"
"\n"
"    function selectedCompOrWarn() {\n"
"      const comp = g_selectedComp ? findCompById(g_selectedComp) : null;\n"
"      if (!comp) showToast('请先在画布中点击选中一个组件', true);\n"
"      return comp;\n"
"    }\n"
"\n"
"    function stepCompPosition(dxDir, dyDir) {\n"
"      const comp = selectedCompOrWarn();\n"
"      if (!comp) return;\n"
"      const screen = layoutActiveScreen();\n"
"      if (!screen) return;\n"
"      let nc = comp.col + dxDir * g_touchStep;\n"
"      let nr = comp.row + dyDir * g_touchStep;\n"
"      nc = Math.max(0, Math.min(screen.grid.cols - comp.w, nc));\n"
"      nr = Math.max(0, Math.min(screen.grid.rows - comp.h, nr));\n"
"      comp.col = nc; comp.row = nr;\n"
"      renderEditorCanvas();\n"
"    }\n"
"\n"
"    function stepCompDimension(dwDir, dhDir) {\n"
"      const comp = selectedCompOrWarn();\n"
"      if (!comp) return;\n"
"      const screen = layoutActiveScreen();\n"
"      if (!screen) return;\n"
"      let nw = comp.w + dwDir * g_touchStep;\n"
"      let nh = comp.h + dhDir * g_touchStep;\n"
"      nw = Math.max(1, Math.min(screen.grid.cols - comp.col, nw));\n"
"      nh = Math.max(1, Math.min(screen.grid.rows - comp.row, nh));\n"
"      comp.w = nw; comp.h = nh;\n"
"      renderEditorCanvas();\n"
"    }\n"
"\n"
"    function alignCompTop() {\n"
"      const comp = selectedCompOrWarn();\n"
"      if (!comp) return;\n"
"      comp.row = 0;\n"
"      renderEditorCanvas();\n"
"    }\n"
"\n"
"    function alignCompFullWidth() {\n"
"      const comp = selectedCompOrWarn();\n"
"      if (!comp) return;\n"
"      const screen = layoutActiveScreen();\n"
"      if (!screen) return;\n"
"      comp.col = 0;\n"
"      comp.w = screen.grid.cols;\n"
"      renderEditorCanvas();\n"
"    }\n"
"\n"
"    function centerComponentHorizontally() {\n"
"      const comp = selectedCompOrWarn();\n"
"      if (!comp) return;\n"
"      const screen = layoutActiveScreen();\n"
"      if (!screen) return;\n"
"      comp.col = Math.max(0, Math.round((screen.grid.cols - comp.w) / 2));\n"
"      renderEditorCanvas();\n"
"    }\n"
"\n"
"    function resetComponentDimensions() {\n"
"      const comp = selectedCompOrWarn();\n"
"      if (!comp) return;\n"
"      const screen = layoutActiveScreen();\n"
"      if (!screen) return;\n"
"      if (comp.type === 'clock') { comp.w = Math.min(2, screen.grid.cols); comp.h = 1; }\n"
"      else { comp.w = 1; comp.h = 1; }\n"
"      clampCompToGrid(screen, comp);\n"
"      renderEditorCanvas();\n"
"    }\n"
"\n"
"    function getEventClientXY(e) {\n"
"      if (e.touches && e.touches.length > 0) {\n"
"        return { x: e.touches[0].clientX, y: e.touches[0].clientY };\n"
"      }\n"
"      if (e.changedTouches && e.changedTouches.length > 0) {\n"
"        return { x: e.changedTouches[0].clientX, y: e.changedTouches[0].clientY };\n"
"      }\n"
"      return { x: e.clientX, y: e.clientY };\n"
"    }\n"
"\n"
"    function onCompPointerDown(compId, e) {\n"
"      if (e.target && e.target.classList.contains('resize-handle')) return;\n"
"      if (e.cancelable) e.preventDefault();\n"
"      e.stopPropagation();\n"
"      selectComponent(compId, e);\n"
"      isDragging = true;\n"
"      isResizing = false;\n"
"      const pos = getEventClientXY(e);\n"
"      dragStartX = pos.x;\n"
"      dragStartY = pos.y;\n"
"      const comp = findCompById(compId);\n"
"      if (comp) { initCompCol = comp.col; initCompRow = comp.row; initCompW = comp.w; initCompH = comp.h; }\n"
"      if (e.target && e.target.setPointerCapture && e.pointerId !== undefined) {\n"
"        try { e.target.setPointerCapture(e.pointerId); } catch (_) {}\n"
"      }\n"
"    }\n"
"\n"
"    function startGridResize(compId, dir, e) {\n"
"      if (e.cancelable) e.preventDefault();\n"
"      e.stopPropagation();\n"
"      selectComponent(compId, e);\n"
"      isResizing = true;\n"
"      isDragging = false;\n"
"      resizeDir = dir;\n"
"      const pos = getEventClientXY(e);\n"
"      dragStartX = pos.x;\n"
"      dragStartY = pos.y;\n"
"      const comp = findCompById(compId);\n"
"      if (comp) { initCompCol = comp.col; initCompRow = comp.row; initCompW = comp.w; initCompH = comp.h; }\n"
"      if (e.target && e.target.setPointerCapture && e.pointerId !== undefined) {\n"
"        try { e.target.setPointerCapture(e.pointerId); } catch (_) {}\n"
"      }\n"
"    }\n"
"\n"
"    function handlePointerMove(e) {\n"
"      if (!isDragging && !isResizing) return;\n"
"      const comp = g_selectedComp ? findCompById(g_selectedComp) : null;\n"
"      if (!comp) return;\n"
"      if (e.cancelable) e.preventDefault();\n"
"      const pos = getEventClientXY(e);\n"
"      const dx = pos.x - dragStartX;\n"
"      const dy = pos.y - dragStartY;\n"
"      const screen = layoutActiveScreen();\n"
"      if (!screen) return;\n"
"      const m = layoutGridMetrics(screen);\n"
"      const stepX = m.cellW + 12;\n"
"      const stepY = m.cellH + 12;\n"
"      if (isDragging) {\n"
"        let nc = initCompCol + Math.round(dx / stepX);\n"
"        let nr = initCompRow + Math.round(dy / stepY);\n"
"        nc = Math.max(0, Math.min(screen.grid.cols - comp.w, nc));\n"
"        nr = Math.max(0, Math.min(screen.grid.rows - comp.h, nr));\n"
"        comp.col = nc; comp.row = nr;\n"
"        renderEditorCanvas();\n"
"      } else if (isResizing) {\n"
"        let nc = initCompCol, nr = initCompRow, nw = initCompW, nh = initCompH;\n"
"        const dCol = Math.round(dx / stepX);\n"
"        const dRow = Math.round(dy / stepY);\n"
"        if (resizeDir.indexOf('e') >= 0) nw = initCompW + dCol;\n"
"        if (resizeDir.indexOf('s') >= 0) nh = initCompH + dRow;\n"
"        if (resizeDir.indexOf('w') >= 0) { nw = initCompW - dCol; nc = initCompCol + dCol; }\n"
"        if (resizeDir.indexOf('n') >= 0) { nh = initCompH - dRow; nr = initCompRow + dRow; }\n"
"        nc = Math.max(0, Math.min(screen.grid.cols - 1, nc));\n"
"        nr = Math.max(0, Math.min(screen.grid.rows - 1, nr));\n"
"        nw = Math.max(1, Math.min(screen.grid.cols - nc, nw));\n"
"        nh = Math.max(1, Math.min(screen.grid.rows - nr, nh));\n"
"        comp.col = nc; comp.row = nr; comp.w = nw; comp.h = nh;\n"
"        renderEditorCanvas();\n"
"      }\n"
"    }\n"
"\n"
"    function handlePointerEnd() {\n"
"      isDragging = false;\n"
"      isResizing = false;\n"
"    }\n"
"\n"
"    function onCanvasClick(e) {\n"
"      const canvas = document.getElementById('editorCanvas');\n"
"      if (!canvas || e.target !== canvas) return;\n"
"      g_selectedComp = null;\n"
"      document.querySelectorAll('.editor-comp').forEach(c => c.classList.remove('active'));\n"
"      const badge = document.getElementById('canvasCoordsBadge');\n"
"      if (badge) badge.innerText = '未选中组件';\n"
"      updateInspector();\n"
"    }\n"
"\n"
"    window.addEventListener('pointermove', handlePointerMove, { passive: false });\n"
"    window.addEventListener('pointerup', handlePointerEnd);\n"
"    window.addEventListener('pointercancel', handlePointerEnd);\n"
"    window.addEventListener('touchmove', handlePointerMove, { passive: false });\n"
"    window.addEventListener('touchend', handlePointerEnd);\n"
"    window.addEventListener('touchcancel', handlePointerEnd);\n"
"    window.addEventListener('mousemove', handlePointerMove);\n"
"    window.addEventListener('mouseup', handlePointerEnd);\n"
"\n"
"    let g_cards = [];\n"
"    let g_selectedDomain = 'all';\n"
"\n"
"    function loadHaConfig() {\n"
"      fetch('/api/ha_cfg', { cache: 'no-store' })\n"
"        .then(res => res.json())\n"
"        .then(data => {\n"
"          if (data.host) document.getElementById('haUrlInput').value = 'http://' + data.host + (data.port ? ':' + data.port : '');\n"
"          const tok = document.getElementById('haTokenInput');\n"
"          if (tok && data.token) tok.value = data.token;\n"
"        }).catch(() => {});\n"
"    }\n"
"\n"
"    function saveHaConfig() {\n"
"      const url = document.getElementById('haUrlInput').value.trim();\n"
"      const token = document.getElementById('haTokenInput').value.trim();\n"
"      let host = url, port = 8123;\n"
"      try {\n"
"        const u = new URL(url.includes('://') ? url : 'http://' + url);\n"
"        host = u.hostname; port = u.port ? parseInt(u.port) : 8123;\n"
"      } catch (e) {\n"
"        host = url.replace(/^https?:\\/\\//, '').split('/')[0].split(':')[0];\n"
"      }\n"
"      if (!host) { showToast('请输入 Home Assistant 服务器地址', true); return; }\n"
"      const payload = { host: host, port: port, enabled: 1 };\n"
"      if (token) payload.token = token;\n"
"      fetch('/api/ha_cfg', {\n"
"        method: 'POST',\n"
"        headers: { 'Content-Type': 'application/json' },\n"
"        body: JSON.stringify(payload)\n"
"      }).then(res => res.json())\n"
"        .then(() => {\n"
"          showToast('✅ Home Assistant 配置已保存并实时生效！');\n"
"          g_entities = [];\n"
"        }).catch(e => showToast('保存失败: ' + e, true));\n"
"    }\n"
"\n"
"    let g_lockText = [];\n"
"    function fetchHaEntitiesSafely() {\n"
"      return fetch('/api/ha/entities?limit=2048')\n"
"        .then(res => res.text())\n"
"        .then(text => {\n"
"          if (!text || !text.trim()) return [];\n"
"          try {\n"
"            const list = JSON.parse(text);\n"
"            return Array.isArray(list) ? list : [];\n"
"          } catch (e1) {\n"
"            console.warn('JSON.parse error on /api/ha/entities, repairing unescaped control chars...', e1);\n"
"            try {\n"
"              let inStr = false, escape = false, out = '';\n"
"              for (let i = 0; i < text.length; i++) {\n"
"                const ch = text[i];\n"
"                const code = text.charCodeAt(i);\n"
"                if (inStr) {\n"
"                  if (escape) { escape = false; out += ch; }\n"
"                  else if (ch === '\\\\') { escape = true; out += ch; }\n"
"                  else if (ch === '\"') { inStr = false; out += ch; }\n"
"                  else if (code < 32) {\n"
"                    if (ch === '\\n') out += '\\\\n';\n"
"                    else if (ch === '\\r') out += '\\\\r';\n"
"                    else if (ch === '\\t') out += '\\\\t';\n"
"                    else out += ' ';\n"
"                  } else { out += ch; }\n"
"                } else {\n"
"                  if (ch === '\"') inStr = true;\n"
"                  out += ch;\n"
"                }\n"
"              }\n"
"              const list2 = JSON.parse(out);\n"
"              return Array.isArray(list2) ? list2 : [];\n"
"            } catch (e2) {\n"
"              console.error('All JSON parsing attempts failed:', e2);\n"
"              throw e1;\n"
"            }\n"
"          }\n"
"        });\n"
"    }\n"
"    /* ============ 首页状态栏编排 (web 可配置) ============ */\n"
"    const SB_KEY = ['show_wifi', 'show_eth', 'show_bell'];\n"
"    const SB_ENV = [\n"
"      { tag: 'temp', label: '室内温度', icon: '🌡️' },\n"
"      { tag: 'hum',  label: '室内湿度', icon: '💧' },\n"
"      { tag: 'pm25', label: 'PM2.5',    icon: '🫁' },\n"
"      { tag: 'hcho', label: '甲醛',      icon: '☣️' },\n"
"    ];\n"
"    let sbLoaded = false;\n"
"    function sbBuildEnv() {\n"
"      const wrap = document.getElementById('sbEnvWrap');\n"
"      if (!wrap) return;\n"
"      const sensors = (Array.isArray(g_entities) ? g_entities : [])\n"
"        .filter(e => e && e.domain === 'sensor' && e.entity_id && e.enabled !== false)\n"
"        .sort((a, b) => String(a.entity_id).localeCompare(String(b.entity_id)));\n"
"      let opts = '<option value=\"\">自动(推断)</option>';\n"
"      sensors.forEach(e => {\n"
"        const nm = (e.name && e.name !== e.entity_id) ? (e.name + ' (' + e.entity_id + ')') : e.entity_id;\n"
"        opts += '<option value=\"' + e.entity_id.replace(/\"/g, '&quot;') + '\">' + nm.replace(/</g, '&lt;') + '</option>';\n"
"      });\n"
"      wrap.innerHTML = SB_ENV.map(v => `\n"
"        <div style=\"background:rgba(15,23,42,0.6); border:1px solid rgba(255,255,255,0.08); border-radius:10px; padding:12px;\">\n"
"          <label style=\"display:flex; align-items:center; gap:6px; font-size:13px; color:#cbd5e1; margin-bottom:8px;\">\n"
"            <input type=\"checkbox\" id=\"sb_en_${v.tag}\"> ${v.icon} ${v.label}\n"
"          </label>\n"
"          <select id=\"sb_ent_${v.tag}\" class=\"form-select\" style=\"width:100%; padding:6px 8px;\">${opts}</select>\n"
"        </div>`).join('');\n"
"    }\n"
"    function sbFill(data) {\n"
"      data = data || {};\n"
"      if (document.getElementById('sb_wifi')) document.getElementById('sb_wifi').checked = !!data.show_wifi;\n"
"      if (document.getElementById('sb_eth'))  document.getElementById('sb_eth').checked = !!data.show_eth;\n"
"      if (document.getElementById('sb_bell')) document.getElementById('sb_bell').checked = !!data.show_bell;\n"
"      SB_ENV.forEach(v => {\n"
"        const enEl = document.getElementById('sb_en_' + v.tag);\n"
"        const selEl = document.getElementById('sb_ent_' + v.tag);\n"
"        if (enEl) enEl.checked = !!data[v.tag + '_en'];\n"
"        if (selEl) selEl.value = data[v.tag + '_entity'] || '';\n"
"      });\n"
"    }\n"
"    function sbRefill() {\n"
"      sbLoaded = true;\n"
"      fetchHaEntitiesSafely().then(ents => {\n"
"        if (Array.isArray(ents)) g_entities = ents;\n"
"        sbBuildEnv();\n"
"      }).catch(() => { g_entities = g_entities || []; sbBuildEnv(); });\n"
"      fetch('/api/statusbar', { cache: 'no-store' })\n"
"        .then(res => res.ok ? res.json() : null)\n"
"        .then(sbFill)\n"
"        .catch(() => {});\n"
"    }\n"
"    function sbSave() {\n"
"      const p = { show_wifi: +!!document.getElementById('sb_wifi').checked,\n"
"                  show_eth:  +!!document.getElementById('sb_eth').checked,\n"
"                  show_bell: +!!document.getElementById('sb_bell').checked };\n"
"      SB_ENV.forEach(v => {\n"
"        const enEl = document.getElementById('sb_en_' + v.tag);\n"
"        const selEl = document.getElementById('sb_ent_' + v.tag);\n"
"        p[v.tag + '_en'] = enEl ? +enEl.checked : 1;\n"
"        p[v.tag + '_entity'] = (selEl && selEl.value) ? selEl.value : '';\n"
"      });\n"
"      fetch('/api/statusbar', {\n"
"        method: 'POST',\n"
"        headers: { 'Content-Type': 'application/json' },\n"
"        body: JSON.stringify(p)\n"
"      }).then(res => res.json())\n"
"        .then(res => { if (!res || !res.ok) throw new Error('设备未确认写入'); showToast('🎉 状态栏配置已保存并推送到对讲机,首页随即热更！'); })\n"
"        .catch(e => showToast('保存失败: ' + e, true));\n"
"    }\n"
"    let g_lockTextPickerIndex = -1;\n"
"    function testHaConnection() {\n"
"      showToast('🔍 正在测试连接 Home Assistant...');\n"
"      saveHaConfig();\n"
"      setTimeout(() => {\n"
"        fetchHaEntitiesSafely()\n"
"          .then(entities => {\n"
"            if (Array.isArray(entities) && entities.length > 0) {\n"
"              g_entities = entities;\n"
"              showToast(`🎉 连接成功！共检测到 ${entities.length} 个智能设备实体`);\n"
"            } else {\n"
"              showToast('⚠️ 未能获取到实体，请检查地址或 Token 是否正确', true);\n"
"            }\n"
"          }).catch(e => showToast('连接失败: ' + e, true));\n"
"      }, 300);\n"
"    }\n"
"\n"
"    let g_hideAdded = true;\n"
"\n"
"    function toggleHideAdded() {\n"
"      g_hideAdded = !g_hideAdded;\n"
"      const btn = document.getElementById('toggleHideAddedBtn');\n"
"      if (btn) {\n"
"        if (g_hideAdded) {\n"
"          btn.style.background = '#0284c7';\n"
"          btn.style.color = '#ffffff';\n"
"          btn.style.borderColor = '#38bdf8';\n"
"          btn.innerHTML = '<span>🚫 隐藏已添加 (开启)</span>';\n"
"        } else {\n"
"          btn.style.background = '#1e293b';\n"
"          btn.style.color = '#94a3b8';\n"
"          btn.style.borderColor = '#334155';\n"
"          btn.innerHTML = '<span>👁️ 显示全部 (含已添加)</span>';\n"
"        }\n"
"      }\n"
"      renderEntityList();\n"
"    }\n"
"\n"
"    function openDiscoveryModal(lockTextMode) {\n"
"      if (!lockTextMode) g_lockTextPickerIndex = -1;\n"
"      document.getElementById('discoveryTitle').innerText = lockTextMode ? '🔗 选择锁屏文本绑定实体' : '➕ 从 Home Assistant 添加智能设备卡片';\n"
"      document.getElementById('discoverySubtitle').innerText = lockTextMode ? '支持按实体分类筛选或搜索名称、entity_id，选择后自动显示状态和单位' : '支持空调、灯具、窗帘、开关、风扇、净化器、热水器、传感器、场景等专属 UI';\n"
"      \n"
"      const hideBtn = document.getElementById('toggleHideAddedBtn');\n"
"      if (hideBtn) {\n"
"        if (lockTextMode) {\n"
"          hideBtn.style.display = 'none';\n"
"        } else {\n"
"          hideBtn.style.display = 'flex';\n"
"          if (g_hideAdded) {\n"
"            hideBtn.style.background = '#0284c7';\n"
"            hideBtn.style.color = '#ffffff';\n"
"            hideBtn.style.borderColor = '#38bdf8';\n"
"            hideBtn.innerHTML = '<span>🚫 隐藏已添加 (开启)</span>';\n"
"          } else {\n"
"            hideBtn.style.background = '#1e293b';\n"
"            hideBtn.style.color = '#94a3b8';\n"
"            hideBtn.style.borderColor = '#334155';\n"
"            hideBtn.innerHTML = '<span>👁️ 显示全部 (含已添加)</span>';\n"
"          }\n"
"        }\n"
"      }\n"
"\n"
"      document.getElementById('discoveryModal').style.display = 'flex';\n"
"      if (g_entities.length === 0) {\n"
"        showToast('🔍 正在拉取 Home Assistant 实体...');\n"
"        fetchHaEntitiesSafely()\n"
"          .then(entities => {\n"
"            g_entities = entities;\n"
"            renderEntityList();\n"
"          }).catch(e => showToast('获取实体失败: ' + e, true));\n"
"      } else {\n"
"        renderEntityList();\n"
"      }\n"
"    }\n"
"\n"
"    let g_selectedArea = 'all';\n"
"\n"
"    function closeDiscoveryModal() {\n"
"      document.getElementById('discoveryModal').style.display = 'none';\n"
"      g_lockTextPickerIndex = -1;\n"
"      g_layoutEntityPicker = false;\n"
"    }\n"
"\n"
"    function filterDomain(dom, btn) {\n"
"      g_selectedDomain = dom;\n"
"      document.querySelectorAll('#domainFilters button').forEach(b => b.classList.remove('active'));\n"
"      if (btn) btn.classList.add('active');\n"
"      renderEntityList();\n"
"    }\n"
"\n"
"    function filterArea(area, btn) {\n"
"      g_selectedArea = area;\n"
"      document.querySelectorAll('#areaFilters button').forEach(b => b.classList.remove('active'));\n"
"      if (btn) btn.classList.add('active');\n"
"      renderEntityList();\n"
"    }\n"
"\n"
"    function updateAreaFilters() {\n"
"      const wrap = document.getElementById('areaFilters');\n"
"      if (!wrap) return;\n"
"      const areaSet = new Set();\n"
"      let hasUnassigned = false;\n"
"      g_entities.forEach(e => {\n"
"        if (e.area && e.area.trim()) areaSet.add(e.area.trim());\n"
"        else hasUnassigned = true;\n"
"      });\n"
"      const areas = Array.from(areaSet).sort();\n"
"      let html = `<button class=\"btn-secondary ${g_selectedArea === 'all' ? 'active' : ''}\" style=\"padding:4px 9px;font-size:11px;\" onclick=\"filterArea('all', this)\">全部区域 (${g_entities.length})</button>`;\n"
"      areas.forEach(a => {\n"
"        const count = g_entities.filter(e => e.area === a).length;\n"
"        html += `<button class=\"btn-secondary ${g_selectedArea === a ? 'active' : ''}\" style=\"padding:4px 9px;font-size:11px;\" onclick=\"filterArea('${a}', this)\">${a} (${count})</button>`;\n"
"      });\n"
"      if (hasUnassigned) {\n"
"        const unassignedCount = g_entities.filter(e => !e.area || !e.area.trim()).length;\n"
"        html += `<button class=\"btn-secondary ${g_selectedArea === '__none__' ? 'active' : ''}\" style=\"padding:4px 9px;font-size:11px;\" onclick=\"filterArea('__none__', this)\">未分配 (${unassignedCount})</button>`;\n"
"      }\n"
"      wrap.innerHTML = html;\n"
"    }\n"
"\n"
"    function renderEntityList() {\n"
"      updateAreaFilters();\n"
"      const wrap = document.getElementById('entityListWrap');\n"
"      const kw = (document.getElementById('entSearchInput').value || '').trim().toLowerCase();\n"
"      \n"
"      const addedSet = new Set(g_cards.map(c => c.entity_id));\n"
"      const totalAddedCount = g_entities.filter(e => addedSet.has(e.entity_id)).length;\n"
"\n"
"      let filtered = g_entities;\n"
"      if (g_selectedDomain !== 'all') {\n"
"        filtered = filtered.filter(e => e.domain === g_selectedDomain);\n"
"      }\n"
"      if (g_selectedArea === '__none__') {\n"
"        filtered = filtered.filter(e => !e.area || !e.area.trim());\n"
"      } else if (g_selectedArea !== 'all') {\n"
"        filtered = filtered.filter(e => e.area === g_selectedArea);\n"
"      }\n"
"      if (kw) {\n"
"        filtered = filtered.filter(e => (e.entity_id && e.entity_id.toLowerCase().includes(kw)) || (e.name && e.name.toLowerCase().includes(kw)) || (e.area && e.area.toLowerCase().includes(kw)));\n"
"      }\n"
"\n"
"      // Filter out already added devices if in card add mode and g_hideAdded is active\n"
"      if (g_lockTextPickerIndex < 0 && !g_layoutEntityPicker && g_hideAdded) {\n"
"        filtered = filtered.filter(e => !addedSet.has(e.entity_id));\n"
"      }\n"
"\n"
"      const statsEl = document.getElementById('entityCountStats');\n"
"      if (statsEl) {\n"
"        if (g_lockTextPickerIndex >= 0) {\n"
"          statsEl.innerHTML = `匹配 <b style=\"color:#38bdf8;\">${filtered.length}</b> / ${g_entities.length} 个`;\n"
"        } else if (g_layoutEntityPicker) {\n"
"          statsEl.innerHTML = `匹配 <b style=\"color:#38bdf8;\">${filtered.length}</b> / ${g_entities.length} 个 · 点击「绑定到组件」`;\n"
"        } else {\n"
"          statsEl.innerHTML = `匹配 <b style=\"color:#38bdf8;\">${filtered.length}</b> / ${g_entities.length} 个 · 已添加 <b style=\"color:#22c55e;\">${totalAddedCount}</b> 个`;\n"
"        }\n"
"      }\n"
"\n"
"      if (filtered.length === 0) {\n"
"        wrap.innerHTML = '<div style=\"grid-column:1/-1;text-align:center;padding:40px;color:#64748b;\">未找到匹配的 Home Assistant 智能设备实体</div>';\n"
"        return;\n"
"      }\n"
"\n"
"      const domainIcons = {\n"
"        climate: '❄️ 空调',\n"
"        light: '💡 灯具',\n"
"        cover: '🪟 窗帘',\n"
"        switch: '🔌 开关',\n"
"        fan: '🌀 风扇',\n"
"        water_heater: '♨️ 热水器',\n"
"        sensor: '📊 传感器',\n"
"        scene: '✨ 场景',\n"
"        script: '📜 脚本'\n"
"      };\n"
"\n"
"      wrap.innerHTML = filtered.map(e => {\n"
"        const isAdded = (g_lockTextPickerIndex < 0 && !g_layoutEntityPicker) && addedSet.has(e.entity_id);\n"
"        const isBoundLock = (g_lockTextPickerIndex >= 0) && g_lockText[g_lockTextPickerIndex] && (g_lockText[g_lockTextPickerIndex].entity_id === e.entity_id);\n"
"\n"
"        let cardBg = '#1e293b';\n"
"        let cardBd = '#334155';\n"
"        let opacity = '1';\n"
"        if (isAdded) {\n"
"          cardBg = '#0f172a';\n"
"          cardBd = '#1e293b';\n"
"          opacity = '0.75';\n"
"        } else if (isBoundLock) {\n"
"          cardBg = '#064e3b22';\n"
"          cardBd = '#059669';\n"
"        }\n"
"\n"
"        let actionBtnHtml = '';\n"
"        if (g_layoutEntityPicker) {\n"
"          const alreadyBound = g_selectedComp ? findCompById(g_selectedComp) : null;\n"
"          const isThisBound = alreadyBound && alreadyBound.type === 'entity' && alreadyBound.entity_id === e.entity_id;\n"
"          if (isThisBound) {\n"
"            actionBtnHtml = `<button class=\"btn-secondary\" style=\"padding:6px 12px;font-size:12px;width:100%;justify-content:center;background:#064e3b;border-color:#059669;color:#34d399;\" disabled>✓ 当前已绑定</button>`;\n"
"          } else {\n"
"            actionBtnHtml = `<button class=\"btn-primary\" style=\"padding:6px 12px;font-size:12px;width:100%;justify-content:center;\" onclick=\"addEntityById('${e.entity_id}')\">🔗 绑定到组件</button>`;\n"
"          }\n"
"        } else if (g_lockTextPickerIndex >= 0) {\n"
"          if (isBoundLock) {\n"
"            actionBtnHtml = `<button class=\"btn-secondary\" style=\"padding:6px 12px;font-size:12px;width:100%;justify-content:center;background:#064e3b;border-color:#059669;color:#34d399;\" disabled>✓ 已绑定此位置</button>`;\n"
"          } else {\n"
"            actionBtnHtml = `<button class=\"btn-primary\" style=\"padding:6px 12px;font-size:12px;width:100%;justify-content:center;\" onclick=\"addEntityById('${e.entity_id}')\">🔗 绑定到此位置</button>`;\n"
"          }\n"
"        } else {\n"
"          if (isAdded) {\n"
"            actionBtnHtml = `<button class=\"btn-secondary\" style=\"padding:6px 12px;font-size:12px;width:100%;justify-content:center;background:#1e293b;border-color:#334155;color:#64748b;cursor:not-allowed;\" disabled>✅ 已添加至屏幕</button>`;\n"
"          } else {\n"
"            actionBtnHtml = `<button class=\"btn-primary\" style=\"padding:6px 12px;font-size:12px;width:100%;justify-content:center;\" onclick=\"addEntityById('${e.entity_id}')\">➕ 添加到屏幕</button>`;\n"
"          }\n"
"        }\n"
"\n"
"        return `\n"
"          <div style=\"background:${cardBg};border:1px solid ${cardBd};opacity:${opacity};border-radius:12px;padding:14px;display:flex;flex-direction:column;justify-content:space-between;gap:10px;transition:all 0.2s;\">\n"
"            <div>\n"
"              <div style=\"display:flex;justify-content:space-between;align-items:center;margin-bottom:6px;gap:6px;flex-wrap:wrap;\">\n"
"                <div style=\"display:flex;gap:4px;align-items:center;\">\n"
"                  <span style=\"font-size:11px;padding:2px 6px;border-radius:4px;background:#0284c7;color:#fff;font-weight:600;\">${domainIcons[e.domain] || e.domain}</span>\n"
"                  ${e.area ? `<span style=\"font-size:11px;padding:2px 6px;border-radius:4px;background:#0f766e;color:#5eead4;font-weight:600;\">📍 ${e.area}</span>` : `<span style=\"font-size:11px;padding:2px 6px;border-radius:4px;background:#334155;color:#94a3b8;\">未分配</span>`}\n"
"                  ${isAdded ? `<span style=\"font-size:11px;padding:2px 6px;border-radius:4px;background:#14532d;color:#86efac;font-weight:600;\">已在屏幕</span>` : ''}\n"
"                </div>\n"
"                <span style=\"font-size:12px;color:#38bdf8;\">${e.state || 'off'}${e.unit ? ' ' + e.unit : ''}</span>\n"
"              </div>\n"
"              <div style=\"font-size:14px;font-weight:600;color:#f8fafc;word-break:break-all;\">${e.name || e.entity_id}</div>\n"
"              <div style=\"font-size:11px;color:#64748b;font-family:monospace;word-break:break-all;margin-top:2px;\">${e.entity_id}</div>\n"
"            </div>\n"
"            ${actionBtnHtml}\n"
"          </div>\n"
"        `;\n"
"      }).join('');\n"
"    }\n"
"\n"
"    function addEntityById(entId) {\n"
"      const ent = g_entities.find(e => e.entity_id === entId);\n"
"      if (!ent) return;\n"
"\n"
"      if (g_layoutEntityPicker) {\n"
"        const comp = g_selectedComp ? findCompById(g_selectedComp) : null;\n"
"        if (!comp || comp.type !== 'entity') {\n"
"          g_layoutEntityPicker = false;\n"
"          closeDiscoveryModal();\n"
"          return;\n"
"        }\n"
"        const wasFresh = !comp.entity_id_was_bound && !comp.entity_id;\n"
"        comp.entity_id = ent.entity_id;\n"
"        comp.domain = ent.domain || comp.domain || 'light';\n"
"        if (!comp.name) comp.name = ent.name || ent.entity_id;\n"
"        if (!comp.icon) comp.icon = (ent.icon || '');\n"
"        if (!comp.options) comp.options = {};\n"
"        // Fresh bind of an empty comp: auto-check \"内联操作按钮\" (show_actions) for the domains\n"
"        // whose inline controls appear by tile size on the panel (mirrors nhkefus's always-on look\n"
"        // as a default; the user can still uncheck to hide controls). Non-control domains get 0.\n"
"        if (wasFresh) {\n"
"          // Domains whose inline controls appear by tile size on the panel (mirrors nhkefus's\n"
"          // always-on look as a default; the user can still uncheck to hide controls).\n"
"          if (ent.domain === 'cover' || ent.domain === 'climate' || ent.domain === 'light' || ent.domain === 'fan') {\n"
"            comp.options.show_actions = 1;\n"
"          } else {\n"
"            comp.options.show_actions = 0;\n"
"          }\n"
"        }\n"
"        comp.entity_id_was_bound = true;\n"
"        g_layoutEntityPicker = false;\n"
"        closeDiscoveryModal();\n"
"        renderEditorCanvas();\n"
"        renderScreenTabs();\n"
"        fillEntityForm(comp);\n"
"        showToast('🔗 已绑定实体 ' + (ent.name || ent.entity_id) + ' 到组件');\n"
"        return;\n"
"      }\n"
"\n"
"      if (g_lockTextPickerIndex >= 0) {\n"
"        // 锁屏文字编辑已随裁剪移除(openDiscoveryModal/closeDiscoveryModal 会写回 -1)\n"
"        g_lockTextPickerIndex = -1;\n"
"        closeDiscoveryModal();\n"
"        return;\n"
"      }\n"
"\n"
"      if (g_cards.some(c => c.entity_id === ent.entity_id)) {\n"
"        showToast(`⚠️ 该设备「${ent.name || ent.entity_id}」已在屏幕卡片中，不可重复添加！`, true);\n"
"        return;\n"
"      }\n"
"\n"
"      let tpl = 'switch';\n"
"      if (ent.domain === 'climate') tpl = 'climate';\n"
"      else if (ent.domain === 'light') tpl = 'light';\n"
"      else if (ent.domain === 'cover') tpl = 'cover';\n"
"      else if (ent.domain === 'fan') tpl = 'fan';\n"
"      else if (ent.domain === 'water_heater') tpl = 'water_heater';\n"
"      else if (ent.domain === 'sensor') tpl = 'sensor';\n"
"      else if (ent.domain === 'scene' || ent.domain === 'script') tpl = 'scene';\n"
"\n"
"      const newCard = {\n"
"        id: 'c_' + Date.now(),\n"
"        entity_id: ent.entity_id,\n"
"        name: ent.name || ent.entity_id,\n"
"        area: ent.area || '',\n"
"        type: tpl,\n"
"        icon: tpl,\n"
"        show_on_home: 0\n"
"      };\n"
"\n"
"      g_cards.push(newCard);\n"
"      renderCards();\n"
"      closeDiscoveryModal();\n"
"      saveCardsConfig(true, `🎉 已添加卡片「${newCard.name}」${newCard.area ? `(📍 ${newCard.area})` : ''} 并实时同步到屏幕！`);\n"
"    }\n"
"\n"
"    function loadCards() {\n"
"      fetch('/api/cards')\n"
"        .then(res => res.json())\n"
"        .then(cards => {\n"
"          g_cards = Array.isArray(cards) ? cards : [];\n"
"          // 如果卡片没有 area 且实体列表已有，自动回填 area\n"
"          if (g_entities && g_entities.length > 0) {\n"
"            g_cards.forEach(c => {\n"
"              if (!c.area) {\n"
"                const found = g_entities.find(e => e.entity_id === c.entity_id);\n"
"                if (found && found.area) c.area = found.area;\n"
"              }\n"
"            });\n"
"          }\n"
"          renderCards();\n"
"        }).catch(e => console.log('loadCards err:', e));\n"
"    }\n"
"\n"
"    function clearAllCards() {\n"
"      showModalConfirm(\n"
"        '清空所有卡片',\n"
"        '确定要清空删除所有 HA 设备卡片吗？\\n屏幕将只保留首页 3 路开关中控。',\n"
"        () => {\n"
"          g_cards = [];\n"
"          renderCards();\n"
"          saveCardsConfig(true, '🗑️ 所有卡片已清空并已实时同步到屏幕！');\n"
"        },\n"
"        true,\n"
"        '🗑️'\n"
"      );\n"
"    }\n"
"\n"
"    function renderCards() {\n"
"      const container = document.getElementById('cardsContainer');\n"
"      const summary = document.getElementById('cardsSummary');\n"
"      summary.innerText = `已配置 ${g_cards.length} 个 HA 设备卡片 (统一汇总于滑动最后一屏『HA 设备列表』并可弹窗交互)`;\n"
"\n"
"      if (g_cards.length === 0) {\n"
"        container.innerHTML = `\n"
"          <div class=\"slot-card\" style=\"grid-column:1/-1;text-align:center;padding:50px 20px;\">\n"
"            <div style=\"font-size:40px;margin-bottom:12px;\">📱</div>\n"
"            <h3 style=\"font-size:16px;color:#f8fafc;margin-bottom:8px;\">当前未配置额外 HA 设备</h3>\n"
"            <p style=\"font-size:13px;color:#94a3b8;max-width:500px;margin:0 auto 20px auto;\">\n"
"              您可以点击下方按钮发现并添加智能家居设备，添加后可在屏幕末尾的【HA 设备列表】中快速查看，或在多屏磁贴中添加为独立磁贴组件。\n"
"            </p>\n"
"            <button class=\"btn-primary\" onclick=\"openDiscoveryModal()\">🔍 立即发现并添加 HA 设备卡片</button>\n"
"          </div>\n"
"        `;\n"
"        return;\n"
"      }\n"
"\n"
"      const typeOptions = [\n"
"        { val: 'climate', label: '❄️ 智能空调 / 温控器' },\n"
"        { val: 'light', label: '💡 调光调色智能灯' },\n"
"        { val: 'cover', label: '🪟 智能窗帘 / 卷帘' },\n"
"        { val: 'switch', label: '🔌 智能开关 / 插座' },\n"
"        { val: 'fan', label: '🌀 空气净化器 / 风扇' },\n"
"        { val: 'water_heater', label: '♨️ 智能热水器' },\n"
"        { val: 'sensor', label: '📊 环境 / 功率传感器' },\n"
"        { val: 'scene', label: '✨ 场景 / 一键执行' }\n"
"      ];\n"
"\n"
"      container.innerHTML = g_cards.map((c, idx) => {\n"
"        const isDef = (_cachedSysSettings && _cachedSysSettings.default_page_type === 2 && _cachedSysSettings.default_page_entity === c.entity_id);\n"
"        return `\n"
"        <div class=\"slot-card\" style=\"border:1px solid ${isDef ? '#f59e0b' : 'rgba(56, 189, 248, 0.2)'};background:${isDef ? 'rgba(30, 20, 10, 0.7)' : 'rgba(15, 23, 42, 0.6)'};\">\n"
"          <div class=\"slot-header\">\n"
"            <div style=\"display:flex;align-items:center;gap:6px;flex-wrap:wrap;\">\n"
"              <span style=\"font-weight:600;font-size:15px;color:${isDef ? '#fbbf24' : '#f8fafc'};\">📄 #${idx + 1}</span>\n"
"              ${c.area ? `<span style=\"background:#0f766e;color:#5eead4;padding:2px 8px;border-radius:6px;font-size:11px;font-weight:600;\">📍 ${c.area}</span>` : `<span style=\"background:#334155;color:#94a3b8;padding:2px 8px;border-radius:6px;font-size:11px;\">未分配区域</span>`}\n"
"              <span style=\"background:#1e293b;color:#38bdf8;border:1px solid #334155;padding:2px 8px;border-radius:6px;font-size:11px;\">📋 设备中心收纳</span>\n"
"              ${isDef ? `<span style=\"background:#78350f;color:#fcd34d;border:1px solid #f59e0b;padding:2px 8px;border-radius:6px;font-size:11px;font-weight:700;\">★ 默认主页</span>` : ''}\n"
"            </div>\n"
"            <div style=\"display:flex;gap:6px;align-items:center;\">\n"
"              ${!isDef ? `<button class=\"btn-secondary\" style=\"padding:3px 8px;font-size:11px;color:#38bdf8;border-color:rgba(56,189,248,0.4);\" onclick=\"setAsDefaultPage(2, '${c.entity_id}', '${c.name || c.entity_id}')\">★ 设为默认页</button>` : ''}\n"
"              <button class=\"btn-secondary\" style=\"padding:3px 8px;font-size:11px;\" onclick=\"moveCard(${idx}, -1)\" ${idx === 0 ? 'disabled' : ''}>⬆️ 上移</button>\n"
"              <button class=\"btn-secondary\" style=\"padding:3px 8px;font-size:11px;\" onclick=\"moveCard(${idx}, 1)\" ${idx === g_cards.length - 1 ? 'disabled' : ''}>⬇️ 下移</button>\n"
"              <button class=\"btn-secondary\" style=\"padding:3px 8px;font-size:11px;border-color:#f43f5e;color:#fda4af;\" onclick=\"deleteCard(${idx})\">🗑️ 删除</button>\n"
"            </div>\n"
"          </div>\n"
"          \n"
"          <div class=\"form-group\">\n"
"            <label class=\"form-label\">卡片专属 UI 操控模板</label>\n"
"            <select class=\"form-select\" onchange=\"g_cards[${idx}].type = this.value; g_cards[${idx}].icon = this.value; saveCardsConfig(true);\">\n"
"              ${typeOptions.map(opt => `<option value=\"${opt.val}\" ${c.type === opt.val ? 'selected' : ''}>${opt.label}</option>`).join('')}\n"
"            </select>\n"
"          </div>\n"
"\n"
"          <div class=\"form-group\">\n"
"            <label class=\"form-label\">屏幕显示名称</label>\n"
"            <input type=\"text\" class=\"form-input\" value=\"${c.name}\" oninput=\"g_cards[${idx}].name = this.value\" onchange=\"saveCardsConfig(true)\">\n"
"          </div>\n"
"\n"
"          <div class=\"form-group\">\n"
"            <label class=\"form-label\">所属房间/区域 (Area)</label>\n"
"            <input type=\"text\" class=\"form-input\" value=\"${c.area || ''}\" placeholder=\"例如：客厅 / 主卧 / 书房\" oninput=\"g_cards[${idx}].area = this.value\" onchange=\"saveCardsConfig(true);renderCards();\">\n"
"          </div>\n"
"\n"
"          <div class=\"form-group\">\n"
"            <label class=\"form-label\">关联 HA 实体 ID (Entity ID)</label>\n"
"            <input type=\"text\" class=\"form-input\" value=\"${c.entity_id}\" readonly style=\"background:#0b0f17;color:#94a3b8;font-family:monospace;font-size:12px;\">\n"
"          </div>\n"
"\n"
"          <div class=\"form-group\" style=\"display:flex;align-items:center;justify-content:space-between;background:rgba(15,23,42,0.5);padding:10px 14px;border-radius:8px;border:1px solid rgba(255,255,255,0.06);margin-top:12px;\">\n"
"            <div>\n"
"              <div style=\"font-size:13px;font-weight:600;color:#f8fafc;\">🏠 在首页左右滑动显示该卡片</div>\n"
"              <div style=\"font-size:11px;color:#94a3b8;margin-top:2px;\">开启后可在屏幕首页自由左右滑动至该卡片；关闭则仅在 HA 设备列表以点击弹窗形式交互</div>\n"
"            </div>\n"
"            <label class=\"switch\" style=\"margin:0;flex-shrink:0;\">\n"
"              <input type=\"checkbox\" ${c.show_on_home ? 'checked' : ''} onchange=\"g_cards[${idx}].show_on_home = this.checked ? 1 : 0; saveCardsConfig(true); renderCards();\">\n"
"              <span class=\"slider\"></span>\n"
"            </label>\n"
"          </div>\n"
"        </div>\n"
"        `;\n"
"      }).join('');\n"
"      refreshDefaultPageDropdowns();\n"
"    }\n"
"\n"
"    function moveCard(idx, dir) {\n"
"      const target = idx + dir;\n"
"      if (target < 0 || target >= g_cards.length) return;\n"
"      const tmp = g_cards[idx];\n"
"      g_cards[idx] = g_cards[target];\n"
"      g_cards[target] = tmp;\n"
"      renderCards();\n"
"      saveCardsConfig(true, '卡片顺序已更新并同步到屏幕！');\n"
"    }\n"
"\n"
"    function deleteCard(idx) {\n"
"      const cardName = g_cards[idx] ? g_cards[idx].name : '';\n"
"      showModalConfirm(\n"
"        '删除卡片确认',\n"
"        `确定要从屏幕移除卡片「${cardName}」吗？`,\n"
"        () => {\n"
"          g_cards.splice(idx, 1);\n"
"          renderCards();\n"
"          saveCardsConfig(true, `🗑️ 已删除卡片「${cardName}」并实时同步到屏幕！`);\n"
"        },\n"
"        true,\n"
"        '🗑️'\n"
"      );\n"
"    }\n"
"\n"
"    function saveCardsConfig(silent = false, customMsg = '') {\n"
"      // 对讲机后端无 bulk save: 先 GET 现状, diff 出新增/改名(要 POST)与移除(要 DELETE)卡片\n"
"      fetch('/api/cards', { cache: 'no-store' })\n"
"        .then(r => r.json())\n"
"        .then(remote => {\n"
"          const remArr = Array.isArray(remote) ? remote : [];\n"
"          const remSet = new Set(remArr.map(c => c.entity_id));\n"
"          const locSet = new Set(g_cards.map(c => c.entity_id));\n"
"          const toPost = g_cards.filter(c => !remSet.has(c.entity_id) ||\n"
"            (remArr.find(r => r.entity_id === c.entity_id &&\n"
"              (r.name !== (c.name || c.entity_id) || (r.area || '') !== (c.area || '')))));\n"
"          const toDel = remArr.filter(r => !locSet.has(r.entity_id));\n"
"          return toDel.reduce((p, r) =>\n"
"            p.then(() => fetch('/api/cards?entity_id=' + encodeURIComponent(r.entity_id), { method: 'DELETE' })), Promise.resolve())\n"
"          .then(() => toPost.reduce((p, c) =>\n"
"            p.then(() => fetch('/api/cards', {\n"
"              method: 'POST',\n"
"              headers: { 'Content-Type': 'application/json' },\n"
"              body: JSON.stringify({ entity_id: c.entity_id, name: c.name || c.entity_id, area: c.area || '' })\n"
"            }).then(r => r.json())), Promise.resolve()));\n"
"        })\n"
"        .then(() => {\n"
"          if (!silent) {\n"
"            showToast(customMsg || '🎉 卡片配置已同步到对讲机 Dashboard！');\n"
"          } else if (customMsg) {\n"
"            showToast(customMsg);\n"
"          }\n"
"        }).catch(e => showToast('保存失败: ' + e));\n"
"    }\n"
"\n"
"    // Icon definitions: maps internal key -> {aqara, label}\n"
"    // 14 authentic 20x20 system icons dynamically loaded from firmware /usr/share/aqgui/...:\n"
"    const ICONS = [\n"
"      { key: 'spotlight',    aqara: 'spotlight_a',       label: '射灯' },\n"
"      { key: 'spotlight_b',  aqara: 'spotlight_b',       label: '筒灯' },\n"
"      { key: 'chandelier',   aqara: 'chandelier_c',      label: '吊灯' },\n"
"      { key: 'chandelier_a', aqara: 'chandelier_a',      label: '花灯' },\n"
"      { key: 'ceiling',      aqara: 'ceiling_light',     label: '吸顶灯' },\n"
"      { key: 'ceiling_a',    aqara: 'ceiling_light_a',   label: '圆形吸顶灯' },\n"
"      { key: 'downlights',   aqara: 'downlights_light',  label: '射灯组' },\n"
"      { key: 'lamp',         aqara: 'table_lamp_a',      label: '台灯' },\n"
"      { key: 'floor_lamp',   aqara: 'floor_lamp',        label: '落地灯' },\n"
"      { key: 'bulb',         aqara: 'light_bulb',        label: '灯泡' },\n"
"      { key: 'strip_light',  aqara: 'strip_light',       label: '灯带' },\n"
"      { key: 'switch',       aqara: 'switch',            label: '开关' },\n"
"      { key: 'curtain',      aqara: 'curtain_a',         label: '窗帘' },\n"
"      { key: 'ac',           aqara: 'air_conditioning',  label: '空调' }\n"
"    ];\n"
"\n"
"    // Map aqara icon name -> internal key\n"
"    function aqaraToKey(aqaraName) {\n"
"      if (!aqaraName) return 'spotlight';\n"
"      const m = {\n"
"        spotlight_a: 'spotlight', spotlight_b: 'spotlight_b', spotlight: 'spotlight',\n"
"        chandelier_c: 'chandelier', chandelier_a: 'chandelier_a', chandelier_b: 'chandelier', chandelier: 'chandelier',\n"
"        ceiling_light: 'ceiling', ceiling_light_a: 'ceiling_a', ceiling_light_b: 'ceiling', ceiling: 'ceiling',\n"
"        downlights_light: 'downlights', downlights: 'downlights', downlight: 'downlights',\n"
"        table_lamp_a: 'lamp', table_lamp_b: 'lamp', lamp_a: 'lamp', lamp_b: 'lamp', lamp: 'lamp', table_lamp: 'lamp',\n"
"        floor_lamp: 'floor_lamp', floor_lamp_a: 'floor_lamp',\n"
"        light_bulb: 'bulb', bulb: 'bulb',\n"
"        strip_light: 'strip_light',\n"
"        switch: 'switch',\n"
"        curtain_a: 'curtain', curtain_b: 'curtain', curtain: 'curtain',\n"
"        air_conditioning: 'ac', ac: 'ac', fan: 'ac', socket: 'switch'\n"
"      };\n"
"      return m[aqaraName] || 'spotlight';\n"
"    }\n"
"\n"
"    function keyToAqara(k) {\n"
"      const found = ICONS.find(item => item.key === k);\n"
"      return found ? found.aqara : (k || 'spotlight_a');\n"
"    }\n"
"\n"
"    function buildIconPicker(pickerId, hiddenId, selectedKey, onChange, themeItems) {\n"
"      const container = document.getElementById(pickerId);\n"
"      if (!container) return;\n"
"      container.innerHTML = '';\n"
"      const items = (themeItems && themeItems.length) ? themeItems : ICONS.map(i => ({ k: i.key, aqara: i.aqara, label: i.label }));\n"
"      items.forEach(icon => {\n"
"        const btn = document.createElement('div');\n"
"        btn.className = 'icon-pick-btn' + (icon.k === selectedKey ? ' selected' : '');\n"
"        btn.dataset.key = icon.k;\n"
"        btn.dataset.aqara = icon.aqara || '';\n"
"        btn.title = icon.label;\n"
"\n"
"        const img = document.createElement('img');\n"
"        const thumb = icon.k.indexOf('_nor') >= 0 || imageKeyIsTheme(icon.k) ? themeIconThumb(icon.k) : '';\n"
"        if (thumb) img.src = thumb; else img.style.display = 'none'; // 对讲机无 get_icon 后端: 纯文字标签\n"
"        img.alt = icon.label;\n"
"        img.style.width = '26px';\n"
"        img.style.height = '26px';\n"
"        img.style.imageRendering = 'pixelated';\n"
"        img.onerror = () => { img.style.display = 'none'; };   // 主题缩略缺图时回落文字标签\n"
"\n"
"        const lbl = document.createElement('span');\n"
"        lbl.textContent = icon.label;\n"
"\n"
"        btn.appendChild(img);\n"
"        btn.appendChild(lbl);\n"
"        btn.onclick = () => {\n"
"          container.querySelectorAll('.icon-pick-btn').forEach(b => b.classList.remove('selected'));\n"
"          btn.classList.add('selected');\n"
"          const hid = document.getElementById(hiddenId);\n"
"          if (hid) { hid.value = icon.k; hid.dataset.aqara = icon.aqara || ''; }\n"
"          if (onChange) onChange();\n"
"        };\n"
"        container.appendChild(btn);\n"
"      });\n"
"    }\n"
"\n"
"    // Entity icon picker: 主题图片(带缩略图)+ 默认字形两组。\n"
"    // rawIcon 可为 <key>_nor(主题 art)、control_*(控制图)或 aqara key(旧数据)。\n"
"    function imageKeyIsTheme(k) {\n"
"      return /^[a-z0-9_]+$/.test(k || '');\n"
"    }\n"
"\n"
"    function buildEntityIconPicker(rawIcon) {\n"
"      // 主题图 key(<key>_nor / control_* / lay_*)原样保留;旧数据(aqara 名)走映射。\n"
"      const isThemeKey = (v) => v && /^(?:[a-z0-9_]+_nor|[a-z0-9_]+_abnor|control_[a-z0-9_]+|lay_[a-z0-9_]+_\\d+)$/.test(v);\n"
"      const key = isThemeKey(rawIcon) ? rawIcon : (rawIcon ? aqaraToKey(rawIcon) : '');\n"
"      buildIconPicker('entityIconPicker', 'entityIconInput', key, onEntityFieldChange, THEME_ICON_KEYS);\n"
"      const hid = document.getElementById('entityIconInput');\n"
"      if (hid) { hid.value = key; }\n"
"    }\n"
"\n"
"    // Keep the hex text in sync with the <input type=color> picker.\n"
"    // Picking a color (or typing a valid hex) AUTO-enables the bg/border\n"
"    // checkbox, so a chosen color can never be silently dropped on save.\n"
"    function syncEntityBgHex() {\n"
"      const c = document.getElementById('entityBgColor');\n"
"      const h = document.getElementById('entityBgHex');\n"
"      const en = document.getElementById('entityBgEnable');\n"
"      if (c && h) h.value = c.value;\n"
"      if (en) en.checked = true;\n"
"    }\n"
"    function syncEntityBgColor() {\n"
"      const h = document.getElementById('entityBgHex');\n"
"      const c = document.getElementById('entityBgColor');\n"
"      const en = document.getElementById('entityBgEnable');\n"
"      if (h && c) {\n"
"        const v = (h.value || '').trim();\n"
"        if (/^#[0-9a-fA-F]{6}$/.test(v)) {\n"
"          c.value = v.toLowerCase();\n"
"          if (en) en.checked = true;\n"
"        }\n"
"      }\n"
"    }\n"
"    function syncEntityBorderHex() {\n"
"      const c = document.getElementById('entityBorderColor');\n"
"      const h = document.getElementById('entityBorderHex');\n"
"      const en = document.getElementById('entityBorderEnable');\n"
"      if (c && h) h.value = c.value;\n"
"      if (en) en.checked = true;\n"
"    }\n"
"    function syncEntityBorderColor() {\n"
"      const h = document.getElementById('entityBorderHex');\n"
"      const c = document.getElementById('entityBorderColor');\n"
"      const en = document.getElementById('entityBorderEnable');\n"
"      if (h && c) {\n"
"        const v = (h.value || '').trim();\n"
"        if (/^#[0-9a-fA-F]{6}$/.test(v)) {\n"
"          c.value = v.toLowerCase();\n"
"          if (en) en.checked = true;\n"
"        }\n"
"      }\n"
"    }\n"
"    function syncEntityNameColorHex() {\n"
"      const c = document.getElementById('entityNameColor');\n"
"      const h = document.getElementById('entityNameHex');\n"
"      const en = document.getElementById('entityNameColorEnable');\n"
"      if (c && h) h.value = c.value;\n"
"      if (en) en.checked = true;\n"
"    }\n"
"    function syncEntityNameColor() {\n"
"      const h = document.getElementById('entityNameHex');\n"
"      const c = document.getElementById('entityNameColor');\n"
"      const en = document.getElementById('entityNameColorEnable');\n"
"      if (h && c) {\n"
"        const v = (h.value || '').trim();\n"
"        if (/^#[0-9a-fA-F]{6}$/.test(v)) {\n"
"          c.value = v.toLowerCase();\n"
"          if (en) en.checked = true;\n"
"        }\n"
"      }\n"
"    }\n"
"\n"
"    // Stores switch config fetched before pickers are ready\n"
"    let _pendingSwitchConfig = null;\n"
"\n"
"    let _cachedSysSettings = {};\n"
"    function loadHardwareSettings() {\n"
"      fetch('/api/backlight', { cache: 'no-store' })\n"
"        .then(res => res.json())\n"
"        .then(data => {\n"
"          if (data.duty === undefined) return;\n"
"          const rng = document.getElementById('rngBrightness');\n"
"          if (rng) rng.value = data.duty;\n"
"          const txt = document.getElementById('txtBrightness');\n"
"          if (txt) txt.innerText = data.duty + '%';\n"
"        }).catch(e => console.log('loadHardwareSettings err:', e));\n"
"    }\n"
"\n"
"    function setBrightnessNow() {\n"
"      const rng = document.getElementById('rngBrightness');\n"
"      if (!rng) return;\n"
"      const duty = parseInt(rng.value) || 80;\n"
"      fetch('/api/backlight', {\n"
"        method: 'POST',\n"
"        headers: { 'Content-Type': 'application/json' },\n"
"        body: JSON.stringify({ duty: duty })\n"
"      }).then(res => res.json()).then(() => showToast('已设为 ' + duty + '% 亮度')).catch(() => {});\n"
"    }\n"
"\n"
"    function refreshDefaultPageDropdowns() {} // 无默认页概念: 下拉/默认页不影响屏上排序\n"
"\n"
"    function setAsDefaultPage() { showToast('对讲机无独立默认页概念,卡片按顺序在 Dashboard 屏展示'); }\n"
"\n"
"    function onDefaultPageSelectChange() {}\n"
"\n"
"    function saveHardwareSettings() { setBrightnessNow(); }\n"
"\n"
"    function setScreenPower(state) {\n"
"      fetch('/api/screen', {\n"
"        method: 'POST',\n"
"        headers: { 'Content-Type': 'application/json' },\n"
"        body: JSON.stringify({ on: state ? 1 : 0 })\n"
"      }).then(r => r.json()).then(() => {\n"
"        showToast(state ? '☀️ 屏幕已唤醒' : '🌙 屏幕已熄灭');\n"
"      }).catch(e => showToast('操作失败: ' + e, true));\n"
"    }\n"
"\n"
"    let _modalConfirmCallback = null;\n"
"    function showModalConfirm(title, message, onConfirm, isDanger = false, icon = '⚠️') {\n"
"      const overlay = document.getElementById('customModalOverlay');\n"
"      const titleEl = document.getElementById('customModalTitle');\n"
"      const msgEl = document.getElementById('customModalMessage');\n"
"      const iconEl = document.getElementById('customModalIcon');\n"
"      const cancelBtn = document.getElementById('customModalCancelBtn');\n"
"      const confirmBtn = document.getElementById('customModalConfirmBtn');\n"
"\n"
"      if (titleEl) titleEl.textContent = title;\n"
"      if (msgEl) msgEl.innerHTML = String(message || '').replace(/\\n/g, '<br>');\n"
"      if (iconEl) iconEl.textContent = icon;\n"
"      _modalConfirmCallback = onConfirm;\n"
"\n"
"      if (cancelBtn) cancelBtn.style.display = 'inline-block';\n"
"      if (confirmBtn) {\n"
"        if (isDanger) {\n"
"          confirmBtn.style.background = 'linear-gradient(135deg, #ef4444, #dc2626)';\n"
"          confirmBtn.style.borderColor = '#ef4444';\n"
"          confirmBtn.textContent = '确认执行';\n"
"        } else {\n"
"          confirmBtn.style.background = 'linear-gradient(135deg, #38bdf8, #2563eb)';\n"
"          confirmBtn.style.borderColor = '#38bdf8';\n"
"          confirmBtn.textContent = '确定';\n"
"        }\n"
"      }\n"
"\n"
"      if (overlay) overlay.style.display = 'flex';\n"
"    }\n"
"\n"
"    function showModalAlert(title, message, icon = 'ℹ️') {\n"
"      showModalConfirm(title || '系统提示', message, null, false, icon);\n"
"      const cancelBtn = document.getElementById('customModalCancelBtn');\n"
"      if (cancelBtn) cancelBtn.style.display = 'none';\n"
"      const confirmBtn = document.getElementById('customModalConfirmBtn');\n"
"      if (confirmBtn) confirmBtn.textContent = '我知道了';\n"
"    }\n"
"\n"
"    // Global override for native alert to prevent browser dismissal\n"
"    window.alert = function(msg) {\n"
"      showModalAlert('系统提示', msg);\n"
"    };\n"
"\n"
"    function closeCustomModal() {\n"
"      const overlay = document.getElementById('customModalOverlay');\n"
"      if (overlay) overlay.style.display = 'none';\n"
"      _modalConfirmCallback = null;\n"
"    }\n"
"\n"
"    function onCustomModalConfirm() {\n"
"      const cb = _modalConfirmCallback;\n"
"      closeCustomModal();\n"
"      if (typeof cb === 'function') cb();\n"
"    }\n"
"\n"
"    function confirmReboot() {\n"
"      showModalConfirm(\n"
"        '重启系统',\n"
"        '确定要重启对讲机吗？\\n（RAM 启动模式:重启后回到内存系统,不写入 SPI Flash）',\n"
"        () => {\n"
"          showToast('🔄 正在重启设备...');\n"
"          fetch('/api/act', {\n"
"            method: 'POST',\n"
"            headers: { 'Content-Type': 'application/json' },\n"
"            body: JSON.stringify({ op: 'reboot' })\n"
"          }).catch(() => {});\n"
"        },\n"
"        true,\n"
"        '🔄'\n"
"      );\n"
"    }\n"
"\n"
"    /* ---- 在线更新(2026-10-01):设备直连 GitHub 发布仓,四步 check/download/apply ---- */\n"
"    const OTA_STATES = ['空闲', '检查更新中…', '有可用更新', '下载中…', '就绪待安装', '刷写+重启中…', '失败'];\n"
"    function otaVer3(v) { const m = (v || '').match(/(\\d+\\.\\d+\\.\\d+)/); return m ? m[1] : (v || ''); }\n"
"    function otaSetInfo(html) { document.getElementById('otaInfo').innerHTML = html; }\n"
"    async function otaRefreshInitial() {\n"
"      try {\n"
"        const s = await (await fetch('/api/update/status')).json();\n"
"        document.getElementById('otaCurVer').textContent = '当前 ' + otaVer3(s.cur);\n"
"      } catch (e) {}\n"
"    }\n"
"    async function otaCheck() {\n"
"      const btn = document.getElementById('otaBtnCheck');\n"
"      btn.disabled = true; btn.textContent = '检查中…';\n"
"      otaSetInfo('正在直连 GitHub 检查最新版本(依次尝试 raw → ghfast 镜像 → jsdelivr)…');\n"
"      try { await fetch('/api/update/check', { method: 'POST' }); } catch (e) {}\n"
"      for (let i = 0; i < 30; i++) {\n"
"        await new Promise(r => setTimeout(r, 2000));\n"
"        let s; try { s = await (await fetch('/api/update/status')).json(); } catch (e) { continue; }\n"
"        if (s.state === 1) continue;\n"
"        btn.disabled = false; btn.textContent = '🔍 检查更新';\n"
"        if (s.state === 6) { otaSetInfo('<span style=\"color:#f87171;\">检查失败:' + (s.err || '未知') + '</span>'); return; }\n"
"        const cur3 = otaVer3(s.cur), rem3 = otaVer3(s.remote);\n"
"        const newer = rem3 && cur3 && rem3 !== cur3;\n"
"        let html = '当前版本 <b>' + (s.cur || '?') + '</b>　远端版本 <b style=\"color:#38bdf8;\">' + (s.remote || '?') + '</b>';\n"
"        if (s.notes) s.notes.split(',').filter(Boolean).forEach(t => { html += '<br>· ' + t.replace(/\\\\\"/g, ''); });\n"
"        if (!s.remote) { otaSetInfo(html + '<br><span style=\"color:#f87171;\">远端信息缺失</span>'); return; }\n"
"        if (!newer) {\n"
"          otaSetInfo(html + '<br><span style=\"color:#4ade80;\">✓ 已是最新版本</span>');\n"
"          return;\n"
"        }\n"
"        html += '<br><span style=\"color:#4ade80;\">发现新版本(' + (s.size ? (s.size / 1048576).toFixed(1) + ' MB' : '?') + ')</span>';\n"
"        otaSetInfo(html);\n"
"        document.getElementById('otaBtnDl').style.display = '';\n"
"        return;\n"
"      }\n"
"      btn.disabled = false; btn.textContent = '🔍 检查更新';\n"
"      otaSetInfo('<span style=\"color:#f87171;\">检查超时</span>');\n"
"    }\n"
"    async function otaDownload() {\n"
"      const btn = document.getElementById('otaBtnDl');\n"
"      btn.disabled = true; btn.style.display = 'none';\n"
"      document.getElementById('otaBtnCheck').disabled = true;\n"
"      let s = await (await fetch('/api/update/status')).json();\n"
"      const REMOTE = 'snailll2/leelen_v36_custom_gui';\n"
"      /* 源清单(浏览器侧 fetch,走电脑网络,不受设备 DNS 环境限制) */\n"
"      const URLS = [\n"
"        'https://raw.githubusercontent.com/' + REMOTE + '/main/usr.sqsh4.new',\n"
"        'https://ghfast.top/https://raw.githubusercontent.com/' + REMOTE + '/main/usr.sqsh4.new',\n"
"        'https://cdn.jsdelivr.net/gh/' + REMOTE + '@main/usr.sqsh4.new'\n"
"      ];\n"
"      /* 1) 下载:先设备直连,失败(或 8s 无进展)改浏览器 fetch 中转 */\n"
"      let blob = null;\n"
"      try { await fetch('/api/update/download', { method: 'POST' }); } catch (e) {}\n"
"      for (let i = 0; i < 6; i++) {\n"
"        await new Promise(r => setTimeout(r, 1500));\n"
"        s = await (await fetch('/api/update/status')).json();\n"
"        if (s.state === 3) {  /* 设备直连在跑:转进度轮询 */\n"
"          for (;;) {\n"
"            await new Promise(r => setTimeout(r, 1500));\n"
"            s = await (await fetch('/api/update/status')).json();\n"
"            if (s.state === 3) {\n"
"              const pct = s.size ? Math.min(100, Math.round(s.got * 100 / s.size)) : 0;\n"
"              otaSetInfo('设备直连下载中 ' + pct + '%　(' + (s.got / 1048576).toFixed(1) + ' / ' + (s.size / 1048576).toFixed(1) + ' MB)');\n"
"              continue;\n"
"            }\n"
"            break;\n"
"          }\n"
"          if (s.state === 4) break;\n"
"          if (s.state !== 6) { otaSetInfo('状态:' + (OTA_STATES[s.state] || s.state)); return; }\n"
"          break;   /* FAIL → 浏览器中转 */\n"
"        }\n"
"        if (s.state === 6) break;   /* 直连启动即失败 → 中转 */\n"
"      }\n"
"      if (s.state !== 4) {\n"
"        /* 2) 浏览器中转:fetch 镜像 → 分块 POST */\n"
"        otaSetInfo('设备直连不可用(网络 DNS 受限),改用浏览器下载中转…');\n"
"        for (const u of URLS) {\n"
"          try {\n"
"            const r = await fetch(u, { cache: 'no-store' });\n"
"            if (!r.ok) continue;\n"
"            blob = await r.blob();\n"
"            otaSetInfo('已从 ' + new URL(u).hostname + ' 下载 ' + (blob.size / 1048576).toFixed(1) + ' MB,正在上传到设备…');\n"
"            break;\n"
"          } catch (e) {}\n"
"        }\n"
"        if (!blob) { otaSetInfo('<span style=\"color:#f87171;\">浏览器下载也失败:检查电脑网络或手动下载镜像后用「上传镜像」功能(开发中)</span>'); document.getElementById('otaBtnCheck').disabled = false; return; }\n"
"        const md5hex = s.md5 || '';\n"
"        await fetch('/api/update/begin', { method: 'POST', headers: { 'Content-Type': 'application/json' },\n"
"          body: JSON.stringify({ size: blob.size, md5: md5hex, ver: s.remote }) });\n"
"        const CH = 32 * 1024;\n"
"        for (let off = 0; off < blob.size; off += CH) {\n"
"          const piece = new Uint8Array(await blob.slice(off, off + CH).arrayBuffer());\n"
"          const r = await fetch('/api/update/chunk', { method: 'POST',\n"
"            headers: { 'Content-Type': 'application/octet-stream' }, body: piece });\n"
"          const j = await r.json().catch(() => ({}));\n"
"          const pct = Math.min(100, Math.round((off + CH) * 100 / blob.size));\n"
"          otaSetInfo('上传到设备 ' + pct + '%　(' + ((off + CH) / 1048576).toFixed(1) + ' / ' + (blob.size / 1048576).toFixed(1) + ' MB)');\n"
"          if (j.done) break;\n"
"        }\n"
"        const fr = await fetch('/api/update/finalize', { method: 'POST' });\n"
"        const fj = await fr.json().catch(() => ({ ok: 0 }));\n"
"        if (!fj.ok) { otaSetInfo('<span style=\"color:#f87171;\">上传校验失败(md5 不一致),请重试</span>'); document.getElementById('otaBtnCheck').disabled = false; return; }\n"
"      }\n"
"      /* 3) 刷写 + 等重启 */\n"
"      otaSetInfo('校验通过 → 正在刷写 APP 分区,设备将自动重启…<br><b>请勿断电</b>(约 30-60 秒后恢复,新版本开机生效)');\n"
"      try { await fetch('/api/update/apply', { method: 'POST' }); } catch (e) {}\n"
"      const t0 = Date.now();\n"
"      const wait = setInterval(async () => {\n"
"        let v = null;\n"
"        try { v = await (await fetch('/api/version', { cache: 'no-store' })).json(); } catch (e) {}\n"
"        if (v) {\n"
"          clearInterval(wait);\n"
"          document.getElementById('otaCurVer').textContent = '当前 ' + otaVer3(v.version);\n"
"          otaSetInfo('<span style=\"color:#4ade80;\">✓ 更新完成,当前版本 ' + v.version + '</span>');\n"
"          document.getElementById('otaBtnCheck').disabled = false;\n"
"          return;\n"
"        }\n"
"        otaSetInfo('设备重启中… 已等待 ' + Math.round((Date.now() - t0) / 1000) + 's');\n"
"        if (Date.now() - t0 > 180000) { clearInterval(wait); otaSetInfo('<span style=\"color:#f87171;\">等待超时,请手动刷新页面确认设备状态</span>'); }\n"
"      }, 5000);\n"
"    }\n"
"\n"
"    async function fetchAppVersion() {\n"
"      try {\n"
"        const res = await fetch('/api/version', { cache: 'no-store' });\n"
"        const data = await res.json();\n"
"        if (data && data.version) {\n"
"          const v = data.version;\n"
"          const b1 = document.getElementById('appVersionBadge');\n"
"          if (b1) b1.textContent = v;\n"
"          const b3 = document.getElementById('statAppVersion');\n"
"          if (b3) b3.textContent = v;\n"
"          const b4 = document.getElementById('footerVersion');\n"
"          if (b4) b4.textContent = v;\n"
"        }\n"
"      } catch (e) {}\n"
"    }\n"
"\n"
"    async function initApp() {\n"
"      try {\n"
"        // bg-image picker: 委托点击 + 悬停大预览,点击外部关闭\n"
"        document.addEventListener('click', (e) => {\n"
"          const picker = document.getElementById('entityBgImagePicker');\n"
"          if (picker && picker.contains(e.target)) { onBgImageRowClick(e); return; }\n"
"          document.querySelectorAll('.bgdd-list').forEach(l => l.style.display = 'none');\n"
"        });\n"
"        const bgListEl = document.getElementById('entityBgImageList');\n"
"        if (bgListEl) bgListEl.addEventListener('mouseover', onBgImageRowHover);\n"
"        fetchAppVersion();\n"
"        otaRefreshInitial();\n"
"        await loadHardwareSettings();\n"
"        await loadLayoutP0();\n"
"        await loadCards();\n"
"        await loadHaConfig();\n"
"        refreshStats();\n"
"        loadNotifyHistoryUI();\n"
"      } catch (e) {\n"
"        console.warn('initApp non-fatal error:', e);\n"
"      }\n"
"      startLiveStream();\n"
"      scheduleStatsPoll();\n"
"    }\n"
"\n"
"    function scheduleStatsPoll() {\n"
"      if (_statsPollTimer) clearTimeout(_statsPollTimer);\n"
"      const delay = (!document.hidden && g_activeTab === 'screen') ? 2500 : 8000;\n"
"      _statsPollTimer = setTimeout(() => {\n"
"        refreshStats();\n"
"        scheduleStatsPoll();\n"
"      }, delay);\n"
"    }\n"
"\n"
"    document.addEventListener('visibilitychange', () => {\n"
"      if (!document.hidden) {\n"
"        refreshStats();\n"
"        if (g_activeTab === 'network') initNetworkTab();\n"
"      }\n"
"      scheduleStatsPoll();\n"
"    });\n"
"\n"
"\n"
"    // -------------------------------------------------------------\n"
"    // 网络与联网 (WiFi / eth0) — 由新版 网络标签页 调用\n"
"    // -------------------------------------------------------------\n"
"    async function initNetworkTab() {\n"
"      try {\n"
"        await Promise.all([wifiLoad(), ethReload()]);\n"
"      } catch (e) {}\n"
"    }\n"
"\n"
"    async function wifiLoad() {\n"
"      const st = document.getElementById('netWifiState');\n"
"      try {\n"
"        const s = await (await fetch('/api/wifi/status', { cache: 'no-store' })).json();\n"
"        /* 结构化字段(2026-09-28):/api/wifi/status 已回 JSON,不再是一整串。\n"
"         * 旧版把长串塞进标题 span,窄屏 nowrap 溢出被裁 → \"wifi 信息没展示\"。 */\n"
"        const set = (id, v) => { const e = document.getElementById(id); if (e) e.textContent = (v && String(v).trim()) || '--'; };\n"
"        set('netWifiISsid', s.ssid);\n"
"        set('netWifiIIp', s.ip);\n"
"        set('netWifiIState', s.connected ? '已连接' : (s.state || '未连接'));\n"
"        set('netWifiIBand', s.band);\n"
"        set('netWifiISec', s.sec);\n"
"        set('netWifiIRssi', s.rssi ? (s.rssi + ' dBm') : '--');\n"
"        if (st) st.textContent = s.connected ? ('✅ ' + (s.ssid || '已连接')) : (s.state === 'SCANNING' ? '扫描中…' : '未连接');\n"
"      } catch (e) { if (st) st.textContent = '读取失败'; }\n"
"    }\n"
"\n"
"    async function wifiScan() {\n"
"      const list = document.getElementById('netWifiList');\n"
"      if (!list) return;\n"
"      list.innerHTML = '<div style=\"font-size:12px;color:#94a3b8;\">扫描中...</div>';\n"
"      try {\n"
"        const text = await (await fetch('/api/wifi/scan', { cache: 'no-store' })).text();\n"
"        const lines = text.split('\\n').map(l => l.trim()).filter(Boolean);\n"
"        if (lines.length === 0) { list.innerHTML = '<div style=\"font-size:12px;color:#94a3b8;\">未发现 WiFi 网络</div>'; return; }\n"
"        const chips = lines.map(l => {\n"
"          const p = l.split('|'); // ssid|signal|freq|sec\n"
"          let ssid = (p[0] || '').trim().replace(/&/g, '');\n"
"          const sec = (p[3] || '').trim() || 'Open';\n"
"          const sig = parseInt(p[1], 10);\n"
"          const sigTxt = sig >= -50 ? '优秀' : sig >= -65 ? '良好' : sig >= -75 ? '一般' : '较弱';\n"
"          const sigCl = sig >= -65 ? '#22c55e' : sig >= -75 ? '#eab308' : '#ef4444';\n"
"          const disp = ssid === '<hidden>' ? '(隐藏网络)' : ssid;\n"
"          const esc = disp.replace(/</g, '&lt;');\n"
"          return '<div style=\"display:flex;justify-content:space-between;align-items:center;padding:6px 10px;background:rgba(15,23,42,0.5);border:1px solid rgba(255,255,255,0.06);border-radius:8px;margin-bottom:6px;font-size:13px;color:#cbd5e1;\">' +\n"
"            '<span style=\"overflow:hidden;text-overflow:ellipsis;flex:1;\">' + esc + '</span>' +\n"
"            '<span style=\"margin:0 10px;font-size:12px;color:#64748b;white-space:nowrap;\">' + sec + '</span>' +\n"
"            '<span style=\"margin:0 10px;font-size:12px;color:' + sigCl + ';white-space:nowrap;\">' + sigTxt + '</span>' +\n"
"            '<button class=\"btn-secondary\" style=\"padding:3px 10px;font-size:12px;\" onclick=\"useWifiSsid(' + \"'\" + ssid.replace(/'/g, '') + \"'\" + ')\">连接</button>' +\n"
"            '</div>';\n"
"        });\n"
"        list.innerHTML = chips.join('');\n"
"      } catch (e) { list.innerHTML = '<div style=\"font-size:12px;color:#ef4444;\">扫描失败</div>'; }\n"
"    }\n"
"\n"
"    function useWifiSsid(ssid) {\n"
"      const inp = document.getElementById('netWifiSsid');\n"
"      if (inp) inp.value = ssid;\n"
"      showToast('已填入 ' + ssid + ',输入密码后点「连接」');\n"
"    }\n"
"\n"
"    async function wifiSave() {\n"
"      const ssid = document.getElementById('netWifiSsid').value.trim();\n"
"      const psk = document.getElementById('netWifiPsk').value.trim();\n"
"      if (!ssid) { showToast('请输入 WiFi 名称 (SSID)', true); return; }\n"
"      try {\n"
"        const r = await (await fetch('/api/wifi/connect', {\n"
"          method: 'POST', headers: { 'Content-Type': 'application/json' },\n"
"          body: JSON.stringify({ ssid: ssid, psk: psk })\n"
"        })).json();\n"
"        showToast(r.ok ? '📶 已发起连接,约 10 秒后生效' : ('连接失败: ' + (r.msg || '未知错误')));\n"
"        setTimeout(wifiLoad, 8000);\n"
"      } catch (e) { showToast('请求失败: ' + e, true); }\n"
"    }\n"
"\n"
"    async function ethReload() {\n"
"      const st = document.getElementById('netEthState');\n"
"      try {\n"
"        const s = await (await fetch('/api/eth/status', { cache: 'no-store' })).json();\n"
"        /* \"link=up ip=… mask=… gw=… mac=…\" → 拆字段进信息格(与设备屏 net_mode_ui 同口径) */\n"
"        const kv = {};\n"
"        String(s.status || '').split(/\\s+/).forEach(t => { const i = t.indexOf('='); if (i > 0) kv[t.slice(0, i)] = t.slice(i + 1); });\n"
"        const set = (id, v) => { const e = document.getElementById(id); if (e) e.textContent = (v && String(v).trim()) || '--'; };\n"
"        set('netEthILink', kv.link === 'up' ? '已连接 (up)' : '未连接 (down)');\n"
"        set('netEthIIp', kv.ip);\n"
"        set('netEthIMask', kv.mask);\n"
"        set('netEthIGw', kv.gw);\n"
"        set('netEthIMac', kv.mac);\n"
"        if (st) st.textContent = kv.link === 'up' ? ('✅ ' + (kv.ip || 'up')) : '链路 down';\n"
"        const d = await (await fetch('/api/eth/cfg', { cache: 'no-store' })).json();\n"
"        set('netEthIMode', d.dhcp ? 'DHCP (自动)' : '静态 IP');\n"
"        const eip = document.getElementById('netEthIp'), emask = document.getElementById('netEthMask'),\n"
"              egw = document.getElementById('netEthGw'), edns = document.getElementById('netEthDns');\n"
"        if (eip) eip.value = d.ip || ''; if (emask) emask.value = d.mask || '';\n"
"        if (egw) egw.value = d.gw || ''; if (edns) edns.value = d.dns || '';\n"
"        /* ★2026-09-28 修\"有线的网络类型不一致\":旧代码 [value=0] 不加引号 —— 数字开头\n"
"         * 的属性值在 CSS 选择器里非法,querySelector 直接抛 SyntaxError 被 catch 吃掉,\n"
"         * 于是单选框永远停在默认 DHCP(哪怕配置是静态),状态还被改成\"读取失败\"。\n"
"         * 属性值必须加引号。 */\n"
"        const r = document.querySelector('input[name=netEthMode][value=\"' + (d.dhcp ? 1 : 0) + '\"]');\n"
"        if (r) r.checked = true;\n"
"      } catch (e) { if (st) st.textContent = '读取失败'; }\n"
"    }\n"
"\n"
"    async function ethSave() {\n"
"      const mode = document.querySelector('input[name=netEthMode]:checked');\n"
"      const b = { dhcp: (mode && mode.value === '0') ? 0 : 1 };\n"
"      if (!b.dhcp) {\n"
"        b.ip = document.getElementById('netEthIp').value.trim();\n"
"        b.mask = document.getElementById('netEthMask').value.trim();\n"
"        b.gw = document.getElementById('netEthGw').value.trim();\n"
"        b.dns = document.getElementById('netEthDns').value.trim();\n"
"      }\n"
"      try {\n"
"        const r = await (await fetch('/api/eth/cfg', {\n"
"          method: 'POST', headers: { 'Content-Type': 'application/json' }, body: JSON.stringify(b)\n"
"        })).json();\n"
"        showToast((r.ok === undefined || r.ok) ? '✅ 以太网配置已应用' : ('应用失败: ' + (r.msg || '')));\n"
"        setTimeout(ethReload, 2500);\n"
"      } catch (e) { showToast('请求失败: ' + e, true); }\n"
"    }\n"
"\n"
"\n"
"    // -------------------------------------------------------------\n"
"    // 门禁监控 tab:列表管理 + 解锁 + 预览(MJPEG 多帧流直连 <img>)\n"
"    // -------------------------------------------------------------\n"
"    let doorCache = [];\n"
"\n"
"    // 列表行(2026-09-29 用户改回列表模式):每行 监控/对讲/解锁/编辑。\n"
"    // 监控 → 弹窗看画面(窗内 解锁/对讲/挂断);新增/编辑 → 表单弹窗。\n"
"    async function doorLoad() {\n"
"      const el = document.getElementById('doorList');\n"
"      if (!el) return;\n"
"      try {\n"
"        const r = await fetch('/api/cameras', { cache: 'no-store' });\n"
"        const doors = await r.json();\n"
"        doorCache = Array.isArray(doors) ? doors : [];\n"
"        el.innerHTML = '';\n"
"        if (doorCache.length === 0) {\n"
"          el.innerHTML = '<div style=\"font-size:13px;color:#64748b;\">尚未配置门禁 —— 点上方「➕ 添加门禁」</div>';\n"
"          return;\n"
"        }\n"
"        doorCache.forEach((d, i) => {\n"
"          const row = document.createElement('div');\n"
"          row.style.cssText = 'display:flex;align-items:center;gap:10px;padding:10px 12px;border-radius:10px;background:rgba(255,255,255,0.04);border:1px solid var(--border);';\n"
"          const nm = document.createElement('span');\n"
"          nm.style.cssText = 'flex:1;font-size:13px;color:#fff;';\n"
"          nm.textContent = (d.name && d.name !== d.num) ? (d.name + '  (' + d.num + ')') : d.num;\n"
"          const st = document.createElement('span');\n"
"          st.style.cssText = 'font-size:11px;color:' + (d.on ? '#34d399' : '#f87171') + ';';\n"
"          st.textContent = d.on ? ('在线' + (d.ip ? ' · ' + d.ip : '')) : ('离线' + (d.ip ? ' · ' + d.ip : ''));\n"
"          row.appendChild(nm); row.appendChild(st);\n"
"          const mk = (label, color, fn) => {\n"
"            const b = document.createElement('button');\n"
"            b.textContent = label;\n"
"            b.style.cssText = 'padding:5px 12px;font-size:12px;border-radius:8px;border:1px solid ' + color + ';color:' + color + ';background:transparent;cursor:pointer;';\n"
"            b.onclick = () => fn(d, i);\n"
"            row.appendChild(b);\n"
"          };\n"
"          mk('监控', '#38bdf8', doorMonOpen);\n"
"          mk('对讲', '#eab308', doorCall);\n"
"          mk('解锁', '#34d399', doorUnlock);\n"
"          mk('编辑', '#a78bfa', doorOpenEdit);\n"
"          el.appendChild(row);\n"
"        });\n"
"      } catch (e) {\n"
"        el.textContent = '读取失败: ' + e;\n"
"      }\n"
"    }\n"
"\n"
"    // ---- 新增/编辑 弹窗(号码是主键:编辑时不可改,改号码=删了重加) ----\n"
"    let doorEditing = null;\n"
"\n"
"    function doorOpenAdd() {\n"
"      doorEditing = null;\n"
"      document.getElementById('doorFormTitle').textContent = '➕ 添加门禁';\n"
"      const numEl = document.getElementById('doorFNum');\n"
"      numEl.value = '';\n"
"      numEl.disabled = false;\n"
"      document.getElementById('doorFName').value = '';\n"
"      document.getElementById('doorFIp').value = '';\n"
"      document.getElementById('doorFFrom').value = '';\n"
"      document.getElementById('doorFormDelBtn').style.display = 'none';\n"
"      document.getElementById('doorFormModal').style.display = 'flex';\n"
"    }\n"
"\n"
"    function doorOpenEdit(d) {\n"
"      doorEditing = d;\n"
"      document.getElementById('doorFormTitle').textContent = '✏️ 编辑门禁 ' + d.num;\n"
"      const numEl = document.getElementById('doorFNum');\n"
"      numEl.value = d.num;\n"
"      numEl.disabled = true;\n"
"      document.getElementById('doorFName').value = d.name || '';\n"
"      document.getElementById('doorFIp').value = d.ip || '';\n"
"      document.getElementById('doorFFrom').value = d.from || '';\n"
"      document.getElementById('doorFormDelBtn').style.display = '';\n"
"      document.getElementById('doorFormModal').style.display = 'flex';\n"
"    }\n"
"\n"
"    function doorFormClose() {\n"
"      document.getElementById('doorFormModal').style.display = 'none';\n"
"      doorEditing = null;\n"
"    }\n"
"\n"
"    async function doorFormSave() {\n"
"      const num = (document.getElementById('doorFNum') || {}).value || '';\n"
"      const name = (document.getElementById('doorFName') || {}).value || '';\n"
"      const ip = (document.getElementById('doorFIp') || {}).value || '';\n"
"      const from = (document.getElementById('doorFFrom') || {}).value || '';\n"
"      if (!num.trim()) { alert('请输入门口机号码'); return; }\n"
"      if (ip.trim() && !/^\\d{1,3}(\\.\\d{1,3}){3}$/.test(ip.trim())) { alert('IP 格式不正确,应为点分十进制(可留空走自动发现)'); return; }\n"
"      if (from.trim() && !/^\\d{4}-\\d{4}$/.test(from.trim())) { alert('发起者格式应为 NNNN-NNNN,如 0012-9999'); return; }\n"
"      const r = await fetch('/api/cameras', {\n"
"        method: 'POST',\n"
"        headers: { 'Content-Type': 'application/json' },\n"
"        body: JSON.stringify({ num: num.trim(), name: name.trim(), ip: ip.trim(), from: from.trim() })\n"
"      }).catch(() => null);\n"
"      const j = r ? await r.json().catch(() => ({})) : {};\n"
"      if (j.ok !== 1) { alert('保存失败(数量超上限或 IP/发起者不合法)'); return; }\n"
"      doorFormClose();\n"
"      doorLoad();\n"
"    }\n"
"\n"
"    function doorFormDel() {\n"
"      if (!doorEditing) return;\n"
"      showModalConfirm('删除门禁', '确认删除门禁 ' + doorEditing.num + ' ?', async () => {\n"
"        await fetch('/api/cameras?num=' + encodeURIComponent(doorEditing.num), { method: 'DELETE' });\n"
"        doorFormClose();\n"
"        doorLoad();\n"
"      }, true, '🗑️');\n"
"    }\n"
"\n"
"    // ---- 监控弹窗:画面 + 解锁/对讲/挂断 ----\n"
"    let doorMonCur = null;\n"
"\n"
"    async function doorMonOpen(d, idx) {\n"
"      doorMonCur = d;\n"
"      document.getElementById('doorMonTitle').textContent =\n"
"        '📹 ' + ((d.name && d.name !== d.num) ? (d.name + ' (' + d.num + ')') : d.num);\n"
"      document.getElementById('doorMonModal').style.display = 'flex';\n"
"      // 让屏上也切到该门禁监控(SDP 起会话),随后弹窗预览\n"
"      await fetch('/api/monitor', {\n"
"        method: 'POST', headers: { 'Content-Type': 'application/json' },\n"
"        body: JSON.stringify({ open: 1, lens: (idx == null ? 0 : idx) })\n"
"      });\n"
"      doorPreviewStart();\n"
"    }\n"
"\n"
"    function doorMonClose() {\n"
"      doorPreviewStop();\n"
"      document.getElementById('doorMonModal').style.display = 'none';\n"
"      doorMonCur = null;\n"
"    }\n"
"\n"
"    function doorMonUnlock() { if (doorMonCur) doorUnlock(doorMonCur); }\n"
"    function doorMonCall()   { if (doorMonCur) doorCall(doorMonCur); }\n"
"    async function doorMonHangup() {\n"
"      const r = await fetch('/api/sdp/hangup', { method: 'POST' }).catch(() => null);\n"
"      const j = r ? await r.json().catch(() => ({})) : {};\n"
"      alert((j.ok === 1 || j.ok === undefined) ? '已挂断' : '挂断失败');\n"
"    }\n"
"\n"
"    async function doorCall(d) {\n"
"      const r = await fetch('/api/sdp/call', {\n"
"        method: 'POST', headers: { 'Content-Type': 'application/json' },\n"
"        body: JSON.stringify({ ip: d.ip, peer: d.num })\n"
"      });\n"
"      const j = await r.json().catch(() => ({}));\n"
"      if (j.rc === 0) alert('正在呼叫 ' + d.num);\n"
"      else alert('呼叫失败 rc=' + j.rc);\n"
"    }\n"
"\n"
"    async function doorUnlock(d) {\n"
"      const r = await fetch('/api/door/unlock', {\n"
"        method: 'POST', headers: { 'Content-Type': 'application/json' },\n"
"        body: JSON.stringify({ num: d.num })\n"
"      });\n"
"      const j = await r.json().catch(() => ({}));\n"
"      if (j.rc === 0) alert('已发送解锁 (' + d.num + ')');\n"
"      else if (j.rc === -2) alert('正在监控其它门禁,先挂断再解锁');\n"
"      else alert('解锁失败 rc=' + j.rc);\n"
"    }\n"
"\n"
"\n"
"    let doorPrevTimer = null;\n"
"\n"
"    function doorPreviewStart() {\n"
"      const img = document.getElementById('doorPreviewImg');\n"
"      const hint = document.getElementById('doorPreviewHint');\n"
"      if (!img) return;\n"
"      doorPreviewStop();\n"
"      // MJPEG 多帧流:浏览器直连 <img> 连续渲染(服务端 multipart/x-mixed-replace),\n"
"      // 按门口机推帧全速率(~9fps),不再 500ms 轮询建 blob。\n"
"      // 服务端设计:①长连接跑在专属线程(否则会占死单线程 web 服务,整页请求全 Pending)\n"
"      // ②60s 没有新帧会主动收工(不空转)。所以这里必须定期重连,否则画面会停在最后一帧。\n"
"      img.onload = () => { img.style.display = 'block'; if (hint) hint.style.display = 'none'; };\n"
"      img.onerror = () => { if (doorPrevTimer) setTimeout(() => {\n"
"        if (doorPrevTimer) img.src = '/api/door/stream?stream=1&t=' + Date.now(); }, 1500); };\n"
"      img.src = '/api/door/stream?stream=1&t=' + Date.now();\n"
"      doorPrevTimer = setInterval(() => {\n"
"        if (doorPrevTimer) img.src = '/api/door/stream?stream=1&t=' + Date.now();\n"
"      }, 50000);\n"
"    }\n"
"\n"
"    function doorPreviewStop() {\n"
"      const img = document.getElementById('doorPreviewImg');\n"
"      const hint = document.getElementById('doorPreviewHint');\n"
"      if (!img) return;\n"
"      if (doorPrevTimer) { clearInterval(doorPrevTimer); doorPrevTimer = null; }\n"
"      img.onload = null;\n"
"      img.onerror = null;\n"
"      // 换成 1x1 透明图:强制浏览器放弃流连接(服务端随即停流回收线程)\n"
"      img.src = 'data:image/gif;base64,R0lGODlhAQABAIAAAAAAAP///yH5BAEAAAAALAAAAAABAAEAAAIBRAA7';\n"
"      img.style.display = 'none';\n"
"      if (hint) hint.style.display = '';\n"
"    }\n"
"\n"
"    // -------------------------------------------------------------\n"
"    // 启动入口:initApp() 负责 投屏/状态/HA/卡片 全部初始化。\n"
"    // 必须在 DOM ready 后调用(initApp 末尾会 startLiveStream 开启实时投屏自动轮询)。\n"
"    // 曾在 gen 前把此调用只写进 ic_web.c C 串、web/index.html 源没有 → 重生成后\n"
"    // 整页失去初始化(实时预览不自动拉 /api/frame) ,故固定在源里。(2026-09-15)\n"
"    // -------------------------------------------------------------\n"
"    if (document.readyState === 'loading') {\n"
"      document.addEventListener('DOMContentLoaded', () => { initApp(); });\n"
"    } else {\n"
"      initApp();\n"
"    }\n"
"  </script>\n"
"  </main>\n"
"\n"
"  <footer style=\"text-align: center; padding: 24px; color: var(--text-muted); font-size: 12px; border-top: 1px solid var(--border-card); margin-top: 40px;\">\n"
"    立林 LEELEN AK3760E 智能对讲机 Web 控制台 <span id=\"footerVersion\" style=\"color:#38bdf8;font-weight:600;\">读取中...</span> · LVGL v8 · AnyCloud Linux\n"
"  </footer>\n"
"\n"
"  <!-- Custom In-Page Modal Overlay (Replaces native confirm/alert) -->\n"
"  <div id=\"customModalOverlay\" class=\"custom-modal-overlay\" style=\"display:none;\" onclick=\"if(event.target===this) closeCustomModal()\">\n"
"    <div class=\"custom-modal-box\">\n"
"      <div class=\"custom-modal-icon\" id=\"customModalIcon\">⚠️</div>\n"
"      <div class=\"custom-modal-title\" id=\"customModalTitle\">系统确认</div>\n"
"      <div class=\"custom-modal-message\" id=\"customModalMessage\">确定要执行此操作吗？</div>\n"
"      <div class=\"custom-modal-actions\" id=\"customModalActions\">\n"
"        <button class=\"btn-secondary\" id=\"customModalCancelBtn\" onclick=\"closeCustomModal()\">取消</button>\n"
"        <button class=\"btn-primary\" id=\"customModalConfirmBtn\" onclick=\"onCustomModalConfirm()\">确定</button>\n"
"      </div>\n"
"    </div>\n"
"  </div>\n"
"</body>\n"
"</html>\n"
;

/* ---- 极简 JSON 提取: "key":"str" -> out ; "key":int -> *out_i ---- */
static void jget_str(const char * buf, const char * key, char * out, int cap)
{
    out[0] = 0;
    char pat[48]; snprintf(pat, sizeof(pat), "\"%s\":", key);
    const char * p = strstr(buf, pat); if (!p) return;
    p += strlen(pat);
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;  /* 容忍 ": " */
    if (*p != '"') return; p++;
    int n = 0;
    while (*p && *p != '"' && n < cap - 1) { if (*p=='\\'&&p[1]) p++; out[n++]=*p++; }
    out[n] = 0;
}
static int jget_int(const char * buf, const char * key, int dflt)
{
    char pat[48]; snprintf(pat, sizeof(pat), "\"%s\":", key);
    const char * p = strstr(buf, pat); if (!p) return dflt;
    p += strlen(pat);
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
    return atoi(p);
}

/* ---- 全量实体浏览辅助:URL 解码 / JSON 转义 / 大小写不敏感子串 ---- */
static int hexv_char(char c)
{ return (c>='0'&&c<='9')?c-'0':(c>='a'&&c<='f')?c-'a'+10:(c>='A'&&c<='F')?c-'A'+10:-1; }
static void url_decode(const char * in, char * out, int cap)
{
    int n = 0;
    while (*in && n < cap - 1) {
        if (*in == '%' && hexv_char(in[1]) >= 0 && hexv_char(in[2]) >= 0) {
            out[n++] = (char)(hexv_char(in[1]) * 16 + hexv_char(in[2])); in += 3;
        } else if (*in == '+') { out[n++] = ' '; in++; }
        else out[n++] = *in++;
    }
    out[n] = 0;
}
static void json_str_esc(char * out, int cap, const char * s)
{
    int n = 0;
    while (*s && n < cap - 1) {
        unsigned char c = (unsigned char)*s;
        if (c == '"') { if (n < cap - 2) { out[n++] = '\\'; out[n++] = '"'; } }
        else if (c == '\\') { if (n < cap - 2) { out[n++] = '\\'; out[n++] = '\\'; } }
        else if (c < ' ') { if (n < cap - 6) n += snprintf(out + n, cap - n, "\\u%04x", (unsigned)c); }
        else out[n++] = c;
        s++;
    }
    out[n] = 0;
}
static const char * ci_substr(const char * hay, const char * needle)
{
    if (!hay || !needle || !*needle) return hay;
    size_t nl = strlen(needle);
    for (; *hay; hay++) {
        size_t i = 0;
        while (i < nl && hay[i] && (hay[i] == needle[i] ||
               (hay[i] >= 'A' && hay[i] <= 'Z' && hay[i] + 32 == needle[i]) ||
               (hay[i] >= 'a' && hay[i] <= 'z' && hay[i] - 32 == needle[i]))) i++;
        if (i == nl) return hay;
    }
    return NULL;
}

/* ---- 响应辅助 ---- */
#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0
#endif
static void pipe_flag_report(void)
{
    if (s_pipe_flagged) { s_pipe_flagged = 0; printf("[web] SIGPIPE (client closed mid-send)\n"); }
}

/* 大响应逐块发出(单次 send 只发到套接字缓冲自由水位,对大 JSON/PNG 会截断)。
 * 返回 0 全量发出;-1 对端断开/出错(流式响应据此结束循环)。 */
static int send_all(int c, const void * buf, size_t len)
{
    const char * p = (const char *)buf;
    size_t left = len;
    /* ★单线程 web 服务的死穴(2026-09-26 真机实证,就是用户反复说的"web 卡死"):
     * 对端**停止读取**时 send 会一直阻塞/返回 EAGAIN,而本循环原先无限重试 ⇒
     * 整个 web 线程被这一个连接占死,连 /api/version 都超时(只能重启 app 才恢复)。
     * 两道闸:① accept 时给连接设 SO_SNDTIMEO(见 accept 循环);
     *        ② 这里给"重试"一个总时限(8s),到点放弃本次响应、由 accept 循环 close。 */
    struct timeval t0;
    gettimeofday(&t0, NULL);
    while (left) {
        ssize_t wr = send(c, p, left, MSG_NOSIGNAL);
        if (wr < 0) {
            if (errno == EINTR) continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                struct timeval tn;
                gettimeofday(&tn, NULL);
                if ((tn.tv_sec - t0.tv_sec) * 1000000LL + (tn.tv_usec - t0.tv_usec) > 8000000LL) {
                    fprintf(stderr, "[web] send 8s 未发完(对端不读)→ 放弃本响应,不占死 web\n");
                    break;
                }
                fd_set wf; FD_ZERO(&wf); FD_SET(c, &wf);
                struct timeval tv = { 1, 0 };
                select(c + 1, NULL, &wf, NULL, &tv);
                continue;
            }
            break;
        }
        if (wr == 0) break;
        p += wr; left -= (size_t)wr;
    }
    return left == 0 ? 0 : -1;
}

static void ic_web_respond(int c, int code, const char * ctype, const char * body)
{
    char hdr[256];
    snprintf(hdr, sizeof(hdr),
        "HTTP/1.1 %d OK\r\nContent-Type: %s\r\nContent-Length: %d\r\n"
        "Access-Control-Allow-Origin: *\r\nConnection: close\r\n\r\n",
        code, ctype, body ? (int)strlen(body) : 0);
    send_all(c, hdr, strlen(hdr));
    if (body) send_all(c, body, strlen(body));
    pipe_flag_report();
}

/* 二进制响应(PNG 等):按真实字节数发,不走 strlen */
static void ic_web_respond_bin(int c, int code, const char * ctype,
                               const void * body, size_t len)
{
    char hdr[320];
    snprintf(hdr, sizeof(hdr),
        "HTTP/1.1 %d OK\r\nContent-Type: %s\r\nContent-Length: %u\r\n"
        "Cache-Control: no-store\r\nAccess-Control-Allow-Origin: *\r\n"
        "Connection: close\r\n\r\n",
        code, ctype, (unsigned)len);
    send_all(c, hdr, strlen(hdr));
    if (len && body) send_all(c, body, len);
    pipe_flag_report();
}

/* ---- /api/stat 系统统计辅助 ---- */
static int ic_read_ul(const char * path, unsigned long * out)
{
    FILE * f = fopen(path, "r");
    if (!f) return -1;
    int r = fscanf(f, "%lu", out);
    fclose(f);
    return (r == 1) ? 0 : -1;
}

/* 记录文件 -> JSON 字符串数组(新在前)。空文件/打不开返回 "[]"。 */
static void ic_records_to_json(const char * path, char * out, int cap, int max_lines)
{
    static char tmp[IC_LOG_MAXSIZE + 2];
    out[0] = 0;
    if (ic_log_read(path, tmp, sizeof(tmp), max_lines) <= 0) { snprintf(out, cap, "[]"); return; }
    int off = 0; off += snprintf(out + off, cap - off, "[");
    char * l = tmp;
    while (l && *l && off < cap - 2) {
        char * nl = strchr(l, '\n');
        int ln = nl ? (int)(nl - l) : (int)strlen(l);
        if (off > 1) off += snprintf(out + off, cap - off, ",");
        off += snprintf(out + off, cap - off, "\"");
        for (int i = 0; i < ln && off < cap - 2; i++) {
            unsigned char c = (unsigned char)l[i];
            if (c == '"' || c == '\\') { if (off < cap - 2) { out[off++] = '\\'; out[off++] = (char)c; out[off] = 0; } }
            else if (c < 0x20) { if (off < cap - 2) out[off++] = ' '; }
            else { if (off < cap - 2) { out[off++] = (char)c; out[off] = 0; } }
        }
        off += snprintf(out + off, cap - off, "\"");
        l = nl ? nl + 1 : NULL;
    }
    off += snprintf(out + off, cap - off, "]");
}

/* ================= 配置备份 / 恢复(参照 AqaraS1E-GUI-app 的备份中心)=================
 * 单 JSON 打包 /etc/config/intercom 下的全部可写配置(键=文件名,值=原文),
 * 恢复时逐个写回并热重载 —— 换机/重置后一键还原。
 * 2026-09-19 新增(用户:「增加 ... 配置备份与恢复」)。 */
static const char * const IC_BK_FILES[] = {
    "ha_config.json", "home_layout.json", "statusbar.json", "app.json",
    "cameras.json", "eng.json", "blacklist", NULL
};

static int bk_read(const char * path, char * out, int cap)
{
    FILE * f = fopen(path, "r");
    if (!f) { out[0] = 0; return 0; }
    int n = (int)fread(out, 1, (size_t)(cap - 1), f);
    fclose(f);
    if (n < 0) n = 0;
    out[n] = 0;
    return n;
}

static void ic_web_backup_json(int c)
{
    static char body[40000];
    int off = snprintf(body, sizeof body,
                       "{\"schema\":\"leelen-intercom-backup\",\"version\":\"%s\","
                       "\"ts\":%ld,\"files\":{", IC_VERSION_STR, (long)time(NULL));
    for (int i = 0; IC_BK_FILES[i]; i++) {
        char path[128], raw[12000], esc[24000];
        snprintf(path, sizeof path, IC_CFG_DIR "/%s", IC_BK_FILES[i]);
        int n = bk_read(path, raw, sizeof raw);
        if (n <= 0) continue;                       /* 空/不存在的不打包 */
        json_str_esc(esc, sizeof esc, raw);
        if (off + (int)strlen(esc) + 128 >= (int)sizeof body) break;
        off += snprintf(body + off, sizeof body - off, "%s\"%s\":\"%s\"",
                        off > 0 && body[off - 1] != '{' ? "," : "", IC_BK_FILES[i], esc);
    }
    off += snprintf(body + off, sizeof body - off, "}}");
    char head[160];
    snprintf(head, sizeof head,
             "HTTP/1.1 200 OK\r\nContent-Type: application/json; charset=utf-8\r\n"
             "Content-Length: %d\r\nCache-Control: no-store\r\n\r\n", off);
    send(c, head, (int)strlen(head), MSG_NOSIGNAL);
    send(c, body, off, MSG_NOSIGNAL);
}

/* MJPEG 流:检查对端是否已断开(浏览器关掉 <img> 会 FIN/RST)。select 可读 → recv PEEK:
 * 0 = FIN(对端关),<0 = 出错/RST → 停流;select 不可读/还有数据则连接正常。 */
static int mjpeg_peer_gone(int c)
{
    fd_set rf; FD_ZERO(&rf); FD_SET(c, &rf);
    struct timeval tv = { 0, 0 };
    if (select(c + 1, &rf, NULL, NULL, &tv) <= 0) return 0;
    char t;
    ssize_t r = recv(c, &t, 1, MSG_PEEK);
    return (r <= 0);
}

/* ---- MJPEG 长连接必须跑在**独立线程**里 ----
 * 本 web 服务是单线程 accept 循环(一次只服务一个连接,处理完才 close 进下一个)。
 * 之前 /api/door/stream?stream=1 直接在这个循环里 for(;;) 推流 —— 浏览器一打开门禁预览
 * 就把整个 web 服务器占死:页面自身、/api/frame、连 /api/version 全在内核 backlog 里排队,
 * 浏览器于是**一直显示 Pending**(2026-09-25 实测:流开着时 /api/version 6s 超时,
 * 流一关 46ms 就回来)。现在把长连接交给专属线程,fd 所有权一并交出去,
 * accept 循环不再 close 它(见 ic_web_thread 尾部的判断)。 */
static volatile int s_mjstream_fd = -1;      /* 当前推流的连接;新连接踢掉旧的,避免堆积空转 */

/* /api/exec 的执行器:fork+pipe 自跑,带超时,超时杀整个进程组。
 * 为什么不用 popen+pclose:pclose 没有超时,`sleep 99999`/卡死的命令会把连接线程
 * 永久占死 —— 并发槽位被吃光后整站排队假死(2026-09-28/29 两次真机事故同款)。
 * 输出仍走调用方拼好的"临时文件 + cat"包装(防后台子进程持管道写端,EOF 必到),
 * 这里只管执行、限时、超时收尸。
 * 返回:>=0 = shell 退出码;124 = 超时被杀(GNU timeout 惯例);-1 = fork/pipe 失败。 */
static int ic_web_exec_run(const char * full, char * obuf, int cap, int timeout_s)
{
    int pfd[2];
    if (pipe(pfd) != 0) return -1;
    pid_t pid = fork();
    if (pid < 0) { close(pfd[0]); close(pfd[1]); return -1; }
    if (pid == 0) {
        setsid();                    /* 独立进程组:超时时整组端掉(含后台子孙进程) */
        dup2(pfd[1], 1);
        dup2(pfd[1], 2);
        close(pfd[0]); close(pfd[1]);
        execl("/bin/sh", "sh", "-c", full, (char *)0);
        _exit(127);
    }
    close(pfd[1]);
    int n = 0, timed = 0;
    struct timespec t0;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    for (;;) {
        struct timespec now;
        clock_gettime(CLOCK_MONOTONIC, &now);
        long elapsed = (now.tv_sec - t0.tv_sec) * 1000 + (now.tv_nsec - t0.tv_nsec) / 1000000;
        long remain = (long)timeout_s * 1000 - elapsed;
        if (remain <= 0) { timed = 1; break; }
        fd_set rf;
        FD_ZERO(&rf);
        FD_SET(pfd[0], &rf);
        struct timeval tv;
        tv.tv_sec = remain / 1000;
        tv.tv_usec = (remain % 1000) * 1000;
        int r = select(pfd[0] + 1, &rf, NULL, NULL, &tv);
        if (r == 0) { timed = 1; break; }
        if (r < 0) { if (errno == EINTR) continue; break; }
        char chunk[512];
        ssize_t k = read(pfd[0], chunk, sizeof chunk);
        if (k <= 0) break;           /* EOF(shell 退出后必到)/读错误 */
        if (n < cap - 1) {           /* 缓冲读满后继续读空丢弃:防子进程阻塞在写满的管道 */
            int cp = (int)k;
            if (cp > cap - 1 - n) cp = cap - 1 - n;
            memcpy(obuf + n, chunk, (size_t)cp);
            n += cp;
        }
    }
    int st = 0, reaped = 0;
    if (timed) {
        if (waitpid(pid, &st, WNOHANG) == pid) reaped = 1;   /* 已自然退出就别补刀 */
        else { kill(-pid, SIGKILL); kill(pid, SIGKILL); }
    }
    close(pfd[0]);
    if (!reaped) waitpid(pid, &st, 0);
    obuf[n] = 0;
    if (timed) return 124;
    if (WIFEXITED(st)) return WEXITSTATUS(st);
    if (WIFSIGNALED(st)) return 128 + WTERMSIG(st);
    return st;
}

/* 重端点互斥(frame/snap/touch/sdp/exec 等串行化;语义见下方 web_is_light 一节)。
 * 定义必须在 ic_mjstream_thread 之前:它补帧(VENC 抓屏)要与重端点路由共用
 * s_rgba/VENC 句柄,须持同一把锁串行。 */
static pthread_mutex_t s_heavy_mx = PTHREAD_MUTEX_INITIALIZER;

static void * ic_mjstream_thread(void * a)
{
    int c = (int)(long)a;
    static const char S_HDR[] =
        "HTTP/1.1 200 OK\r\n"
        "Content-Type: multipart/x-mixed-replace; boundary=leelenframe\r\n"
        "Cache-Control: no-store\r\nAccess-Control-Allow-Origin: *\r\n\r\n";
    if (send_all(c, S_HDR, strlen(S_HDR)) < 0) {
        close(c);
        if (s_mjstream_fd == c) s_mjstream_fd = -1;
        return NULL;
    }
    printf("[web] MJPEG 流线程启动 c=%d\n", c);
    long last_seq = -1;
    time_t last_frame = time(NULL);
    int idle_ticks = 0;
    for (;;) {
        if (s_mjstream_fd != c) break;              /* 已被新连接取代 */
        if (mjpeg_peer_gone(c)) break;              /* 浏览器关掉 <img> */
        int jlen = 0;
        unsigned char * jpg = NULL;
        long seq = ic_monitor_last_jpeg_seq();
        /* 锁内拷一份再发:生产者(收流线程)大帧到来时会 realloc 换缓冲,
         * 直接发 s_lastjpg 会有 use-after-free / 撕裂帧(2026-09-26 修)。 */
        if (seq != last_seq && ic_monitor_copy_last_jpeg(&jpg, &jlen) == 0 && jpg && jlen > 0) {
            char b[128];
            int bn = snprintf(b, sizeof b,
                "--leelenframe\r\nContent-Type: image/jpeg\r\nContent-Length: %d\r\n\r\n", jlen);
            int bad = (send_all(c, b, (size_t)bn) < 0)
                   || (send_all(c, jpg, (size_t)jlen) < 0)
                   || (send_all(c, "\r\n", 2) < 0);
            free(jpg);
            if (bad) break;
            last_seq = seq;
            last_frame = time(NULL);
        } else {
            free(jpg);
            /* ★H.264 会话没有门口机原始 JPEG,s_lastjpg 永远不更新 → 流会饿死(2026-09-27
             * 实测:连接 200 但 0 字节)。这里按需补帧:VENC 抓屏上视频窗区域(~3fps,
             * 7×50ms 一拍)。JPEG 会话此门为假,原始帧优先、零编码不变。 */
            if ((++idle_ticks % 7) == 0 && ic_monitor_hw_preview_active()) {
                int plen = 0;
                unsigned char * pj = NULL;
                /* 与抓屏/VENC 用户(重端点路由)串行:s_rgba/VENC 句柄是共用的。
                 * 带 1s 超时:别被卡住的重请求把流一起拖死,抢不到就跳过这拍。 */
                struct timespec dl;
                clock_gettime(CLOCK_REALTIME, &dl);
                dl.tv_sec += 1;
                if (pthread_mutex_timedlock(&s_heavy_mx, &dl) == 0) {
                    pj = ic_monitor_preview_capture(&plen);
                    pthread_mutex_unlock(&s_heavy_mx);
                }
                if (pj && plen > 0) {
                    char b[128];
                    int bn = snprintf(b, sizeof b,
                        "--leelenframe\r\nContent-Type: image/jpeg\r\nContent-Length: %d\r\n\r\n", plen);
                    int bad = (send_all(c, b, (size_t)bn) < 0)
                           || (send_all(c, pj, (size_t)plen) < 0)
                           || (send_all(c, "\r\n", 2) < 0);
                    free(pj);
                    if (bad) break;
                    last_seq = ic_monitor_last_jpeg_seq();  /* 抓帧已缓存并 +1,同步掉防重发 */
                    last_frame = time(NULL);
                }
            }
        }
        /* 60s 没有新帧就收工:门口机没推流时不该让线程一直空转(前端会定期重连)。 */
        if (time(NULL) - last_frame > 60) { printf("[web] MJPEG 流空闲退出 c=%d\n", c); break; }
        usleep(50 * 1000);                          /* 20Hz 巡检;源 ~9.4fps → 按帧到速发 */
    }
    close(c);
    if (s_mjstream_fd == c) s_mjstream_fd = -1;
    printf("[web] MJPEG 流线程结束 c=%d\n", c);
    return NULL;
}

static void ic_web_route(int c, const char * req)
{
    /* 提取方法 + 路径 */
    char method[8] = {0}, path[160] = {0};
    if (sscanf(req, "%7s %159s", method, path) < 1) { ic_web_respond(c, 400, "text/plain", "bad"); return; }
    fprintf(stderr, "[web] ROUTE %s %s\n", method, path);   /* DIAG: stderr 无缓冲,崩前必落盘 */

    if (strcmp(method, "GET") == 0) {
        if (strncmp(path, "/api/update/status", 18) == 0) {
            char b[1024];
            ic_ota_status(b, sizeof b);
            ic_web_respond(c, 200, "application/json", b);
            return;
        }
        if (strncmp(path, "/api/ha_cfg", 11) == 0) {
            const ic_ha_cfg_t * cfg = ic_cfg_ha();
            /* 回传 token:GET 必须把 token 带给前端,否则管理页只回填 host/token 留空,
             * 用户随手保存一次就把它清成 "" → 实体线程 gate 断 → 全量发现直接停摆。
             * (token 为 JWT,仅 [A-Za-z0-9_.-],平推 %s 无转义风险)。
             * 前端 loadHaConfig 已随 2026-09-18 继电器清理一并回填该输入框 */
            char body[640];
            snprintf(body, sizeof(body),
                "{\"host\":\"%s\",\"port\":%d,\"enabled\":%d,\"token\":\"%s\"}",
                cfg->host, cfg->port, cfg->enabled ? 1 : 0, cfg->token);
            ic_web_respond(c, 200, "application/json", body);
            return;
        }
        if (strncmp(path, "/api/state", 10) == 0) {
            char body[256]; int n = ic_action_snapshot(body, sizeof(body));
            char out[320];
            snprintf(out, sizeof(out), "{%s,\"scene.leelen_screen\":%d}",
                     body, ic_screen_is_on() ? 1 : 0);
            (void)n;
            ic_web_respond(c, 200, "application/json", out);
            return;
        }
        if (strncmp(path, "/api/screen", 11) == 0) {
            char body[48];
            snprintf(body, sizeof(body), "{\"on\":%d}", ic_screen_is_on());
            ic_web_respond(c, 200, "application/json", body);
            return;
        }
        if (strncmp(path, "/api/version", 12) == 0) {
            ic_web_respond(c, 200, "application/json", "{\"version\":\"" IC_VERSION_STR "\"}");
            return;
        }
        /* /api/backlight: 当前背光占空比(setting 页亮度即改即存) */
        if (strncmp(path, "/api/backlight", 14) == 0) {
            char body[48];
            snprintf(body, sizeof(body), "{\"duty\":%d}", ic_screen_get_backlight_duty());
            ic_web_respond(c, 200, "application/json", body);
            return;
        }
        /* GET /api/flight: 黑匣子飞行记录流水(文本;?download=1 加附件头便于导出) */
        if (strncmp(path, "/api/flight", 11) == 0) {
            char fb[30000];      /* 局部:轻端点(并发),static 会被并发写坏 */
            int n = ic_flight_dump(fb, (int)sizeof fb);
            (void)n;
            char head[192];
            int dl = (strstr(path, "download=1") != NULL);
            snprintf(head, sizeof head,
                     "%s\r\nContent-Length: %d\r\nCache-Control: no-store\r\n"
                     "X-Flight-Lines: %d\r\nX-Flight-Dropped: %d\r\n\r\n",
                     dl ? "HTTP/1.1 200 OK\r\nContent-Type: text/plain; charset=utf-8\r\n"
                           "Content-Disposition: attachment; filename=\"flight_recorder.log\""
                        : "HTTP/1.1 200 OK\r\nContent-Type: text/plain; charset=utf-8",
                     (int)strlen(fb), ic_flight_lines(), ic_flight_dropped());
            send(c, head, (int)strlen(head), MSG_NOSIGNAL);
            send(c, fb, (int)strlen(fb), MSG_NOSIGNAL);
            return;
        }

        /* GET /api/backup: 全量配置备份(单 JSON;见 POST /api/restore) */
        if (strncmp(path, "/api/backup", 11) == 0) {
            ic_web_backup_json(c);
            return;
        }

        /* /api/statusbar: 首页状态栏编排配置(镜像 /api/home_layout)。
         * 注意:须放在 /api/stat 之前 —— "/api/statusbar" 以 "/api/stat" 开头,
         * 放后面会被 /api/stat 前缀吞掉返回系统资源(2026-09-15 实测)
         * 有文件 → 原样回传;缺失/空 → 序列化当前 ic_cfg_stbar(含默认)。 */
        if (strncmp(path, "/api/statusbar", 14) == 0) {
            static char body[IC_WEB_REQ_MAX];
            FILE * sf = fopen(IC_STBAR_CFG_PATH_DEV, "r");
            size_t rd = 0;
            if (sf) {
                rd = fread(body, 1, sizeof(body) - 1, sf);
                fclose(sf);
            }
            body[rd] = '\0';
            if (rd == 0) ic_cfg_stbar_serialize(body, sizeof body);
            ic_web_respond(c, 200, "application/json", body);
            return;
        }

        /* /api/stat: 系统资源(add 系统标签页) mem_pct/version/cpu_temp/load1/5/15/uptime */
        if (strncmp(path, "/api/stat", 9) == 0) {
            unsigned long total = 0, avail = 0, up = 0;
            ic_read_ul("/proc/meminfo", &total);      /* MemTotal 首字段 */
            ic_read_ul("/proc/uptime", &up);          /* 首字段=运行秒 */
            /* 可用的那么一行:MemAvailable kB */
            FILE * mf = fopen("/proc/meminfo", "r");
            if (mf) {
                char line[128];
                while (fgets(line, sizeof(line), mf)) {
                    if (strncmp(line, "MemAvailable:", 13) == 0) { sscanf(line + 13, "%lu", &avail); break; }
                }
                fclose(mf);
            }
            int mem_pct = (total > 0) ? (int)((total - avail) * 100 / total) : 0;
            if (mem_pct < 0) mem_pct = 0; if (mem_pct > 100) mem_pct = 100;
            /* cpu_temp: thermal_zone0 毫度 */
            char cpu_t[24] = "--";
            unsigned long tz = 0;
            FILE * tf = fopen("/sys/class/thermal/thermal_zone0/temp", "r");
            if (tf) { if (fscanf(tf, "%lu", &tz) == 1 && tz > 0) snprintf(cpu_t, sizeof(cpu_t), "%lu°C", (tz + 500) / 1000); fclose(tf); }
            /* load1/5/15 */
            double l1 = 0, l5 = 0, l15 = 0;
            FILE * lf = fopen("/proc/loadavg", "r");
            if (lf) { fscanf(lf, "%lf %lf %lf", &l1, &l5, &l15); fclose(lf); }
            long dd = (long)up / 86400, hh = ((long)up % 86400) / 3600, mm = ((long)up % 3600) / 60;
            char upstr[64];
            if (dd > 0) snprintf(upstr, sizeof(upstr), "%ld天%02ld:%02ld", dd, hh, mm);
            else        snprintf(upstr, sizeof(upstr), "%02ld:%02ld:%02ld", hh, mm, (long)up % 60);
            char body[320];
            snprintf(body, sizeof(body),
                "{\"mem_pct\":%d,\"version\":\"" IC_VERSION_STR "\",\"cpu_temp\":\"%s\","
                "\"load1\":%.2f,\"load5\":%.2f,\"load15\":%.2f,\"uptime\":\"%s\"}",
                mem_pct, cpu_t, l1, l5, l15, upstr);
            ic_web_respond(c, 200, "application/json", body);
            return;
        }
        /* /api/records: 呼叫/报警记录 {"call":[...],"alarm":[...]} */
        if (strncmp(path, "/api/records", 12) == 0) {
            static char body[4096];
            char call[1800], alarm[1800];
            ic_records_to_json(IC_LOGPATH_CALL,  call,  sizeof(call),  50);
            ic_records_to_json(IC_LOGPATH_ALARM, alarm, sizeof(alarm), 50);
            snprintf(body, sizeof(body), "{\"call\":%s,\"alarm\":%s}", call, alarm);
            ic_web_respond(c, 200, "application/json", body);
            return;
        }
        if (strncmp(path, "/api/wifi/status", 16) == 0) {
            /* 结构化 JSON(2026-09-28):前端按字段展示,不再塞一个长串 */
            char body[320]; ic_wifi_status_json(body, sizeof(body));
            ic_web_respond(c, 200, "application/json", body);
            return;
        }
        if (strncmp(path, "/api/wifi/scan", 14) == 0) {
            char body[4096]; ic_wifi_scan(body, sizeof(body));
            ic_web_respond(c, 200, "application/json", body);
            return;
        }
        if (strncmp(path, "/api/eth/status", 15) == 0) {
            char st[256]; ic_eth_status(st, sizeof(st));
            char body[320];
            snprintf(body, sizeof(body), "{\"status\":\"%s\"}", st);
            ic_web_respond(c, 200, "application/json", body);
            return;
        }
        if (strncmp(path, "/api/eth/cfg", 12) == 0) {
            int dhcp; char ip[32], mask[32], gw[32], dns[32];
            ic_eth_cfg_get(&dhcp, ip, sizeof(ip), mask, sizeof(mask),
                           gw, sizeof(gw), dns, sizeof(dns));
            char body[320];
            snprintf(body, sizeof(body),
                "{\"dhcp\":%d,\"ip\":\"%s\",\"mask\":\"%s\",\"gw\":\"%s\",\"dns\":\"%s\"}",
                dhcp ? 1 : 0, ip, mask, gw, dns);
            ic_web_respond(c, 200, "application/json", body);
            return;
        }
        if (strncmp(path, "/api/entities", 13) == 0) {
            /* 引擎注册表 + 实时状态(发现 + 展示) */
            static char body[8192]; int off = 0, n = ic_entity_count();
            off += snprintf(body + off, sizeof(body) - off, "[");
            for (int i = 0; i < n; i++) {
                const ic_entity_t * e = ic_entity_get(i);
                off += snprintf(body + off, sizeof(body) - off,
                    "%s{\"entity_id\":\"%s\",\"domain\":\"%s\",\"name\":\"%s\","
                    "\"local\":%d,\"card\":%d,\"on\":%d,\"state\":\"%s\","
                    "\"temp\":%d,\"cur\":%d,\"mode\":%d,\"bri\":%d,\"cct\":%d,"
                    "\"pos\":%d,\"speed\":%d,\"unit\":\"%s\"}",
                    i ? "," : "", e->entity_id, e->domain, e->friendly,
                    e->is_local, e->is_card, e->is_on, e->state,
                    e->temp, e->cur_temp, e->mode, e->bri, e->cct,
                    e->pos, e->speed, e->unit);
            }
            off += snprintf(body + off, sizeof(body) - off, "]");
            ic_web_respond(c, 200, "application/json", body);
            return;
        }
        if (strncmp(path, "/api/ha/entities", 16) == 0) {
            /* 全量发现池浏览/搜索。 GET /api/ha/entities?q=&domain=&limit=
             * q: 对 entity_id/name/domain 大小写不敏感子串(浏览器 URL 编码);
             * domain: 按域精确筛(switch/light/cover/climate/sensor/fan/…);
             * limit: 返回条数上限(默认 200,最大 500)。 */
            char q[96] = "", dom[24] = ""; int limit = IC_MAX_POOL;   /* 默认全量(2026-09-18:原 200 上限会让人以为"只有 200 个实体") */
            char * qry = strchr(path, '?');
            if (qry) {
                char * kv = qry;
                while (*kv) {
                    if (*kv == '?') { kv++; continue; }
                    char * amp = strchr(kv, '&');
                    int klen = (amp ? amp - kv : (int)strlen(kv));
                    if (klen > 0) {
                        char key[32], val[96];
                        int keq = -1, j;
                        for (j = 0; j < klen; j++) if (kv[j] == '=') { keq = j; break; }
                        if (keq >= 0 && keq < 31) {
                            int vl = klen - keq - 1; if (vl > 95) vl = 95;
                            memcpy(key, kv, keq); key[keq] = 0;
                            memcpy(val, kv + keq + 1, vl); val[vl] = 0;
                            url_decode(val, val, sizeof(val));
                            if (strcmp(key, "q") == 0) snprintf(q, sizeof(q), "%s", val);
                            else if (strcmp(key, "domain") == 0) snprintf(dom, sizeof(dom), "%s", val);
                            else if (strcmp(key, "limit") == 0) limit = atoi(val);
                        }
                    }
                    if (!amp) break; kv = amp + 1;
                }
            }
            if (limit < 1) limit = 1; if (limit > IC_MAX_POOL) limit = IC_MAX_POOL;
            /* 全量实体的 JSON 超 256K(1546 个真实名实体 ≈310K),原 262144 在
             * 中间截断出非法 JSON(2026-09-18 控制台只看到 1320 条且解析报错)。
             * 512K,并在完整条目边界停,不切半条。
             * ★改成**按需 malloc/free**(2026-09-26 省内存):原来是 static 512K,
             * 只要 HA 实体页被打开过一次,这 512K 就常驻 RSS 直到重启 —— 本机总内存
             * 才 19.5MB(ION 占走 20MB),不该为偶尔打开一次的页面常驻这么大一块。 */
            const size_t blen = 524288;
            char * body = (char *)malloc(blen);
            if (!body) { ic_web_respond(c, 500, "text/plain", "oom"); return; }
            int off = 0, n = 0;
            off += snprintf(body + off, blen - (size_t)off, "[");
            for (int i = 0; i < ic_entity_pool_count() && n < limit; i++) {
                const ic_entity_t * e = ic_entity_pool_get(i);
                if (!e || !e->enabled) continue;
                if (q[0] && !ci_substr(e->entity_id, q) && !ci_substr(e->friendly, q) && !ci_substr(e->domain, q)) continue;
                if (dom[0] && strcmp(dom, e->domain) != 0) continue;
                char ee[200], en[192], es[80], eu[24], ea[40], ei[40];
                json_str_esc(ee, sizeof(ee), e->entity_id);
                json_str_esc(en, sizeof(en), e->friendly);
                json_str_esc(es, sizeof(es), e->state);
                json_str_esc(eu, sizeof(eu), e->unit);
                json_str_esc(ea, sizeof(ea), e->area);
                json_str_esc(ei, sizeof(ei), e->icon);
                if (off + 1024 >= (int)blen) break;          /* 完整条目边界,不切半条 */
                off += snprintf(body + off, blen - (size_t)off,
                    "%s{\"entity_id\":\"%s\",\"domain\":\"%s\",\"name\":\"%s\",\"state\":\"%s\",\"on\":%d,\"unit\":\"%s\",\"area\":\"%s\",\"icon\":\"%s\"}",
                    n ? "," : "", ee, e->domain, en, es, e->is_on ? 1 : 0, eu, ea, ei);
                n++;
            }
            off += snprintf(body + off, blen - (size_t)off, "]");
            ic_web_respond(c, 200, "application/json", body);
            free(body);
            return;
        }
        if (strncmp(path, "/api/cards", 10) == 0) {
            /* 当前卡片列表(ha_cards.json) */
            static char body[4096]; int off = 0, n = ic_cards_count();
            off += snprintf(body + off, sizeof(body) - off, "[");
            for (int i = 0; i < n; i++) {
                const ic_card_t * cd = ic_cards_get(i);
                off += snprintf(body + off, sizeof(body) - off,
                    "%s{\"entity_id\":\"%s\",\"name\":\"%s\",\"type\":\"%s\","
                    "\"icon\":\"%s\",\"area\":\"%s\"}",
                    i ? "," : "", cd->entity_id, cd->name, cd->type,
                    cd->icon, cd->area);
            }
            off += snprintf(body + off, sizeof(body) - off, "]");
            ic_web_respond(c, 200, "application/json", body);
            return;
        }
        if (strncmp(path, "/api/cameras", 12) == 0) {
            /* 门口机(门禁)列表;ip=配置的静态 IP(空则回退解析出的),on=能解析到 IP */
            static char body[8192]; int off = 0, n = ic_cfg_cam_count();  /* 34 门禁 ≈2.4KB */
            off += snprintf(body + off, sizeof(body) - off, "[");
            for (int i = 0; i < n; i++) {
                char num[IC_CAM_NUM_LEN], name[IC_CAM_NAME_LEN], ip[IC_CAM_IP_LEN];
                char from[IC_CAM_FROM_LEN] = "";
                ic_cfg_cam_get(i, num, sizeof(num), name, sizeof(name), ip, sizeof(ip));
                ic_cfg_cam_from_of(num, from, sizeof(from));
                unsigned int rip = ic_addr_ip(num);
                char ips[24] = "";
                if (ip[0]) snprintf(ips, sizeof(ips), "%s", ip);
                else if (rip) { struct in_addr ia; ia.s_addr = htonl(rip); snprintf(ips, sizeof(ips), "%s", inet_ntoa(ia)); }
                /* ip=生效 IP(配置的静态,没配则自动识别的结果);单字段,别再加 cfg_ip 重复项 */
                off += snprintf(body + off, sizeof(body) - off,
                    "%s{\"num\":\"%s\",\"name\":\"%s\",\"ip\":\"%s\",\"from\":\"%s\",\"on\":%d}",
                    i ? "," : "", num, name, ips, from, rip ? 1 : 0);
            }
            off += snprintf(body + off, sizeof(body) - off, "]");
            ic_web_respond(c, 200, "application/json", body);
            return;
        }

        /* GET /api/door/stream:最近一帧门禁 JPEG。
         *  ?stream=1 → MJPEG 多帧流(multipart/x-mixed-replace):浏览器 <img> 直连连续渲染。
         *              JPEG 会话按门口机推帧全速率(~9fps)发原始帧;H.264 会话没有原始
         *              帧,由 ic_monitor_preview_capture 按需 VENC 抓视频窗补帧(~3fps,
         *              2026-09-27 修"流 200 但 0 字节")。客户端断开即停。
         *  默认       → 单帧(兼容旧 fetch-blob 用法;无帧 204)。 */
        if (strncmp(path, "/api/door/stream", 16) == 0) {
            int jlen = 0;
            unsigned char * jpg = NULL;
            if (strstr(path, "stream=1")) {
                /* 交专属线程推流(见 ic_mjstream_thread 的说明:内联跑会占死单线程 web 服务)。
                 * s_mjstream_fd 同时是"告诉 accept 循环别 close 这个 fd"的标志。 */
                int old = s_mjstream_fd;
                if (old >= 0 && old != c) { shutdown(old, SHUT_RDWR); }   /* 旧流线程会自己收尾 */
                s_mjstream_fd = c;
                pthread_t t;
                if (pthread_create(&t, NULL, ic_mjstream_thread, (void *)(long)c) == 0) {
                    pthread_detach(t);
                    return;                                  /* fd 交给线程,不回给 accept 循环 */
                }
                s_mjstream_fd = -1;                          /* 起线程失败:退回单张图响应 */
            }
            /* 单帧(兼容旧 fetch-blob 用法):
             *  · JPEG 会话:回缓存的门口机原始帧(零编码;无帧 204);
             *  · H.264 会话:没有原始 JPEG 可用 → 现抓视频窗一帧(回旧缓存会冻住不动)。
             * 指针都是新缓冲(copy/抓帧各自 malloc),不能把 s_lastjpg 直接交出去
             * (生产者会 realloc)。本路由是重端点,已持 s_heavy_mx。 */
            if (ic_monitor_hw_preview_active()) {
                int plen = 0;
                unsigned char * pj = ic_monitor_preview_capture(&plen);
                if (!pj || plen <= 0) ic_web_respond(c, 204, "text/plain", "");
                else                  ic_web_respond_bin(c, 200, "image/jpeg", pj, plen);
                free(pj);
                return;
            }
            if (ic_monitor_copy_last_jpeg(&jpg, &jlen) != 0 || !jpg || jlen <= 0)
                ic_web_respond(c, 204, "text/plain", "");
            else
                ic_web_respond_bin(c, 200, "image/jpeg", jpg, jlen);
            free(jpg);
            return;
        }

        /* GET /api/mem:内存诊断(2026-09-26 加)。
         * 为什么要它:门禁监控跑几分钟后"整机失联"(内核 OOM 把 telnetd/getty 一起杀),
         * 那时 telnet/web 都没了、现场只剩断电重启。有了这个接口就能**一边看监控一边
         * 盯趋势** —— 关键判据:app 的 VmRSS 涨(应用侧吃内存)还是只有 MemFree 掉
         * (内核/slab/DMA 侧吃内存),再决定往哪查。 */
        if (strncmp(path, "/api/mem", 8) == 0 && strcmp(method, "GET") == 0) {
            char mb[1500];      /* 局部:本端点走并发(轻),static 会被并发写坏 */
            int off = 0;
            off += snprintf(mb + off, sizeof(mb) - off, "ver=%s\n", IC_VERSION_STR);
            const char * want[] = { "VmRSS:", "VmHWM:", "VmSize:", "VmData:", "Threads:" };
            FILE * f = fopen("/proc/self/status", "r");
            if (f) {
                char l[192];
                while (fgets(l, sizeof l, f)) {
                    for (int i = 0; i < 5; i++)
                        if (!strncmp(l, want[i], strlen(want[i]))) { off += snprintf(mb+off, sizeof(mb)-off, "%s", l); break; }
                }
                fclose(f);
            }
            const char * kw[] = { "MemTotal:", "MemFree:", "MemAvailable:", "Slab:", "SUnreclaim:", "KernelStack:" };
            f = fopen("/proc/meminfo", "r");
            if (f) {
                char l[192];
                while (fgets(l, sizeof l, f)) {
                    for (int i = 0; i < 6; i++)
                        if (!strncmp(l, kw[i], strlen(kw[i]))) { off += snprintf(mb+off, sizeof(mb)-off, "%s", l); break; }
                }
                fclose(f);
            }
            /* LVGL 池用量:内存紧时这是"UI 自己涨没涨"的直接指标 */
            lv_mem_monitor_t lm;
            lv_mem_monitor(&lm);
            off += snprintf(mb + off, sizeof(mb) - off,
                "lvgl_pool total=%u free=%u max_used=%u used_pct=%u%% frag=%u%%\n",
                (unsigned)lm.total_size, (unsigned)lm.free_size,
                (unsigned)lm.max_used, (unsigned)lm.used_pct, (unsigned)lm.frag_pct);
            ic_web_respond(c, 200, "text/plain; charset=utf-8", mb);
            return;
        }

        /* GET /api/monitor:监控屏诊断(当前镜头/源 + 拉流与解码状态一行文本) */
        if (strncmp(path, "/api/monitor", 12) == 0 && strcmp(method, "GET") == 0) {
            static char mbody[1024];
            ic_monitor_stat(mbody, sizeof(mbody));
            ic_web_respond(c, 200, "text/plain; charset=utf-8", mbody);
            return;
        }
        /* ---- 现场网监控/对讲/解锁(立林私有 UDP 协议,见 docs §9.25~9.27) ---- */
        if (strncmp(path, "/api/sdp", 8) == 0 && strcmp(method, "GET") == 0) {
            char b[192];
            ic_sdp_client_status(b, sizeof b);
            int n = (int)strlen(b);
            snprintf(b + n, (size_t)(sizeof b - n), " svc=%d%s%s",
                     ic_sdp_server_state(),
                     ic_sdp_server_state() == IC_SDP_SVC_RINGING ? " ringing" : "",
                     ic_sdp_server_state() == IC_SDP_SVC_ACTIVE ? " active" : "");
            ic_web_respond(c, 200, "text/plain; charset=utf-8", b);
            return;
        }
        /* 远程投屏:实时 raw 差分包(512x300,零 PNG 编码 → 带宽即延迟)。
         * 静止 UI→瞬时"无变化"头;小变更→只发脏区;视频/大面积→整帧。 */
        /* 诊断:整屏对象树 dump(绝对坐标/背景/圆角/文本),定位绿色残留的绘制者 */
        if (strncmp(path, "/api/uidump", 11) == 0) {
            static char ub[48000];
            int n = ic_home_uidump(ub, (int)sizeof ub);
            ic_web_respond(c, 200, "text/plain; charset=utf-8", n > 0 ? ub : "empty");
            return;
        }
        if (strncmp(path, "/api/frame", 10) == 0) {
            /* 远程预览保活:每次轮询重置闲置计时 → 有预览看时设备不锁屏
             * (锁屏=背光暗/待机页,预览会照成"黑屏")。轮询只在预览 tab
             * 可见时进行,页面隐藏即停 → 设备照常休眠。 */
            ic_ui_activity();
            /* ?res= 0/1/2 → 512x300 / 768x450 / 1024x600(投屏分辨率档位) */
            int res = 0;
            const char *rp = strstr(path, "res=");
            if (rp) { res = atoi(rp + 4); if (res < 0) res = 0; if (res > 2) res = 2; }
            /* 诊断(2026-09-19 绿底定位):?rect=x,y,w,h[&src=draw] 直读指定矩形,
             * 不做差分/编码 —— 用于对照"LVGL 绘制缓冲"与"屏上帧缓冲"的同一块像素:
             * 绘制缓冲干净而屏上残留 → 该区域没被 flush 覆盖;绘制缓冲也绿 → 绘制阶段。 */
            const char *qr = strstr(path, "rect=");
            if (qr) {
                int rx = 0, ry = 0, rw = 0, rh = 0;
                if (sscanf(qr + 5, "%d,%d,%d,%d", &rx, &ry, &rw, &rh) == 4) {
                    int dsrc = (strstr(path, "src=draw") != NULL) ? 1 : 0;
                    unsigned char *rb = NULL; size_t rl = 0;
                    if (ic_capture_debug_rect(dsrc, rx, ry, rw, rh, &rb, &rl) == 0 && rb) {
                        ic_web_respond_bin(c, 200, "application/octet-stream", rb, rl);
                        free(rb);        /* malloc */
                    } else ic_web_respond(c, 500, "text/plain", "rect failed");
                    return;
                }
            }
            /* ★OOM 稳定化(2026-09-27):浏览器投屏 tab 每 250ms 拉一次本接口,而
             * H.264 会话期视频窗每帧都在变 ⇒ 差分恒判"大面积" ⇒ 每次轮询都跑一遍
             * 整屏 VENC 硬件编码 + 1.8MB 基线比对/拷贝。4Hz 编码叠上 MJPEG 补帧的
             * 640x440 抓帧(两档尺寸交替开关编码器),真机 MemAvailable 被打到 4.5MB
             * → OOM killer 选中 app(oom_score_adj=+500)→ 网络饿死整机失联。
             * 会话期把真实抓帧压到 ≥500ms 一次,间隔内回 mode2"无变化"(前端本就
             * 保持上一帧);非会话期不动(静态 UI 差分便宜,不该牺牲投屏流畅度)。 */
            if (ic_monitor_hw_preview_active()) {
                static unsigned long long s_frame_throttle_ms = 0;
                struct timeval tv;
                gettimeofday(&tv, NULL);
                unsigned long long now =
                    (unsigned long long)tv.tv_sec * 1000 + (unsigned long long)tv.tv_usec / 1000;
                if (s_frame_throttle_ms && now - s_frame_throttle_ms < 500) {
                    unsigned char nh[IC_CAP_RAW_HDR];
                    memset(nh, 0, sizeof nh);
                    nh[0] = 2;                       /* mode2 = 无变化,前端保持上一帧 */
                    ic_web_respond_bin(c, 200, "application/octet-stream",
                                       nh, IC_CAP_RAW_HDR);
                    return;
                }
                s_frame_throttle_ms = now;
            }
            unsigned char *raw = NULL; size_t len = 0;
            if (ic_capture_raw(res, &raw, &len) == 0 && raw && len)
                ic_web_respond_bin(c, 200, "application/octet-stream", raw, len);
            else
                ic_web_respond(c, 500, "text/plain", "capture failed");
            free(raw);      /* ic_capture_raw 用 malloc */
            return;
        }
        /* 截图:全分辨率 1024x600 硬件 JPEG(ic_capture_jpeg,venc 常开不换档)。
         * 弃用 PNG 软编(lodepng ~2.6s);JPEG 硬件编码 ~0.3s 且体积减半。
         * ★门禁监控在跑时改走"复用门口机原始帧"(见下):屏幕内容每帧都在变,
         *   每次请求都跑一遍 VENC 硬件编码会让 VENC 与正在解码的 VDEC 同时上 ——
         *   而这一帧门口机刚推来的原始 JPEG 就在内存里,直接发,零编码。 */
        if (strncmp(path, "/api/snap", 9) == 0) {
            unsigned char *img = NULL; size_t len = 0;
            /* ★截图 = **真实屏面**(2026-09-26 晚用户实测后改回):监控内容有它自己的
             * 接口 /api/door/stream;把两者混在一起会让"截图/投屏"看到门口机画面而不是
             * 屏面(用户原话:"投屏的接口和查看监控内容的接口是不是合并了")。 */
            int vx, vy, vw, vh, jl = 0;
            int live = 0; (void)live;
            if (live && ic_monitor_copy_last_jpeg(&img, &jl) == 0 && img && jl > 0) {
                static int s_said = 0;
                if (s_said++ < 3)
                    printf("[web] /api/snap 复用缓存原始帧(%d B,视频窗 %d,%d %dx%d,零编码)\n",
                           jl, vx, vy, vw, vh);
                ic_web_respond_bin(c, 200, "image/jpeg", img, (size_t)jl);
                free(img);
                return;
            }
            free(img); img = NULL; len = 0;
            /* 门禁画面正在屏上但缓存帧拿不到(拷贝失败/刚好被替换):直接回 204,
             * **不回退 VENC 整屏编码** —— 用户要的就是"门禁流着时 VENC 不上场"
             * (VENC+软解并发抢 CPU 时 web 会被拖到超时)。前端会重试。 */
            if (live) { ic_web_respond(c, 204, "text/plain", ""); return; }
            if (ic_capture_jpeg(2, &img, &len) == 0 && img && len)
                ic_web_respond_bin(c, 200, "image/jpeg", img, len);
            else
                ic_web_respond(c, 500, "text/plain", "capture failed");
            free(img);              /* ic_capture_jpeg 用 malloc */
            return;
        }

        /* /api/home_layout: 首页可配置布局(完整 JSON)。
         * 有文件 → 原样回传(Web 编辑的无损往返);缺失/空 → 默认 4x2。 */
        if (strncmp(path, "/api/home_layout", 16) == 0) {
            static char body[IC_WEB_REQ_MAX];
            FILE * hf = fopen(IC_HOME_LAYOUT_PATH_DEV, "r");
            size_t rd = 0;
            if (hf) {
                rd = fread(body, 1, sizeof(body) - 1, hf);
                fclose(hf);
            }
            body[rd] = '\0';
            if (rd == 0) {          /* 无配置 → 序列化默认布局供编辑器编辑 */
                ic_home_layout_t def;
                ic_home_layout_default(&def);
                ic_home_layout_serialize(&def, body, sizeof body);
            }
            ic_web_respond(c, 200, "application/json", body);
            return;
        }

        /* /bg/<key>.png:主题静态 PNG(web 控制台预览/壁纸)。
         * 解析到 /data/theme 后原字节回发;非 /api、非 /bg 则回管理页 HTML。 */
        if (strncmp(path, "/bg/", 4) == 0) {
            size_t n = strlen(path);
            if (n > 4 + 4 && strncmp(path + n - 4, ".png", 4) == 0) {
                char key[96];
                memcpy(key, path + 4, n - 4 - 4); key[n - 4 - 4] = '\0';
                char fpath[280];
                if (ic_theme_resolve(key, fpath, sizeof fpath)) {
                    FILE * f = fopen(fpath, "rb");
                    if (f) {
                        if (fseek(f, 0, SEEK_END) == 0) {
                            long sz = ftell(f);
                            if (sz > 0 && sz <= (2 << 20)) {
                                rewind(f);
                                void * buf = malloc((size_t)sz);
                                if (buf) {
                                    if (fread(buf, 1, (size_t)sz, f) == (size_t)sz)
                                        ic_web_respond_bin(c, 200, "image/png", buf, (size_t)sz);
                                    else
                                        ic_web_respond(c, 404, "text/plain", "read fail");
                                    free(buf);
                                    fclose(f);
                                    return;
                                }
                            }
                        }
                        fclose(f);
                    }
                }
            }
            ic_web_respond(c, 404, "text/plain", "not found");
            return;
        }

        ic_web_respond(c, 200, "text/html", IC_WEB_INDEX);
        return;
    }

    /* POST /api/wifi/connect: {"ssid":"x","psk":"y"} */
    if (strcmp(method, "POST") == 0 && strncmp(path, "/api/wifi/connect", 17) == 0) {
        char * body = strstr(req, "\r\n\r\n");
        if (body) {
            body += 4;
            char ssid[64], psk[128];
            jget_str(body, "ssid", ssid, sizeof(ssid));
            jget_str(body, "psk", psk, sizeof(psk));
            if (ssid[0])
                ic_wifi_connect(ssid, psk[0] ? psk : "");
        }
        ic_web_respond(c, 200, "application/json", "{\"ok\":1}");
        return;
    }

    /* POST /api/eth/cfg: 有线网络应用。{"dhcp":1} 或 {"dhcp":0,"ip":..,"mask":..,"gw":..,"dns":..} */
    if (strcmp(method, "POST") == 0 && strncmp(path, "/api/eth/cfg", 12) == 0) {
        char * body = strstr(req, "\r\n\r\n");
        if (body) {
            body += 4;
            int dhcp = jget_int(body, "dhcp", 1);
            char ip[32], mask[32], gw[32], dns[32];
            jget_str(body, "ip",   ip,   sizeof(ip));
            jget_str(body, "mask", mask, sizeof(mask));
            jget_str(body, "gw",   gw,   sizeof(gw));
            jget_str(body, "dns",  dns,  sizeof(dns));
            ic_eth_apply(dhcp,
                         ip[0]   ? ip   : NULL,
                         mask[0] ? mask : NULL,
                         gw[0]   ? gw   : NULL,
                         dns[0]  ? dns  : NULL);
        }
        ic_web_respond(c, 200, "application/json", "{\"ok\":1}");
        return;
    }

    /* POST /api/sdp/start: 现场网起监控/对讲会话
     *   {"ip":"10.99.15.3","peer":"0006-0001","kind":0,"my":"0006-3001"} */
    if (strcmp(method, "POST") == 0 && strncmp(path, "/api/sdp/start", 14) == 0) {
        char * body = strstr(req, "\r\n\r\n");
        if (body) {
            body += 4;
            char ip[32], peer[16], my[16];
            jget_str(body, "ip",   ip,   sizeof ip);
            jget_str(body, "peer", peer, sizeof peer);
            jget_str(body, "my",   my,   sizeof my);
            int kind = jget_int(body, "kind", 0);
            /* 可选 codec:0=auto(默认,H264) 1=jpeg 2=h264 */
            int codec = jget_int(body, "codec", -1);
            if (codec >= 0) ic_sdp_client_set_codec(codec);
            char b[96], outf[96] = "";
            /* 默认不落盘:视频只上屏。
             * /tmp 是 tmpfs(RAM 盘,上限 27MB,无 swap),落盘 17MB+ 会吃光 RAM →
             * 内核 OOM 杀进程 + WiFi skb 分配失败(实测整机失联)。屏上显示不需要文件。
             * ★诊断用:`{"outfile":"/tmp/x.bin"}` 才落盘 —— 抓码流做 NAL 结构对比
             * (H.264 frames=0 的定位需要它:看进来的 AU 到底是不是完整帧)。
             * 只用于短时抓包,抓完记得删文件。 */
            jget_str(body, "outfile", outf, sizeof outf);
            if (outf[0]) printf("[web] 会话视频落盘 -> %s\n", outf);
            int rc = ic_sdp_client_start(ip[0] ? ip : NULL,
                                         peer[0] ? peer : NULL,
                                         my[0]   ? my   : NULL,
                                         kind, outf[0] ? outf : NULL);
            snprintf(b, sizeof b, "{\"rc\":%d}", rc);
            ic_web_respond(c, 200, "application/json", b);
        } else {
            ic_web_respond(c, 200, "application/json", "{\"rc\":-1}");
        }
        return;
    }
    /* POST /api/sdp/hook:向门禁发 HOOK(0x15) 查能力清单(看应答里有没有 GroupId 等) */
    if (strcmp(method, "POST") == 0 && strncmp(path, "/api/sdp/hook", 13) == 0) {
        ic_sdp_client_hook();
        ic_web_respond(c, 200, "application/json", "{\"ok\":1}");
        return;
    }

    /* POST /api/sdp/codec {"codec":0|1|2|3}:运行期切换视频编码模式(下次 start 生效)。
     * 0=auto(H264+JPEG 双条) 1=jpeg 2=h264(双条,硬解) 3=h264-only(单条 INVITE) */
    if (strcmp(method, "POST") == 0 && strncmp(path, "/api/sdp/codec", 14) == 0) {
        char * body = strstr(req, "\r\n\r\n");
        int codec = body ? jget_int(body + 4, "codec", IC_SDP_CODEC_AUTO) : IC_SDP_CODEC_AUTO;
        ic_sdp_client_set_codec(codec);
        ic_web_respond(c, 200, "application/json", "{\"ok\":1}");
        return;
    }
    /* POST /api/sdp/srvvideo {"on":0|1}:被叫来电视频硬解接屏开关。★默认关 ——
     * 推流 10~15s 必 SIGBUS(/data/ic_fault.log,BSP 第二层崩待定位),真机门口机
     * 来电必推流,默认开等于来电必崩;出画已真机实证,排障/验收时开。 */
    if (strcmp(method, "POST") == 0 && strncmp(path, "/api/sdp/srvvideo", 17) == 0) {
        char * body = strstr(req, "\r\n\r\n");
        int on = body ? jget_int(body + 4, "on", -1) : -1;
        int cur = ic_sdp_server_video(on);
        char b[40];
        snprintf(b, sizeof b, "{\"ok\":1,\"video\":%d}", cur);
        ic_web_respond(c, 200, "application/json", b);
        return;
    }
    if (strcmp(method, "POST") == 0 && strncmp(path, "/api/sdp/unlock", 15) == 0) {
        ic_sdp_client_unlock();
        ic_web_respond(c, 200, "application/json", "{\"ok\":1}");
        return;
    }
    /* ---- 在线更新(2026-10-01,参照 AqaraS1E-Custom-GUI 发布形态)----
     * 设备自主从 GitHub 发布仓(leelen_v36_custom_gui)检查/下载/刷写:
     *   POST /api/update/check    多源拉 version.json(raw→ghfast→jsdelivr,后台)
     *   POST /api/update/download 后台拉 usr.sqsh4.new 落 /tmp(TLS 走 ssl_client)
     *   POST /api/update/apply    自更新脚本:app 退出→mtdw 刷 mtd6→reboot
     *   GET  /api/update/status   状态+进度(cur/remote/got/size/notes)
     *   POST /api/update/abort    清状态删临时文件 */
    if (strcmp(method, "POST") == 0 && strncmp(path, "/api/update/check", 17) == 0) {
        int rc = ic_ota_check_start();
        ic_web_respond(c, 200, "application/json", rc == 0 ? "{\"ok\":1}" : "{\"ok\":0}");
        return;
    }
    if (strcmp(method, "POST") == 0 && strncmp(path, "/api/update/download", 20) == 0) {
        int rc = ic_ota_download_start();
        char b[40];
        snprintf(b, sizeof b, "{\"ok\":%d}", rc == 0 ? 1 : 0);
        ic_web_respond(c, 200, "application/json", b);
        return;
    }
    if (strcmp(method, "POST") == 0 && strncmp(path, "/api/update/apply", 17) == 0) {
        int rc = ic_ota_apply();
        char b[48];
        snprintf(b, sizeof b, "{\"ok\":%d,\"reboot\":1}", rc == 0 ? 1 : 0);
        ic_web_respond(c, 200, "application/json", b);
        return;
    }
    if (strcmp(method, "POST") == 0 && strncmp(path, "/api/update/abort", 17) == 0) {
        ic_ota_abort();
        ic_web_respond(c, 200, "application/json", "{\"ok\":1}");
        return;
    }
    /* 浏览器中转上传(直连被 DNS 污染时 Web 端 fetch 后分块 POST;见 ic_ota.c) */
    if (strcmp(method, "POST") == 0 && strncmp(path, "/api/update/begin", 17) == 0) {
        char * body = strstr(req, "\r\n\r\n");
        long size = body ? jget_int(body + 4, "size", 0) : 0;
        char md5[40] = "", ver[32] = "";
        if (body) { jget_str(body + 4, "md5", md5, sizeof md5); jget_str(body + 4, "ver", ver, sizeof ver); }
        int rc = ic_ota_begin(size, md5, ver);
        char b[32];
        snprintf(b, sizeof b, "{\"ok\":%d}", rc == 0 ? 1 : 0);
        ic_web_respond(c, 200, "application/json", b);
        return;
    }
    if (strcmp(method, "POST") == 0 && strncmp(path, "/api/update/chunk", 17) == 0) {
        /* body = 原始二进制(octet-stream),ic_web_read_req 已按 Content-Length 收满 */
        const char * body = strstr(req, "\r\n\r\n");
        if (!body) { ic_web_respond(c, 400, "application/json", "{\"ok\":0}"); return; }
        body += 4;                     /* ★跳过 \r\n\r\n:不跳会把头分隔符写进镜像首块 */
        long clen = ic_web_content_length(req, body);
        int rc = ic_ota_chunk((const unsigned char *)body, (int)clen);
        char b[48];
        snprintf(b, sizeof b, "{\"ok\":1,\"done\":%d}", rc == 1 ? 1 : 0);
        ic_web_respond(c, 200, "application/json", b);
        return;
    }
    if (strcmp(method, "POST") == 0 && strncmp(path, "/api/update/finalize", 19) == 0) {
        int rc = ic_ota_finalize();
        char b[40];
        snprintf(b, sizeof b, "{\"ok\":%d}", rc == 0 ? 1 : 0);
        ic_web_respond(c, 200, "application/json", b);
        return;
    }
    /* POST /api/sdp/call {ip,peer,my[,codec]}:主动拨号对讲(主叫 CALL)。
     * 成功则切对讲屏显示"呼叫中..."。 */
    if (strcmp(method, "POST") == 0 && strncmp(path, "/api/sdp/call", 13) == 0) {
        char * body = strstr(req, "\r\n\r\n");
        if (body) {
            body += 4;
            char ip[32], peer[16], my[16];
            jget_str(body, "ip",   ip,   sizeof ip);
            jget_str(body, "peer", peer, sizeof peer);
            jget_str(body, "my",   my,   sizeof my);
            if (!my[0]) {                       /* 未给本机号 → 用配置 */
                const ic_eng_cfg_t * eng = ic_cfg_eng();
                snprintf(my, sizeof my, "%s", (eng && eng->code[0]) ? eng->code : "0006-3001");
            }
            int codec = jget_int(body, "codec", -1);
            if (codec >= 0) ic_sdp_client_set_codec(codec);
            if (!ip[0] && peer[0]) {
                /* 没带 IP 就按号码解析(与 /api/door/unlock 同一入口:表 → 6789 明文 → 9876) */
                unsigned int dip = ic_addr_resolve_now(peer, 800);
                if (dip) { struct in_addr ia; ia.s_addr = htonl(dip); snprintf(ip, sizeof(ip), "%s", inet_ntoa(ia)); }
            }
            int rc = ic_sdp_client_start(ip[0] ? ip : NULL,
                                         peer[0] ? peer : NULL,
                                         my[0]   ? my   : NULL,
                                         IC_SDP_KIND_CALL, NULL);
            if (rc == 0) ic_talk_request_calling();
            char b[64];
            snprintf(b, sizeof b, "{\"rc\":%d}", rc);
            ic_web_respond(c, 200, "application/json", b);
        } else {
            ic_web_respond(c, 200, "application/json", "{\"rc\":-1}");
        }
        return;
    }
    /* POST /api/sdp/keepalive {"on":0|1,"sub":N}:每 7s LISTEN/保活开关(A/B 用) */
    if (strcmp(method, "POST") == 0 && strncmp(path, "/api/sdp/keepalive", 18) == 0) {
        char * body = strstr(req, "\r\n\r\n");
        int on  = body ? jget_int(body + 4, "on", -1) : -1;
        int sub = body ? jget_int(body + 4, "sub", -1) : -1;
        ic_sdp_client_set_keepalive(on, sub);
        ic_web_respond(c, 200, "application/json", "{\"ok\":1}");
        return;
    }

    /* POST /api/sdp/res {"res":"1"}:运行期切 INVITE Resolution 档(测门禁 JPEG 采样)。
     * 例: "1" / "0" / "2" / "3" / "4,3,0"(默认) */
    if (strcmp(method, "POST") == 0 && strncmp(path, "/api/sdp/res", 12) == 0) {
        char * body = strstr(req, "\r\n\r\n");
        char res[16] = "4,3,0";
        if (body) jget_str(body + 4, "res", res, sizeof res);
        ic_sdp_client_set_resolution(res);
        ic_web_respond(c, 200, "application/json", "{\"ok\":1}");
        return;
    }
    /* POST /api/sdp/answer:应答当前呼入(回 ACK + 开双向音频)。 */
    if (strcmp(method, "POST") == 0 && strncmp(path, "/api/sdp/answer", 15) == 0) {
        int rc = ic_sdp_server_answer();
        char b[64];
        snprintf(b, sizeof b, "{\"rc\":%d}", rc);
        ic_web_respond(c, 200, "application/json", b);
        return;
    }
    if (strcmp(method, "POST") == 0 && strncmp(path, "/api/sdp/hangup", 15) == 0) {
        if (ic_sdp_server_state() != IC_SDP_SVC_IDLE)
            ic_sdp_server_hangup();      /* 被叫:回 0x14 */
        else if (ic_sdp_client_running()) {
            ic_sdp_client_hangup();      /* 主叫:先发 0x14 通知对端 */
            usleep(50000);
            ic_sdp_client_stop();        /* 再整停会话(释放端口+恢复被叫监听) */
        }
        ic_web_respond(c, 200, "application/json", "{\"ok\":1}");
        return;
    }
    if (strcmp(method, "POST") == 0 && strncmp(path, "/api/sdp/stop", 13) == 0) {
        ic_sdp_client_stop();
        ic_web_respond(c, 200, "application/json", "{\"ok\":1}");
        return;
    }

    /* POST /api/exec: Web 终端执行一条 shell 命令(参照 S1E 的 exec_cmd)。
     * body {"cmd":"ps"} → {"code":N,"output":"..."}(stderr 合并、输出截断 12KB)。
     * 注意:本接口等价于 root shell,控制台无鉴权 —— 仅限可信内网使用。 */
    if (strcmp(method, "POST") == 0 && strncmp(path, "/api/exec", 9) == 0) {
        char * body = strstr(req, "\r\n\r\n");
        char cmd[512] = "";
        if (!body) { ic_web_respond(c, 400, "application/json", "{\"code\":-1,\"output\":\"no body\"}"); return; }
        jget_str(body + 4, "cmd", cmd, sizeof cmd);
        if (!cmd[0]) { ic_web_respond(c, 400, "application/json", "{\"code\":-1,\"output\":\"empty cmd\"}"); return; }
        ic_flight_event("web 终端执行: %.120s", cmd);
        /* 输出走临时文件再 cat 回管道:cmd 里带 `&` 的后台子进程会继承管道写端,
         * 直接读管道永远等不到 EOF → 本连接线程被永久占死(2026-09-28 真机:
         * 一条 `telnetd &` 让 web 并发槽位少一个,几个之后整站排队假死)。
         * 重定向到文件后,占文件的是子进程,管道写端只有 shell+cat,EOF 必到。
         * 执行时限见 ic_web_exec_run:默认 60s,body {"timeout":N} 可调(1..600)。 */
        char tmpf[64];
        snprintf(tmpf, sizeof tmpf, "/tmp/.we.%lu.out", (unsigned long)pthread_self());
        char full[700];
        snprintf(full, sizeof full, "( %s ) > %s 2>&1; cat %s; rm -f %s", cmd, tmpf, tmpf, tmpf);
        int tmo = jget_int(body + 4, "timeout", 60);
        if (tmo < 1) tmo = 1;
        if (tmo > 600) tmo = 600;
        static char obuf[14000];
        int rc = ic_web_exec_run(full, obuf, (int)sizeof obuf, tmo);
        if (rc < 0) {
            ic_web_respond(c, 200, "application/json", "{\"code\":-1,\"output\":\"fork/pipe 失败\"}");
            return;
        }
        if (rc == 124 && (int)strlen(obuf) < (int)sizeof obuf - 64) {
            strcat(obuf, "\n[timeout] 超时被杀,可用 {\"timeout\":N} 调(1..600s)");
        }
        {
            char resp[16000];
            char esc[15000];
            json_str_esc(esc, sizeof esc, obuf);
            snprintf(resp, sizeof resp, "{\"code\":%d,\"output\":\"%s\"}", rc, esc);
            ic_web_respond(c, 200, "application/json", resp);
        }
        return;
    }

    /* POST /api/restore: 配置恢复。body = GET /api/backup 的原文(schema+files)。
     * 逐个文件写回 → ic_cfg_load 重新读入 → 注册表重建 + 首页热更。 */
    if (strcmp(method, "POST") == 0 && strncmp(path, "/api/restore", 12) == 0) {
        char * body = strstr(req, "\r\n\r\n");
        if (!body) { ic_web_respond(c, 400, "application/json", "{\"ok\":0,\"err\":\"no body\"}"); return; }
        body += 4;
        if (!strstr(body, "leelen-intercom-backup")) {
            ic_web_respond(c, 400, "application/json",
                           "{\"ok\":0,\"err\":\"不是本机备份文件(缺 schema)\"}");
            return;
        }
        int nfile = 0;
        for (int i = 0; IC_BK_FILES[i]; i++) {
            const char * p = strstr(body, IC_BK_FILES[i]);
            if (!p) continue;
            p = strchr(p, ':');
            if (!p) continue;
            p++;
            while (*p == ' ' || *p == '\t') p++;
            if (*p != '"') continue;
            p++;
            char raw[12000];
            int n = 0;
            while (*p && n < (int)sizeof raw - 1) {
                if (*p == '\\' && p[1]) {                 /* 解转义(\n \t \" \\ \/ \uXXXX 略) */
                    p++;
                    switch (*p) {
                    case 'n': raw[n++] = '\n'; break;
                    case 't': raw[n++] = '\t'; break;
                    case 'r': raw[n++] = '\r'; break;
                    case 'u': {                            /* \uXXXX:仅 ASCII 段可用 */
                        unsigned v = 0;
                        for (int k = 1; k <= 4 && p[k]; k++) {
                            char ch = p[k];
                            v = v * 16 + (unsigned)((ch >= '0' && ch <= '9') ? ch - '0' :
                                                    (ch >= 'a' && ch <= 'f') ? ch - 'a' + 10 :
                                                    (ch >= 'A' && ch <= 'F') ? ch - 'A' + 10 : 0);
                        }
                        if (v && v < 0x80) raw[n++] = (char)v;
                        p += 4;
                        break; }
                    default:  raw[n++] = *p; break;
                    }
                    p++;
                } else if (*p == '"') {
                    p++; break;
                } else {
                    raw[n++] = *p++;
                }
            }
            raw[n] = 0;
            if (n <= 0) continue;
            char fpath[128];
            snprintf(fpath, sizeof fpath, IC_CFG_DIR "/%s", IC_BK_FILES[i]);
            FILE * f = fopen(fpath, "w");
            if (!f) continue;
            if (fwrite(raw, 1, (size_t)n, f) == (size_t)n) nfile++;
            fclose(f);
        }
        if (nfile <= 0) {
            ic_web_respond(c, 200, "application/json", "{\"ok\":0,\"err\":\"没有可写入的配置项\"}");
            return;
        }
        ic_cfg_load();
        ic_entity_sync_init();
        ic_home_layout_set_dirty();
        ic_flight_event("配置恢复:写入 %d 个文件并热重载", nfile);
        char resp[96];
        snprintf(resp, sizeof resp, "{\"ok\":1,\"files\":%d}", nfile);
        ic_web_respond(c, 200, "application/json", resp);
        return;
    }

    /* DELETE /api/flight: 清空黑匣子 */
    if (strcmp(method, "DELETE") == 0 && strncmp(path, "/api/flight", 11) == 0) {
        ic_flight_clear();
        ic_web_respond(c, 200, "application/json", "{\"ok\":1}");
        return;
    }

    /* POST /api/screen: 外部传感器/HA/主机调开屏关屏。{"on":1|0} */
    if (strcmp(method, "POST") == 0 && strncmp(path, "/api/screen", 11) == 0) {
        char * body = strstr(req, "\r\n\r\n");
        int on = body ? jget_int(body + 4, "on", -1) : -1;
        if (on >= 0) { ic_screen_set_power(on); ic_flight_event("屏幕 %s(web)", on ? "点亮" : "熄灭"); }
        ic_web_respond(c, 200, "application/json", "{\"ok\":1}");
        return;
    }

    /* POST /api/backlight: 亮度即改即存(设置页). {"duty":0..100} 运行时 + 持久 */
    if (strcmp(method, "POST") == 0 && strncmp(path, "/api/backlight", 14) == 0) {
        char * body = strstr(req, "\r\n\r\n");
        if (body) {
            int duty = jget_int(body + 4, "duty", -1);
            if (duty >= 0 && duty <= 100) {
                ic_screen_set_backlight_duty(duty);
                ic_app_cfg_t ap = *ic_cfg_app();
                ap.brightness = duty;
                ic_cfg_app_set(&ap);  /* 持久化到 /etc/config/intercom/app.json(可写) */
            }
        }
        ic_web_respond(c, 200, "application/json", "{\"ok\":1}");
        return;
    }

    /* POST /api/act: 动作。op=reboot(RAM 启动:重启后回内存系统)
     *               op=wake 唤醒(解锁/亮屏/刷活动,不注入触点不切屏)
     *               op=home 回主页(唤醒 + 解锁 + 清栈直切 HOME,任意深度真回家)
     *               op=prev|next 首页翻页(不在首页时先回首页再翻;单屏 no-op) */
    if (strcmp(method, "POST") == 0 && strncmp(path, "/api/act", 8) == 0) {
        char * body = strstr(req, "\r\n\r\n");
        char op[16] = {0};
        if (body) jget_str(body + 4, "op", op, sizeof(op));
        if (strcmp(op, "reboot") == 0) {
            ic_web_respond(c, 200, "application/json", "{\"ok\":1}");
            /* 延迟一下让响应先发出去 */
            const char * cmd = "/opt/leelen/reboot.sh &";
            if (access("/opt/leelen/reboot.sh", F_OK) == 0) system(cmd);
            else system("sync; sleep 1; reboot &");
            return;
        }
        if (strcmp(op, "wake") == 0 || strcmp(op, "home") == 0) {
            ic_ui_wake_request(op[0] == 'h' ? 1 : 0);
            ic_web_respond(c, 200, "application/json", "{\"ok\":1}");
            return;
        }
        if (strcmp(op, "prev") == 0 || strcmp(op, "next") == 0) {
            ic_ui_page_request(op[0] == 'n' ? 1 : -1);
            ic_web_respond(c, 200, "application/json", "{\"ok\":1}");
            return;
        }
        ic_web_respond(c, 400, "application/json", "{\"ok\":0,\"err\":\"unknown op\"}");
        return;
    }

    /* POST /api/records/clear: 清空呼叫/报警记录 */
    if (strcmp(method, "POST") == 0 && strncmp(path, "/api/records/clear", 18) == 0) {
        remove(IC_LOGPATH_CALL);
        remove(IC_LOGPATH_ALARM);
        ic_web_respond(c, 200, "application/json", "{\"ok\":1}");
        return;
    }

    if (strcmp(method, "POST") == 0 && strncmp(path, "/api/ha_cfg", 11) == 0) {
        char * body = strstr(req, "\r\n\r\n");
        if (!body) { ic_web_respond(c, 400, "text/plain", "no body"); return; }
        body += 4;
        ic_ha_cfg_t cfg = *ic_cfg_ha();
        jget_str(body, "host", cfg.host, sizeof(cfg.host));
        jget_str(body, "token", cfg.token, sizeof(cfg.token));
        if (jget_int(body, "port", -1) > 0) cfg.port = jget_int(body, "port", cfg.port);
        cfg.enabled = jget_int(body, "enabled", cfg.enabled) ? 1 : 0;
        ic_cfg_ha_set(&cfg);          /* 持久化 + ic_ha 自动在 100ms 内重连生效 */
        ic_web_respond(c, 200, "application/json", "{\"ok\":1}");
        return;
    }

    /* POST /api/cards: 添加卡片。{"entity_id":"x","name":"y","icon":"z","area":null|"a"} */
    if (strcmp(method, "POST") == 0 && strncmp(path, "/api/cards", 10) == 0) {
        char * body = strstr(req, "\r\n\r\n");
        if (!body) { ic_web_respond(c, 400, "text/plain", "no body"); return; }
        body += 4;
        char eid[160], nm[64], icon[72], area[32], type[24];
        jget_str(body, "entity_id", eid, sizeof(eid));
        jget_str(body, "name", nm, sizeof(nm));
        jget_str(body, "icon", icon, sizeof(icon));
        jget_str(body, "area", area, sizeof(area));
        jget_str(body, "type", type, sizeof(type));
        if (!eid[0]) { ic_web_respond(c, 400, "text/plain", "no entity_id"); return; }
        int ok = ic_cards_add(eid, nm[0] ? nm : NULL, type[0] ? type : NULL,
                              icon[0] ? icon : NULL, area[0] ? area : NULL);
        ic_entity_sync_init();        /* 重建引擎注册表并入卡 */
        ic_web_respond(c, 200, "application/json", ok ? "{\"ok\":1}" : "{\"ok\":0}");
        return;
    }

    /* POST /api/home_layout: 保存首页多屏布局(原样落盘 + 重建主页热更)。
     * body = 完整布局 JSON(screens[])。 Web 编辑保存原样写回,设备仅校验含 components。 */
    if (strcmp(method, "POST") == 0 && strncmp(path, "/api/home_layout", 16) == 0) {
        char * body = strstr(req, "\r\n\r\n");
        if (!body) { ic_web_respond(c, 400, "text/plain", "no body"); return; }
        body += 4;
        size_t len = strlen(body);
        if (len == 0 || len > IC_WEB_MAX_BODY || !strstr(body, "screens")) {
            ic_web_respond(c, 400, "application/json", "{\"ok\":0,\"err\":\"bad layout\"}");
            return;
        }
        ic_cfg_dir_ensure();
        FILE * sf = fopen(IC_HOME_LAYOUT_PATH_DEV, "w");
        if (!sf) { ic_web_respond(c, 500, "application/json", "{\"ok\":0,\"err\":\"no fs\"}"); return; }
        int nok = fwrite(body, 1, len, sf) == len;
        fclose(sf);
        if (nok) {
            /* 2026-09-19 用户:「新加的实体即使勾选内联样式也不显示」—— 注册表(g_ents)只在
             * 引擎启动/重建时才收首页实体,新加的卡片实体只存在于**全量发现池**,磁贴
             * ic_ent_tile_decor 的 ic_entity_lookup 落空 → "EL <0, skip controls" → 不出内联。
             * 布局一落盘就置注册表脏(引擎 ≤1 tick 重建并入册,状态也随之进入轮询)。 */
            ic_entity_sync_init();
            ic_home_layout_set_dirty();        /* 主线程 lv_timer 空闲时重建主页热更 */
            ic_flight_event("首页布局已保存(web, %d 字节)", (int)len);
        }
        ic_web_respond(c, 200, "application/json", nok ? "{\"ok\":1}" : "{\"ok\":0}");
        return;
    }

    /* POST /api/statusbar: 保存首页状态栏编排。
     * body = 扁平键 JSON,与设备文件格式一致(见 IC_STBAR_CFG_PATH_DEV):
     *   {"show_wifi":0|1,"show_eth":0|1,"show_bell":0|1,
     *    "temp_en":0|1,"temp_entity":"...", "hum_en":..,"hum_entity":"..",
     *    "pm25_en":..,"pm25_entity":"..", "hcho_en":..,"hcho_entity":".."}
     * 原样落盘 + ic_cfg_load 重新读入内存 + 重建主页热更。 */
    if (strcmp(method, "POST") == 0 && strncmp(path, "/api/statusbar", 14) == 0) {
        char * body = strstr(req, "\r\n\r\n");
        if (!body) { ic_web_respond(c, 400, "text/plain", "no body"); return; }
        body += 4;
        size_t len = strlen(body);
        if (len == 0 || len > IC_WEB_MAX_BODY) {
            ic_web_respond(c, 400, "application/json", "{\"ok\":0,\"err\":\"bad body\"}");
            return;
        }
        ic_cfg_dir_ensure();
        FILE * sf = fopen(IC_STBAR_CFG_PATH_DEV, "w");
        if (!sf) { ic_web_respond(c, 500, "application/json", "{\"ok\":0,\"err\":\"no fs\"}"); return; }
        int nok = fwrite(body, 1, len, sf) == len;
        fclose(sf);
        if (nok) {
            ic_cfg_load();                /* 重新读入 s_stbar(含钳位) */
            ic_entity_sync_init();        /* 顶栏可能绑了池里的 sensor → 重建注册表纳入 */
            ic_home_layout_set_dirty();   /* 主线程 lv_timer 重建主页热更 */
        }
        ic_web_respond(c, 200, "application/json", nok ? "{\"ok\":1}" : "{\"ok\":0}");
        return;
    }

    /* DELETE /api/cards?entity_id=xxx : 删除卡片 */
    if (strcmp(method, "DELETE") == 0 && strncmp(path, "/api/cards", 10) == 0) {
        char * q = strstr(path, "entity_id=");
        if (q) {
            q += 10; char eid[160]; int n = 0;
            while (*q && *q != ' ' && *q != '&' && n < (int)sizeof(eid) - 1) eid[n++] = *q++;
            eid[n] = 0;
            ic_cards_del(eid);
            ic_entity_sync_init();
        }
        ic_web_respond(c, 200, "application/json", "{\"ok\":1}");
        return;
    }

    /* POST /api/cameras: 添加/更新门口机(门禁)。
     * {"num":"0006-0001","name":"单元门","ip":"10.99.15.3","from":"0012-9999"}
     * —— ip 可空(走发现);from 可空(发起者用本机码),跨域门禁配 <对端域>-9999 */
    if (strcmp(method, "POST") == 0 && strncmp(path, "/api/cameras", 12) == 0) {
        char * body = strstr(req, "\r\n\r\n");
        if (!body) { ic_web_respond(c, 400, "text/plain", "no body"); return; }
        body += 4;
        char num[IC_CAM_NUM_LEN], name[IC_CAM_NAME_LEN], ip[IC_CAM_IP_LEN], from[IC_CAM_FROM_LEN];
        jget_str(body, "num", num, sizeof(num));
        jget_str(body, "name", name, sizeof(name));
        jget_str(body, "ip", ip, sizeof(ip));
        jget_str(body, "from", from, sizeof(from));
        /* 兼容旧 entity_id 传号码 */
        if (!num[0]) jget_str(body, "entity_id", num, sizeof(num));
        if (!num[0]) { ic_web_respond(c, 400, "text/plain", "no num"); return; }
        int ok = ic_cfg_cam_add(num, name, ip[0] ? ip : NULL, from[0] ? from : NULL);
        /* 回带保存后的 IP(ip 留空时会按编号自动识别;前端据此提示用户) */
        char rip[IC_CAM_IP_LEN] = "";
        if (ok) ic_cfg_cam_ip_of(num, rip, sizeof(rip));
        char resp[160];
        snprintf(resp, sizeof(resp), "{\"ok\":%d,\"ip\":\"%s\"}", ok ? 1 : 0, rip);
        ic_web_respond(c, 200, "application/json", resp);
        return;
    }

    /* POST /api/door/unlock: 解锁指定门禁(临时会话解锁,Web 独立用)。
     * {"num":"0006-0001"} 或 {"ip":"...","peer":"...","my":"..."} */
    if (strcmp(method, "POST") == 0 && strncmp(path, "/api/door/unlock", 16) == 0) {
        char * body = strstr(req, "\r\n\r\n");
        if (!body) { ic_web_respond(c, 400, "text/plain", "no body"); return; }
        body += 4;
        char num[IC_CAM_NUM_LEN] = "", ip[32] = "", peer[16] = "", my[16] = "";
        jget_str(body, "num", num, sizeof(num));
        jget_str(body, "ip", ip, sizeof(ip));
        jget_str(body, "peer", peer, sizeof(peer));
        jget_str(body, "my", my, sizeof(my));
        const ic_eng_cfg_t * eng = ic_cfg_eng();
        if (!my[0]) snprintf(my, sizeof(my), "%s", eng ? eng->code : "0006-3001");
        if (num[0]) {
            snprintf(peer, sizeof(peer), "%s", num);
            if (!ip[0]) {
                /* 号码→IP 统一入口:表 → 6789 明文 → 9876 组播 */
                unsigned int dip = ic_addr_resolve_now(num, 800);
                if (dip) { struct in_addr ia; ia.s_addr = htonl(dip); snprintf(ip, sizeof(ip), "%s", inet_ntoa(ia)); }
            }
        }
        if (!ip[0] || !peer[0]) { ic_web_respond(c, 400, "text/plain", "no resolvable num"); return; }
        int rc = ic_sdp_client_unlock_num(ip, peer, my);
        char b[48];
        snprintf(b, sizeof(b), "{\"rc\":%d}", rc);
        ic_web_respond(c, 200, "application/json", b);
        return;
    }

    /* POST /api/monitor {"open":1,"lens":N,"snap":1}
     * 远程监视:打开监控屏 / 切镜头(异步,UI 线程执行)+ 触发一次抓拍。
     * 例:{"open":1,"lens":1} 让屏上直接显示第 1 个配置镜头。 */
    if (strcmp(method, "POST") == 0 && strncmp(path, "/api/monitor", 12) == 0) {
        char * mbody = strstr(req, "\r\n\r\n");
        int mopen = 0, mlens = -1, msnap = 0;
        if (mbody) {
            mbody += 4;
            mopen = jget_int(mbody, "open", 0);
            mlens = jget_int(mbody, "lens", -1);
            msnap = jget_int(mbody, "snap", 0);
        }
        char mfile[160] = "";
        jget_str(mbody ? mbody : "", "file", mfile, sizeof(mfile));
        int mfps = jget_int(mbody ? mbody : "", "fps", 15);
        int mdisc = jget_int(mbody ? mbody : "", "discover", 0);
        /* 发现身份(原厂配置 0xB4/0xB5):{"gid":"<16hex>","devnum":"<10hex>","devtype":"1002"}
         * 存 /etc/config/intercom/addr.cfg。抓到对端报文后 /api/monitor 会显示 peer_gid,
         * 填回 gid 即可与本小区互通(原厂按 groupid 过滤:不一致即丢弃)。 */
        {
            char mgid[24] = "", mdev[24] = "", mdt[16] = "";
            jget_str(mbody ? mbody : "", "gid", mgid, sizeof(mgid));
            jget_str(mbody ? mbody : "", "devnum", mdev, sizeof(mdev));
            jget_str(mbody ? mbody : "", "devtype", mdt, sizeof(mdt));
            if (mgid[0] || mdev[0] || mdt[0]) {
                int r1 = mgid[0] ? ic_addr_set_groupid_hex(mgid) : 0;
                int r2 = mdev[0] ? ic_addr_set_devnum_hex(mdev) : 0;
                if (mdt[0]) ic_addr_set_devtype((int)strtol(mdt, NULL, 16));
                int r3 = (r1 == 0 && r2 == 0) ? ic_addr_cfg_save() : -1;
                char ab[512], gh[24];
                ic_addr_groupid_hex(gh, sizeof(gh));
                snprintf(ab, sizeof(ab),
                         "{\"ok\":%d,\"groupid\":\"%s\",\"gid_set\":%d,\"saved\":%d,\"dev_type\":\"%04x\"}",
                         (r1 == 0 && r2 == 0) ? 1 : 0, gh, ic_addr_groupid_set(), r3, ic_addr_devtype());
                ic_web_respond(c, 200, "application/json", ab);
                return;
            }
        }
        if (mdisc > 0) {
            char mnum[24] = "";
            jget_str(mbody ? mbody : "", "num", mnum, sizeof(mnum));
            int got = ic_addr_discover(mnum[0] ? mnum : NULL, 2500);
            static char dbody[1200];
            int off = snprintf(dbody, sizeof(dbody), "{\"ok\":1,\"replies\":%d,\"tab\":\"", got);
            char as[1024]; ic_addr_stat(as, sizeof(as));
            for (const char * q = as; *q && off < (int)sizeof(dbody) - 8; q++) {
                if (*q == '"' || *q == '\n' || *q == '\r' || *q == '\t') dbody[off++] = ' ';
                else dbody[off++] = *q;
            }
            dbody[off++] = '"'; dbody[off++] = '}'; dbody[off] = 0;
            ic_web_respond(c, 200, "application/json", dbody);
            return;
        }
        int mhw = jget_int(mbody ? mbody : "", "hw", -1);
        if (mhw >= 0) ic_monitor_set_hw(mhw);
        /* MJPEG 硬解开关(实验):{"mjhw":1} 开、{"mjhw":0} 关。默认关=纯软解。 */
        int mmjhw = jget_int(mbody ? mbody : "", "mjhw", -1);
        if (mmjhw >= 0) ic_monitor_set_mjhw(mmjhw);
        /* VO 硬转上屏开关:{"vogui":1} 解码帧交 VO 做 YUV→RGB 直写 GUI 层(省 CPU)。
         * 判据:/api/snap 直接能看到画面(读的就是 GUI 层缓冲)+ top 里 CPU 掉下来。 */
        int mvog = jget_int(mbody ? mbody : "", "vogui", -1);
        if (mvog >= 0) ic_monitor_set_vogui(mvog);
#ifdef IC_PLATFORM_AK
        /* ---- 任务3 第一步:硬件视频层(VO VIDEO layer)通路验证 ----
         * {"volayer":1} 在视频窗位置(196,90 640x440)建 VO 视频层并填一块灰(640x480 源→硬件缩放);
         * {"volayer":0} 销毁。**不碰正常监控路径**,只用来让截图证明"VO 视频层真的被硬件合成到屏上"。
         * 灰色 = YUV420SP 全 0x80(Y=128 灰、UV=128 无彩)。 */
        int mvl = jget_int(mbody ? mbody : "", "volayer", -1);
        if (mvl >= 0) {
            if (mvl == 0) {
                anyka_vo_video_layer_destroy();
            } else if (mvl == 2) {          /* GUI 层带 colorkey(键色=品红) */
                anyka_vo_gui_layer_recreate(1);
            } else if (mvl == 3) {          /* GUI 层回退为普通层 */
                anyka_vo_gui_layer_recreate(0);
            } else if (mvl == 4) {          /* 在视频窗位置填一块键色(判定键色是否真透明) */
                anyka_vo_fill_rect(196, 90, 640, 440, 0x00FF00FFu);
            } else if (mvl == 5) {          /* 把 GUI 层挪出屏幕(实证"视频层是否被 GUI 遮挡") */
                anyka_vo_gui_layer_shift(-1024, 0);
            } else if (mvl == 6) {          /* GUI 层移回原位 */
                anyka_vo_gui_layer_shift(0, 0);
            } else if (mvl == 7) {          /* 运行时开 GUI 层 colorkey(品红透明) */
                anyka_vo_gui_layer_set_ck(1);
            } else if (mvl == 8) {          /* 运行时关 colorkey */
                anyka_vo_gui_layer_set_ck(0);
            } else if (mvl == 11) {         /* 探针:YUV 硬转直接写进 GUI 层(判据看 /api/snap) */
                anyka_vo_probe_yuv_to_gui();
            } else if (mvl == 12) {         /* 探针:GUI 层 ARGB8888 + 视频窗 alpha=0(判据看**面板**) */
                anyka_vo_probe_argb_alpha(196, 90, 640, 440);
            } else {
                static unsigned char * gv = NULL;
                size_t need = (size_t)640 * 480 * 3 / 2;
                if (!gv) { gv = (unsigned char *)malloc(need); if (gv) memset(gv, 0x80, need); }
                int cr = anyka_vo_video_layer_create(640, 440, 196, 90);
                int pr = (cr == 0 && gv) ? anyka_vo_put_yuv(gv, 640, 480, 640, 480, 196, 90, 640, 440) : -1;
                printf("[web] volayer create=%d put=%d\n", cr, pr);
            }
        }
#endif
        char mvdec[16] = "";
        jget_str(mbody ? mbody : "", "vdec", mvdec, sizeof(mvdec));
        int msc = jget_int(mbody ? mbody : "", "sc", -1);
        if (mvdec[0] || msc >= 0) {
            int ok_kind = -1;
            if (mvdec[0] == 'y' || mvdec[0] == 'Y') ok_kind = 1;
            else if (mvdec[0] == 'a' || mvdec[0] == 'A') ok_kind = 0;
            ic_monitor_set_vdec_pref(ok_kind, msc);
        }
        if (mopen > 0 || mlens >= 0) ic_monitor_request(mopen, mlens);
        if (mfile[0]) {
            /* 诊断:文件裸流回放,由 UI 线程执行(不能跨线程碰 LVGL) */
            ic_monitor_request(1, -1);
            ic_monitor_request_file(mfile, mfps);
        }
        char pathout[256] = "";
        int rc = 0;
        if (msnap > 0) rc = ic_monitor_snap_now(pathout, sizeof(pathout));
        static char sbody[384];
        snprintf(sbody, sizeof(sbody),
                 "{\"ok\":1,\"open\":%d,\"lens\":%d,\"snap_rc\":%d,\"path\":\"%s\"}",
                 mopen, mlens, rc, pathout);
        ic_web_respond(c, 200, "application/json", sbody);
        return;
    }

    /* DELETE /api/cameras?num=xxx : 删除门口机(门禁) */
    if (strcmp(method, "DELETE") == 0 && strncmp(path, "/api/cameras", 12) == 0) {
        char * q = strstr(path, "num=");
        if (q) {
            q += 4; char num[IC_CAM_NUM_LEN]; int n = 0;
            while (*q && *q != ' ' && *q != '&' && n < (int)sizeof(num) - 1) num[n++] = *q++;
            num[n] = 0;
            ic_cfg_cam_del(num);
        } else {
            /* 兼容旧 entity_id= */
            q = strstr(path, "entity_id=");
            if (q) {
                q += 10; char num[IC_CAM_NUM_LEN]; int n = 0;
                while (*q && *q != ' ' && *q != '&' && n < (int)sizeof(num) - 1) num[n++] = *q++;
                num[n] = 0;
                ic_cfg_cam_del(num);
            }
        }
        ic_web_respond(c, 200, "application/json", "{\"ok\":1}");
        return;
    }

    /* POST /api/ha/control: 控制任意实体。{"entity_id":"x","service":"turn_on",["data":{...}]} */
    if (strcmp(method, "POST") == 0 && strncmp(path, "/api/ha/control", 15) == 0) {
        char * body = strstr(req, "\r\n\r\n");
        if (!body) { ic_web_respond(c, 400, "text/plain", "no body"); return; }
        body += 4;
        char eid[160], svc[32];
        jget_str(body, "entity_id", eid, sizeof(eid));
        jget_str(body, "service", svc, sizeof(svc));
        if (!eid[0] || !svc[0]) { ic_web_respond(c, 400, "text/plain", "bad"); return; }
        /* 可选 data:{...} 原样透传(非空则交给引擎拼 body) */
        char * dp = strstr(body, "\"data\":");
        char data[256] = {0};
        if (dp) {
            char * s = dp + 7; while (*s && *s == ' ') s++;
            if (*s == '{') {
                int n = 0, br = 1; s++;
                while (*s && n < (int)sizeof(data) - 1) {
                    if (*s == '{') br++; else if (*s == '}') br--;
                    if (br == 0) break;
                    data[n++] = *s++;
                }
                data[n] = 0;
            }
        }
        int ok = ic_entity_control(eid, svc, data[0] ? data : NULL);
        ic_web_respond(c, 200, "application/json", ok ? "{\"ok\":1}" : "{\"ok\":0}");
        return;
    }

    /* POST /api/touch: 远程触摸注入(Web 投屏点击/拖动)。
 * body {"x":0..1023,"y":0..599,"down":0|1} */
    if (strcmp(method, "POST") == 0 && strncmp(path, "/api/touch", 10) == 0) {
        char * body = strstr(req, "\r\n\r\n");
        if (body) {
            body += 4;
            int x = jget_int(body, "x", -1);
            int y = jget_int(body, "y", -1);
            int down = jget_int(body, "down", -1);
            if (x >= 0 && y >= 0 && down >= 0) {
                if (ic_indev_inject(x, y, down) == 0) {
                    ic_web_respond(c, 200, "application/json", "{\"ok\":1}");
                    return;
                }
                ic_web_respond(c, 429, "application/json", "{\"ok\":0,\"err\":\"queue full\"}");
                return;
            }
        }
        ic_web_respond(c, 400, "application/json", "{\"ok\":0,\"err\":\"bad\"}");
        return;
    }

    ic_web_respond(c, 404, "text/plain", "not found");
}

/* 请求读取:单次 recv 只保证到"首段"(TCP 分片=头+部分 body)。
 * 旧代码固定 2048 recv → 大 POST(如 /api/home_layout 的完整布局 JSON)被截断:
 *   轻则没读到 "screens" 误判 bad layout,重则半截 JSON 落盘 → 渲染空白/崩。
 * 这里按 Content-Length 循环读满(SO_RCVTIMEO 3s 兜底,防空闲连接拖死线程)。
 * (IC_WEB_REQ_MAX / IC_WEB_MAX_BODY 定义在文件头,全文件共用。) */

/* 头部名等值(大小写不敏感) */
static int ic_web_hdr_key(const char * line, size_t n, const char * key)
{
    size_t kl = strlen(key);
    if (n != kl) return 0;
    for (size_t i = 0; i < kl; i++) {
        char a = line[i], b = key[i];
        if (a >= 'A' && a <= 'Z') a = (char)(a + 32);
        if (b >= 'A' && b <= 'Z') b = (char)(b + 32);
        if (a != b) return 0;
    }
    return 1;
}

/* 从头段(到 \r\n\r\n 为止)取 Content-Length;缺失返回 -1。 */
static long ic_web_content_length(const char * req, const char * hdr_end)
{
    const char * hl = req;
    while (hl < hdr_end) {
        const char * le = strstr(hl, "\r\n");
        if (!le || le > hdr_end) break;
        const char * colon = memchr(hl, ':', (size_t)(le - hl));
        if (colon && ic_web_hdr_key(hl, (size_t)(colon - hl), "Content-Length"))
            return strtol(colon + 1, NULL, 10);
        hl = le + 2;
    }
    return -1;
}

/* 读完整个请求(头+body)到 buf(上限 cap-1),NUL 结尾。 */
static void ic_web_read_req(int c, char * buf, size_t cap)
{
    int n = recv(c, buf, (int)cap - 1, 0);
    if (n <= 0) { if (n == 0) buf[0] = '\0'; return; }
    buf[n] = '\0';
    const char * hd = strstr(buf, "\r\n\r\n");
    if (!hd) return;                          /* 无 body:按已收内容路由 */
    long clen = ic_web_content_length(buf, hd);
    if (clen <= 0 || clen >= (long)cap) return;
    const char * body = hd + 4;
    size_t have = (size_t)((buf + n) - body); /* 已在缓冲里的 body 字节数 */
    while (have < (size_t)clen && n < (int)cap - 1) {
        int r = recv(c, buf + n, (int)cap - 1 - n, 0);
        if (r <= 0) break;
        n += r; have += r;
        buf[n] = '\0';
    }
}

/* ============ 连接处理:并发 + 轻/重分级(2026-09-26 治"web 卡死") ============
 * 背景(真机实证,有 supervisor 探针记录):门禁监控一开,web 会整站卡住 ~200s 才自己
 * 恢复,而那时 MemFree 还有 14MB ⇒ **与内存无关**,是某个请求路径把"唯一的"web 线程
 * 占死(single-thread accept 循环 = 一个请求卡住,整站连 /api/version 都不应答)。
 * 治法:每个连接交给独立线程处理,并且
 *   · 轻端点(/api/version|mem|monitor(GET)|stat、静态文件)= 完全并发 —— 保证
 *     "无论哪个重请求卡住,页面与诊断接口都还活着"(用户看到的是预览转圈,而不是整站打不开);
 *   · 重端点(碰共享状态/慢 I/O 的:frame/snap/touch/sdp/monitor(POST)/exec/实体/卡片…)
 *     = 用一把互斥**串行化**彼此 —— 它们大多读写同一批静态缓冲(s_prev/s_rgba/body[…])
 *     与硬件(VENC/触摸注入),并发跑会互相写坏;串行化后既没有数据竞争,也仍然
 *     不会被轻端点拖累。
 * 并发上限 6(2026-09-29 从 3 上调):每个处理线程 malloc 52KB 请求缓冲(不占线程栈),
 * 6 路最坏 ~312KB,对 MemFree 常态 >10MB 可接受;浏览器一开页面就是 ~6 路并发请求,
 * 3 太小会把"刷新页面"撞成 503。槽满时 accept 线程只回 503,绝不内联处理(见下方)。 */
#define IC_WEB_MAX_CONN 6

/* s_heavy_mx 已前移到 ic_mjstream_thread 之前(补帧要持它串行),见上方。 */
static volatile int s_conn_busy = 0;

/* 轻端点:只读、无共享静态缓冲、无慢 I/O —— 可以随便并发 */
static int web_is_light(const char * path)
{
    if (strncmp(path, "/api/version", 12) == 0) return 1;
    if (strncmp(path, "/api/mem",     8) == 0) return 1;
    if (strncmp(path, "/api/stat",    9) == 0) return 1;
    if (strncmp(path, "/api/flight", 11) == 0) return 1;
    if (strncmp(path, "/api/update/status", 18) == 0) return 1;   /* OTA 进度轮询(轻) */
    /* 注:/api/monitor 的 POST 会动会话(重),GET 只是拼一行文本 —— 为保守起见
     * 整个 /api/monitor 都当重端点(诊断用 GET 也能忍受排队)。 */
    if (strncmp(path, "/api/", 5) != 0) return 1;      /* 静态文件/首页 */
    return 0;
}

static void * ic_web_conn_thread(void * a)
{
    int c = (int)(long)a;
    char method[8] = {0}, path[160] = {0};
    char * req = (char *)malloc(IC_WEB_REQ_MAX);
    struct timeval t0;
    gettimeofday(&t0, NULL);
    if (!req) { close(c); if (s_conn_busy > 0) s_conn_busy--; return NULL; }

    ic_web_read_req(c, req, IC_WEB_REQ_MAX);
    sscanf(req, "%7s %159s", method, path);
    int light = web_is_light(path);
    if (!light) {
        /* 重端点串行化。★但要**带超时**拿锁:真机实测某个重请求一旦卡住,它会一直
         * 攥着这把锁(线程不返回),后面所有重请求(投屏/抓拍/会话)就永久排队 ——
         * 用户看到的就是"预览和抓拍永远打不开"。这里等 3s 拿不到就明确回 503,
         * 让前端知道"设备忙"而不是干等到超时;轻端点(页面/诊断)始终不受影响。 */
        struct timespec dl;
        clock_gettime(CLOCK_REALTIME, &dl);
        dl.tv_sec += 3;
        if (pthread_mutex_timedlock(&s_heavy_mx, &dl) != 0) {
            fprintf(stderr, "[web] HEAVY BUSY: %s %s → 503(有重请求卡住)\n", method, path);
            ic_web_respond(c, 503, "text/plain",
                           "busy: another heavy request is stuck; try again later");
            free(req);
            if (c != s_mjstream_fd) close(c);
            if (s_conn_busy > 0) s_conn_busy--;
            return NULL;
        }
    }
    ic_web_route(c, req);
    if (!light) pthread_mutex_unlock(&s_heavy_mx);

    {
        struct timeval t1;
        gettimeofday(&t1, NULL);
        long ms = (t1.tv_sec - t0.tv_sec) * 1000 + (t1.tv_usec - t0.tv_usec) / 1000;
        fprintf(stderr, "[web] route done %s %s %ldms%s\n", method, path, ms,
                light ? "" : "(重)");
        /* 慢请求同时直写 /dev/console:printk 被压到 1 时,串口只剩这条路
         * (整站卡死时 web/telnet 都读不到,串口抓包是唯一的事后证据)。 */
        if (ms > 3000) {
            char m[160];
            int n = snprintf(m, sizeof m, "[web] SLOW %s %s %ldms\n", method, path, ms);
            int fd = open("/dev/console", O_WRONLY | O_NONBLOCK);
            if (fd >= 0) { ssize_t w = write(fd, m, (size_t)n); (void)w; close(fd); }
        }
    }
    free(req);
    /* MJPEG 长连接的 fd 已交给推流线程(由它 close),这里绝不能重复 close */
    if (c != s_mjstream_fd) close(c);
    if (s_conn_busy > 0) s_conn_busy--;
    return NULL;
}

/* ---- 监听线程 ---- */
extern void ic_fault_thread_setup(void);   /* main.c:给本线程的 SIGSEGV 处理器准备独立栈 */
static void * ic_web_thread(void * arg)
{
    ic_fault_thread_setup();
    (void)arg;
    int srv = socket(AF_INET, SOCK_STREAM, 0);
    if (srv < 0) return NULL;
    int one = 1; setsockopt(srv, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    struct sockaddr_in a; memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_ANY);
    a.sin_port = htons(IC_WEB_PORT);
    if (bind(srv, (struct sockaddr *)&a, sizeof(a)) < 0 || listen(srv, 16) < 0) {
        /* 单实例守卫已保证 flock 只放行一个实例;走到这里说明仍有别的实例占着
         * 8080(兜底):不要当哑机继续跑,整个进程退出,别抢硬件资源。 */
        printf("[web] BIND/LISTEN FAIL errno=%d -> dup instance, exit\n", errno);
        close(srv); _exit(2);
    }
    printf("[web] LISTEN fd=%d :%d\n", srv, IC_WEB_PORT);   /* DIAG */

    int nacc = 0;
    for (;;) {
        int c = accept(srv, NULL, NULL);
        if (c < 0) {
            if ((++nacc % 50) == 1) printf("[web] accept<0 n=%d errno=%d\n", nacc, errno);
            continue;
        }
        fprintf(stderr, "[web] accept n=%d c=%d\n", ++nacc, c);   /* DIAG: 每个连接 */
        /* 单个空闲连接不得拖死整个单线程 accept 循环:给收包加超时。
         * 否则浏览器/curl 开一个连接不发数据，recv 永久阻塞 → 后续
         * 所有 /api 请求都在内核队列里排队，HTTP 000 / 超时。 */
        struct timeval rto; rto.tv_sec = 3; rto.tv_usec = 0;
        setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, &rto, sizeof(rto));
        /* 同一理由:对端不读时不得让 send 永久阻塞(单线程 = 整站卡死)。
         * 与 send_all 的 8s 总时限配合:5s 发送超时 + 放弃 ⇒ 连接很快被 close。 */
        struct timeval sto; sto.tv_sec = 5; sto.tv_usec = 0;
        setsockopt(c, SOL_SOCKET, SO_SNDTIMEO, &sto, sizeof(sto));
        /* ★交给独立线程处理(见 ic_web_conn_thread 注释:一个卡住的请求不得拖垮整站)。
         * 并发上限内直接起线程。 */
        if (s_conn_busy < IC_WEB_MAX_CONN) {
            pthread_t t;
            s_conn_busy++;
            if (pthread_create(&t, NULL, ic_web_conn_thread, (void *)(long)c) == 0) {
                pthread_detach(t);
                continue;                      /* fd 所有权已交给处理线程 */
            }
            s_conn_busy--;
        }
        /* 槽位满/起线程失败:立刻 503 拒绝,绝不在 accept 线程里内联处理 ——
         * 内联的请求一旦卡住(慢命令/锁),accept 循环停摆 = 整站无应答
         * (2026-09-29 事故里"进程活、web 死"的放大器)。503 快速失败让前端重试;
         * supervisor 探针把"有 HTTP 响应"当活,503 不会触发误重启。 */
        ic_web_respond(c, 503, "application/json",
                       "{\"code\":-1,\"busy\":1,\"note\":\"conn slots full\"}");
        close(c);
    }
    close(srv);
    printf("[web] THREAD EXIT\n");   /* DIAG */
    return NULL;
}

void ic_web_start(void)
{
    ic_web_arm_sigpipe();              /* 客户端断连不得 SIGPIPE 杀进程 */
    static ak_pthread_t tid;
    if (0 == ak_thread_create(&tid, ic_web_thread, NULL,
                              ANYKA_THREAD_NORMAL_STACK_SIZE, ANYKA_THREAD_PRIO_LOW))
        ak_thread_detach(tid);
}