#include "vo.h"
#include "include/ak_mem.h"    /* ak_mem_dma_vaddr2paddr */

struct ak_vo_layer_out anyka_gui_info = {0 , 0 , NULL};

//操控Anyka有关LCD屏幕接口，初始化相关内容，最后在LCD屏幕中创建一个GUI图层，用于用户绘画
void anyka_vo_init()
{
	int r = ak_tde_open();
    if(r != 0)
    {
        anyka_perror("[ ak_tde_open call failed ]" , r);
        goto ANYKA_VO_INIT_FAILED_CLOSE_TDE;
    }

	static struct ak_vo_param param;
    param.width = ANYKA_LCD_W;
    param.height = ANYKA_LCD_H;
    param.format = GP_FORMAT_RGB888;
    param.rotate = AK_GP_ROTATE_NONE; 
    param.init_mode = AK_VO_INIT_WHIHE;
    r = ak_vo_open(&param, DEV_NUM);
    if(r != 0)
    {
	    anyka_perror("[ ak_vo_open call failed ]" , r);
        goto ANYKA_VO_INIT_FAILED_CLOSE_VO;
    }

	static struct ak_vo_layer_in gui_layer;
    gui_layer.create_layer.height = ANYKA_LCD_H;
    gui_layer.create_layer.width  = ANYKA_LCD_W;
    gui_layer.create_layer.left  = 0;
    gui_layer.create_layer.top   = 0;
    gui_layer.format             = GP_FORMAT_RGB888;
    gui_layer.layer_opt = GP_OPT_NONE;
    
    r = ak_vo_create_gui_layer(&gui_layer, AK_VO_LAYER_GUI_1, &anyka_gui_info);
    if(r != 0)
    {
	    anyka_perror("[ ak_vo_create_gui_layer call failed ]" , r);
        goto ANYKA_VO_INIT_FAILED_DESTROY_GUI_LAYER;
    }

	r = ak_vo_set_fbuffer_mode(AK_VO_BUFF_SINGLE);
    if(r != 0)
    {
	    anyka_perror("[ ak_vo_set_fbuffer_mode call failed ]" , r);
        goto ANYKA_VO_INIT_FAILED_DESTROY_GUI_LAYER;
    }

    return;

ANYKA_VO_INIT_FAILED_DESTROY_GUI_LAYER:
    ak_vo_destroy_layer(AK_VO_LAYER_GUI_1);
ANYKA_VO_INIT_FAILED_CLOSE_VO:
    ak_vo_close(DEV_NUM);
ANYKA_VO_INIT_FAILED_CLOSE_TDE:
    ak_tde_close();
    exit(-1);
}

//打印LCD分辨率
void anyka_vo_print_resolution()
{
    int w , h , fb_w , fb_h;
	int r = ak_vo_get_resolution(&w , &h , &fb_w , &fb_h);
    if(0 != r)
	    anyka_perror("[ ak_vo_get_resolution call failed ]" , r);
    else
	    printf("[########]anyka vo res is (w , h , fb_w , fb_h) : (%d , %d , %d , %d)\n" , w , h , fb_w , fb_h);
}
/* ============================================================================
 * 硬件视频层(VO VIDEO layer)。逐字对齐 SDK 样例 ak_vdec_sample.c:
 *   ak_vo_create_video_layer(&layer_in, AK_VO_LAYER_VIDEO_1) 建层(位置尺寸=我们的视频窗);
 *   每帧:填 ak_vo_obj(format=YUV420SP, cmd=GP_OPT_SCALE, vo_layer=源pitch/clip/dma_addr,
 *         dst_layer=目标矩形) → ak_vo_add_obj → ak_vo_refresh_screen(VIDEO_GROUP)。
 * 这样 YUV→屏、以及缩放到目标矩形都由 **VO 硬件**完成,省掉软件转色与 LVGL 大图合成。
 * 只需一次 vaddr→paddr(样例同款),不必自己处理 cache 一致性。
 * ========================================================================== */
static int s_vlay_on = 0;

int anyka_vo_video_layer_create(int w, int h, int left, int top)
{
    if (s_vlay_on) return 0;
    static struct ak_vo_layer_in vl;                 /* static:VO 可能持有指针 */
    memset(&vl, 0, sizeof(vl));
    vl.create_layer.width  = w;
    vl.create_layer.height = h;
    vl.create_layer.left   = left;
    vl.create_layer.top    = top;
    vl.format              = GP_FORMAT_RGB888;       /* 层格式(仅支持 rgb) */
    vl.layer_opt           = GP_OPT_NONE;
    int r = ak_vo_create_video_layer(&vl, AK_VO_LAYER_VIDEO_1);
    if (r != 0) { anyka_perror("[ ak_vo_create_video_layer failed ]", r); return -1; }
    ak_vo_refresh_screen(AK_VO_REFRESH_VIDEO_GROUP);
    s_vlay_on = 1;
    printf("[vo] 视频层已建 (%d,%d) %dx%d\n", left, top, w, h);
    return 0;
}

