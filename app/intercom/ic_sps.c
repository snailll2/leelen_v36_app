/*
 * ic_sps.c - H.264 SPS 尺寸解析 + JPEG SOF 尺寸解析
 *
 * SPS 解析按 H.264 规范 7.3.2.1.1:去掉防竞争字节(0x00 0x00 0x03)后,用指数哥伦布
 * 码依次取字段,直到 pic_width_in_mbs_minus1 / pic_height_in_map_units_minus1 与
 * frame_cropping 四个偏移,再按 16 宏块 + 裁剪公式还原宽高(4:2:0)。
 * 只依赖宽高,不碰 VUI/HRD,足够给解码器当尺寸提示。
 */
#include "ic_sps.h"

#include <string.h>
#include <stdlib.h>

/* ---------------------------------------------------------------- 位读取 */

typedef struct {
    unsigned char * buf;      /* 去掉防竞争字节后的数据(调用方分配) */
    int             len;
    int             pos;      /* 位偏移 */
} bits_t;

/* 把 RBSP(去防竞争)拷到 out,返回长度 */
static int rbsp_unpack(const unsigned char * in, int len, unsigned char * out, int cap)
{
    int n = 0;
    for (int i = 0; i < len && n < cap; i++) {
        if (i + 2 < len && in[i] == 0 && in[i + 1] == 0 && in[i + 2] == 3) {
            out[n++] = 0; out[n++] = 0;
            i += 2;                       /* 跳过 0x03 */
        } else {
            out[n++] = in[i];
        }
    }
    return n;
}

static int bits_left(const bits_t * b) { return b->len * 8 - b->pos; }

static unsigned int bits_get(bits_t * b, int n)
{
    unsigned int v = 0;
    for (int i = 0; i < n; i++) {
        int byte = b->pos >> 3;
        int bit  = 7 - (b->pos & 7);
        int s = (byte < b->len) ? ((b->buf[byte] >> bit) & 1) : 0;
        v = (v << 1) | (unsigned int)s;
        b->pos++;
    }
    return v;
}

/* 无符号指数哥伦布 */
static unsigned int bits_ue(bits_t * b)
{
    int zeros = 0;
    while (bits_left(b) > 0 && bits_get(b, 1) == 0) {
        zeros++;
        if (zeros > 31) return 0;
    }
    if (zeros == 0) return 0;
    unsigned int v = bits_get(b, zeros);
    return (1u << zeros) - 1u + v;
}

/* 有符号指数哥伦布 */
static int bits_se(bits_t * b)
{
    unsigned int u = bits_ue(b);
    unsigned int k = (u + 1) / 2;
    return (u & 1) ? (int)k : -(int)k;
}

/* 跳过 scaling list(8 个 4x4 或 12 个 8x8) */
static void skip_scaling_list(bits_t * b, int size)
{
    int last = 8, next = 8;
    for (int j = 0; j < size; j++) {
        if (next != 0) {
            int delta = bits_se(b);
            next = (last + delta + 256) % 256;
        }
        last = (next == 0) ? last : next;
    }
}

/* ---------------------------------------------------------------- SPS 尺寸 */

int ic_sps_h264_parse(const unsigned char * sps, int len, int * w, int * h)
{
    if (!sps || len < 4 || !w || !h) return -1;

    static unsigned char rbsp[512];        /* SPS 通常 <100B;够用且免 malloc */
    int rl;
    /* 首字节若是 NAL header(type 7 = SPS),跳过 */
    if ((sps[0] & 0x1F) == 7) { sps++; len--; }
    if (len <= 0) return -2;
    if (len > 256) len = 256;
    rl = rbsp_unpack(sps, len, rbsp, sizeof(rbsp));

    bits_t b; b.buf = rbsp; b.len = rl; b.pos = 0;

    unsigned int profile_idc = bits_get(&b, 8);
    bits_get(&b, 8);                        /* constraint flags */
    bits_get(&b, 8);                        /* level_idc */
    bits_ue(&b);                            /* seq_parameter_set_id */

    int chroma_format_idc = 1;
    int separate_colour_plane_flag = 0;
    if (profile_idc == 100 || profile_idc == 110 || profile_idc == 122 ||
        profile_idc == 244 || profile_idc == 44  || profile_idc == 83  ||
        profile_idc == 86  || profile_idc == 118 || profile_idc == 128 ||
        profile_idc == 138 || profile_idc == 139 || profile_idc == 134 || profile_idc == 135) {
        chroma_format_idc = (int)bits_ue(&b);
        if (chroma_format_idc == 3) separate_colour_plane_flag = (int)bits_get(&b, 1);
        bits_ue(&b);                        /* bit_depth_luma_minus8 */
        bits_ue(&b);                        /* bit_depth_chroma_minus8 */
        bits_get(&b, 1);                    /* qpprime_y_zero_transform_bypass_flag */
        if (bits_get(&b, 1)) {              /* seq_scaling_matrix_present_flag */
            int n = (chroma_format_idc != 3) ? 8 : 12;
            for (int i = 0; i < n; i++) {
                if (bits_get(&b, 1))
                    skip_scaling_list(&b, (i < 6) ? 16 : 64);
            }
        }
    }

    bits_ue(&b);                            /* log2_max_frame_num_minus4 */
    unsigned int poc_type = bits_ue(&b);
    if (poc_type == 0) {
        bits_ue(&b);                        /* log2_max_pic_order_cnt_lsb_minus4 */
    } else if (poc_type == 1) {
        bits_get(&b, 1);                    /* delta_pic_order_always_zero_flag */
        bits_se(&b);                        /* offset_for_non_ref_pic */
        bits_se(&b);                        /* offset_for_top_to_bottom_field */
        unsigned int n = bits_ue(&b);
        if (n > 255) return -3;
        for (unsigned int i = 0; i < n; i++) bits_se(&b);
    }

    bits_ue(&b);                            /* max_num_ref_frames */
    bits_get(&b, 1);                        /* gaps_in_frame_num_value_allowed_flag */

    unsigned int w_mbs = bits_ue(&b) + 1;
    unsigned int h_mu  = bits_ue(&b) + 1;
    unsigned int frame_mbs_only = bits_get(&b, 1);
    if (!frame_mbs_only) bits_get(&b, 1);   /* mb_adaptive_frame_field_flag */
    bits_get(&b, 1);                        /* direct_8x8_inference_flag */

    int crop_l = 0, crop_r = 0, crop_t = 0, crop_b = 0;
    if (bits_get(&b, 1)) {                  /* frame_cropping_flag */
        crop_l = (int)bits_ue(&b);
        crop_r = (int)bits_ue(&b);
        crop_t = (int)bits_ue(&b);
        crop_b = (int)bits_ue(&b);
    }

    int sub_w = (chroma_format_idc == 1 || chroma_format_idc == 2) ? 2 : 1;
    int sub_h = (chroma_format_idc == 1) ? 2 : 1;
    if (separate_colour_plane_flag) chroma_format_idc = 0;
    if (chroma_format_idc == 0) { sub_w = 1; sub_h = 1; }

    int width  = (int)(w_mbs * 16) - (crop_l + crop_r) * sub_w;
    int height = (int)((2 - (int)frame_mbs_only) * h_mu * 16)
               - (crop_t + crop_b) * sub_h * (2 - (int)frame_mbs_only);
    if (width <= 0 || height <= 0 || width > 8192 || height > 8192) return -4;

    *w = width;
    *h = height;
    return 0;
}

int ic_sps_h264_scan(const unsigned char * buf, int len, int * w, int * h)
{
    if (!buf || len < 8) return -1;
    for (int i = 0; i + 4 < len; i++) {
        int sc = 0;
        if (buf[i] == 0 && buf[i + 1] == 0 && buf[i + 2] == 1) sc = 3;
        else if (i + 5 < len && buf[i] == 0 && buf[i + 1] == 0 && buf[i + 2] == 0 && buf[i + 3] == 1) sc = 4;
        if (!sc) continue;
        const unsigned char * nal = buf + i + sc;
        int nal_len = len - (i + sc);
        if ((nal[0] & 0x1F) != 7) continue;
        /* 到下一个起始码为止 */
        for (int j = 1; j + 3 < nal_len; j++) {
            if (nal[j] == 0 && nal[j + 1] == 0 && (nal[j + 2] == 1 ||
                (j + 4 < nal_len && nal[j + 2] == 0 && nal[j + 3] == 1))) {
                nal_len = j;
                break;
            }
        }
        if (ic_sps_h264_parse(nal, nal_len, w, h) == 0) return 0;
    }
    return -1;
}

/* ---------------------------------------------------------------- JPEG 尺寸 */

int ic_jpeg_size(const unsigned char * jpg, int len, int * w, int * h)
{
    if (!jpg || len < 4 || !w || !h) return -1;
    if (jpg[0] != 0xFF || jpg[1] != 0xD8) return -2;      /* 非 SOI */
    int i = 2;
    while (i + 9 < len) {
        if (jpg[i] != 0xFF) { i++; continue; }
        int m = jpg[i + 1];
        if (m == 0xFF) { i++; continue; }                 /* 填充 */
        if (m == 0xD8 || (m >= 0xD0 && m <= 0xD7)) { i += 2; continue; }
        int seg = (jpg[i + 2] << 8) | jpg[i + 3];
        /* SOF0..SOF3, SOF5..SOF7, SOF9..SOF11, SOF13..SOF15 → 含尺寸 */
        if ((m >= 0xC0 && m <= 0xC3) || (m >= 0xC5 && m <= 0xC7) ||
            (m >= 0xC9 && m <= 0xCB) || (m >= 0xCD && m <= 0xCF)) {
            if (i + 9 >= len) return -3;
            *h = (jpg[i + 5] << 8) | jpg[i + 6];
            *w = (jpg[i + 7] << 8) | jpg[i + 8];
            return (*w > 0 && *h > 0) ? 0 : -4;
        }
        if (m == 0xDA) break;                             /* 进入扫描数据 */
        i += 2 + seg;
    }
    return -5;
}