int anyka_vo_video_layer_destroy(void)
{
    if (!s_vlay_on) return 0;
    ak_vo_destroy_layer(AK_VO_LAYER_VIDEO_1);
    ak_vo_refresh_screen(AK_VO_REFRESH_VIDEO_GROUP);
    s_vlay_on = 0;
    printf("[vo] 视频层已销毁\n");
    return 0;
}

int anyka_vo_put_yuv(void * yuv, int pitch_w, int pitch_h, int w, int h,
                     int left, int top, int dst_w, int dst_h)
{
    if (!s_vlay_on || !yuv) return -1;
    struct ak_vo_obj obj;
    memset(&obj, 0, sizeof(obj));
    obj.format = GP_FORMAT_YUV420SP;             /* 解码器输出格式 */
    obj.cmd    = GP_OPT_SCALE;                   /* ★ 让 VO 硬件缩放到 dst_layer */
    obj.vo_layer.width  = pitch_w;               /* 源 buffer 真实宽高(带 pitch) */
    obj.vo_layer.height = pitch_h;
    obj.vo_layer.clip_pos.left   = 0;
    obj.vo_layer.clip_pos.top    = 0;
    obj.vo_layer.clip_pos.width  = w;            /* 有效区 */
    obj.vo_layer.clip_pos.height = h;
    ak_mem_dma_vaddr2paddr(yuv, &obj.vo_layer.dma_addr);   /* 唯一需要的虚拟→物理 */
    obj.dst_layer.left   = left;
    obj.dst_layer.top    = top;
    obj.dst_layer.width  = dst_w;
    obj.dst_layer.height = dst_h;
    int r = ak_vo_add_obj(&obj, AK_VO_LAYER_VIDEO_1);
    if (r != 0) return -2;
    ak_vo_refresh_screen(AK_VO_REFRESH_VIDEO_GROUP);
    return 0;
}

/* ============================================================================
 * YUV 硬件转换直接写进 **GUI 层** —— 监控视频上屏的正式通路
 *
 * 为什么是这条(2026-09-25 真机探针 11 实证):
 *   把 YUV420SP 源按 obj.format 交给 ak_vo_add_obj、目标矩形落在 GUI 层内,VO 会对
 *   搬运过程做 **YUV→RGB888 转换 + 缩放**,结果直接写进任何 LVGL 也用的那块图层缓冲
 *   (anyka_gui_info.vir_addr)。于是:
 *     · 不需要 GUI 透明(不必和 colorkey/alpha/层序打交道,视频层都不用建);
 *     · 不需要我们软件做 YUV→ARGB,也不需要软件缩放(本机实测该步曾占 300-600ms/帧);
 *     · 判据就在 GUI 层缓冲里 ⇒ /api/snap 可远程验证(不用人眼看屏)。
 *   实测图案校验:Y=128/U=90/V=160 → RGB≈(181,119,53),与 BT.601 理论值一致 ⇒ 转换正确。
 *
 * 源必须是 DMA 内存(硬件按物理地址读):解码器出的帧本身就是 DMA 帧 ✓;
 * 自己造的测试图先用 ak_mem_dma_alloc 拿(见 anyka_vo_probe_yuv_to_gui)。
 * ========================================================================== */
int anyka_vo_put_yuv_to_gui(void * yuv, int pitch_w, int pitch_h, int w, int h,
                            int left, int top, int dst_w, int dst_h)
{
    if (!yuv) return -1;
    struct ak_vo_obj obj;
    memset(&obj, 0, sizeof(obj));
    obj.format = GP_FORMAT_YUV420SP;
    obj.cmd    = GP_OPT_SCALE;                   /* 硬件缩放 + 格式转换 */
    obj.vo_layer.width  = pitch_w;
    obj.vo_layer.height = pitch_h;
    obj.vo_layer.clip_pos.left   = 0;
    obj.vo_layer.clip_pos.top    = 0;
    obj.vo_layer.clip_pos.width  = w;
    obj.vo_layer.clip_pos.height = h;
    ak_mem_dma_vaddr2paddr(yuv, &obj.vo_layer.dma_addr);
    obj.dst_layer.left   = left;
    obj.dst_layer.top    = top;
    obj.dst_layer.width  = dst_w;
    obj.dst_layer.height = dst_h;
    int r = ak_vo_add_obj(&obj, AK_VO_LAYER_GUI_1);
    if (r != 0) return -2;
    ak_vo_refresh_screen(AK_VO_REFRESH_GUI_GROUP);
    return 0;
}

/* ============================================================================
 * 探针(任务3 (b)):YUV 直接硬转进 **GUI 层**(自建图案缓冲,不依赖门禁/会话)
 *
 * 与 anyka_vo_put_yuv 的区别 = 目标层从 VIDEO_1 换成 GUI_1;与上面的正式通路
 * 共用实现,这里只负责造一块可辨识的 DMA 图案:Y 左半灰/右上亮/右下暗、UV 偏蓝
 * (实际转出来偏棕黄,BT.601 正确)。判据看 /api/snap。
 * ========================================================================== */
int anyka_vo_probe_yuv_to_gui(void)
{
    enum { W = 640, H = 480 };
    static unsigned char * buf = NULL;
    if (!buf) {
        unsigned int need = (unsigned int)(W * H * 3 / 2);
        buf = (unsigned char *)ak_mem_dma_alloc(MODULE_ID_APP, need);
        if (!buf) { printf("[vo] probe: DMA 分配失败(%u B)\n", need); return -1; }
        unsigned char * yp = buf;
        unsigned char * uv = buf + W * H;
        for (int y = 0; y < H; y++) {
            for (int x = 0; x < W; x++)
                yp[y * W + x] = (unsigned char)(x < W / 2 ? 128 : (y < H / 2 ? 200 : 60));
        }
        for (int i = 0; i < W * H / 4; i++) { uv[i * 2] = 90; uv[i * 2 + 1] = 160; }
        printf("[vo] probe: 图案缓冲已建 vaddr=%p (%u B)\n", buf, need);
    }
    int r = anyka_vo_put_yuv_to_gui(buf, W, H, W, H, 196, 90, 640, 440);
    printf("[vo] probe yuv→GUI: put r=%d\n", r);
    return r;
}

/* ============================================================================
 * colorkey 路线(任务3 (a)):VO 的合成顺序是 BG → VIDEO → GUI,而我们的 GUI 层是全屏
 * 不透明 → 视频层被盖住。办法=给 **GUI 层**开 colorkey(GP_OPT_COLORKEY +
 * ak_gp_colorkey{min=max=键色, COLOR_DELETE}),让"键色像素"被判为透明;
 * 监控页那块就画成键色 → 硬件把那块透出来 → 视频层可见。
 * 代价:键色**全层生效**(UI 别处不能用该色);键色取品红 0xFF00FF(现有配色里没有)。
 * ========================================================================== */
#define ANYKA_CK_RGB   0x00FF00FFu    /* 品红 */

int anyka_vo_gui_layer_recreate(int key_on)
{
    ak_vo_destroy_layer(AK_VO_LAYER_GUI_1);
    static struct ak_vo_layer_in gui;
    memset(&gui, 0, sizeof(gui));
    gui.create_layer.width  = ANYKA_LCD_W;
    gui.create_layer.height = ANYKA_LCD_H;
    gui.create_layer.left   = 0;
    gui.create_layer.top    = 0;
    gui.format              = GP_FORMAT_RGB888;
    if (key_on) {
        gui.layer_opt         = GP_OPT_COLORKEY;
        gui.colorkey.color_min = ANYKA_CK_RGB;
        gui.colorkey.color_max = ANYKA_CK_RGB;
        gui.colorkey.coloract  = COLOR_DELETE;      /* 区间内的颜色删掉(=透明) */
    } else {
        gui.layer_opt  = GP_OPT_NONE;
    }
    int r = ak_vo_create_gui_layer(&gui, AK_VO_LAYER_GUI_1, &anyka_gui_info);
    if (r != 0) { anyka_perror("[ ak_vo_create_gui_layer(recreate) failed ]", r); return -1; }
    ak_vo_refresh_screen(AK_VO_REFRESH_GUI_GROUP);
    printf("[vo] GUI 层已重建 colorkey=%d (vir=%p size=%d)\n",
           key_on, anyka_gui_info.vir_addr, anyka_gui_info.layer_size);
    return 0;
}

int anyka_vo_fill_rect(int left, int top, int w, int h, unsigned int rgb)
{
    struct ak_vo_obj obj;
    memset(&obj, 0, sizeof(obj));
    obj.format     = GP_FORMAT_RGB888;
    obj.cmd        = GP_OPT_FILLRECT;
    obj.color_rect = rgb;
    obj.dst_layer.left = left; obj.dst_layer.top = top;
    obj.dst_layer.width = w;   obj.dst_layer.height = h;
    int r = ak_vo_add_obj(&obj, AK_VO_LAYER_GUI_1);
    if (r != 0) { printf("[vo] fill_rect 失败 r=%d\n", r); return -1; }
    ak_vo_refresh_screen(AK_VO_REFRESH_GUI_GROUP);
    printf("[vo] 已填矩形 (%d,%d) %dx%d 色=0x%08x\n", left, top, w, h, rgb);
    return 0;
}

/* 运行时设置 GUI 层的 colorkey(键色=品红)。与"建层时传 colorkey"不同,这个走
 * ak_vo_set_layer_colorkey —— 实测前者不生效(2026-09-25 品红仍显示为品红),故改用运行时接口。 */
int anyka_vo_gui_layer_set_ck(int on)
{
    struct ak_gp_colorkey ck;
    memset(&ck, 0, sizeof(ck));
    if (on) {
        ck.color_min = ANYKA_CK_RGB;
        ck.color_max = ANYKA_CK_RGB;
        ck.coloract  = COLOR_DELETE;
    } else {
        ck.color_min = 0x00FFFFFFu;   /* 空区间:min>max → 不匹配任何颜色 */
        ck.color_max = 0x00000000u;
        ck.coloract  = COLOR_DELETE;
    }
    int r = ak_vo_set_layer_colorkey(AK_VO_LAYER_GUI_1, ck);
    printf("[vo] GUI 层 colorkey -> %s (r=%d)\n", on ? "开(品红透明)" : "关", r);
    ak_vo_refresh_screen(AK_VO_REFRESH_GUI_GROUP);
    return r;
}

/* 挪 GUI 图层(用于验证图层遮挡关系;移回 (0,0) 恢复)。 */
int anyka_vo_gui_layer_shift(int left, int top)
{
    int r = ak_vo_set_layer_pos(AK_VO_LAYER_GUI_1, left, top);
    printf("[vo] GUI 层位置 -> (%d,%d) r=%d\n", left, top, r);
    ak_vo_refresh_screen(AK_VO_REFRESH_GUI_GROUP);
    return r;
}

/* ============================================================================
 * 探针(任务3 (c)):逐像素 alpha 透明 —— GUI 层改用 ARGB8888
 *
 * 视频层不可能盖在 GUI 层之上(枚举顺序固定 BG→VIDEO→GUI),所以只能让 GUI 层局部透明。
 * 除了 colorkey(键色),第二条路是逐像素 alpha:GUI 层用 ARGB8888,把视频窗那块的
 * alpha 写成 0、其余写 0xFF → 硬件混合时那块露出下层视频层。
 *
 * 本函数不经过 LVGL,直接按 4B/px 写满整层:全屏 "不透明白"(全 0xFF) + 视频窗 "全 0"
 * —— 用"全 FF / 全 00"规避 ARGB 字节序歧义(判据只看"那块是否露出视频层")。
 *
 * 判据在**面板**上;探完用 anyka_vo_gui_layer_recreate(0) 回 RGB888。
 * 注意:层变 4B/px 后,LVGL 那套 3B/px 的 disp_flush 会写错位,所以这只是探针。
 * ========================================================================== */
int anyka_vo_probe_argb_alpha(int left, int top, int w, int h)
{
    ak_vo_destroy_layer(AK_VO_LAYER_GUI_1);
    static struct ak_vo_layer_in gui;
    memset(&gui, 0, sizeof(gui));
    gui.create_layer.width  = ANYKA_LCD_W;
    gui.create_layer.height = ANYKA_LCD_H;
    gui.create_layer.left   = 0;
    gui.create_layer.top    = 0;
    gui.format              = GP_FORMAT_ARGB8888;
    gui.layer_opt           = GP_OPT_NONE;
    int r = ak_vo_create_gui_layer(&gui, AK_VO_LAYER_GUI_1, &anyka_gui_info);
    if (r != 0) { anyka_perror("[ ak_vo_create_gui_layer(ARGB probe) failed ]", r); return -1; }

    unsigned int * px = (unsigned int *)(uintptr_t)anyka_gui_info.vir_addr;
    if (!px) { printf("[vo] probe ARGB: vir_addr 为空\n"); return -2; }
    for (int i = 0; i < ANYKA_LCD_W * ANYKA_LCD_H; i++) px[i] = 0xFFFFFFFFu;
    for (int y = top; y < top + h && y < ANYKA_LCD_H; y++) {
        if (y < 0) continue;
        unsigned int * row = px + (size_t)y * ANYKA_LCD_W;
        for (int x = left; x < left + w && x < ANYKA_LCD_W; x++)
            if (x >= 0) row[x] = 0x00000000u;
    }
    ak_vo_refresh_screen(AK_VO_REFRESH_GUI_GROUP);
    printf("[vo] probe ARGB: 层 vir=%p size=%d 已写(全FF + 窗口(%d,%d) %dx%d 全00)\n",
           anyka_gui_info.vir_addr, anyka_gui_info.layer_size, left, top, w, h);
    return 0;
}
