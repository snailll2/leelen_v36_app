#!/usr/bin/env python3
"""gen_icons.py — 生成顶栏/环境条 7 个图标(20x20, LV_IMG_CF_ALPHA_4BIT)。

取代 gen_icons.js(本机无 node;老版是 16x16 1-bit ASCII art,边缘锯齿 + 形状粗糙、
且在 UI 里恒灰 → 用户"图标不好看、看不清")。这里改成**矢量形状 + 4 倍超采样**
(PIL 在 4x 画,再 LANCZOS 缩到 20x20)→ 4bit alpha 抗锯齿;配色交给 UI 侧
(`img_recolor`,每个状态项一个色)。

用法:
    python3 app/gen_icons.py            # 写 intercom/ic_icons.h + ic_icons.c
    python3 app/gen_icons.py preview    # 只输出 preview_icons.png(4x 放大对照图)
"""
import os
import sys
from PIL import Image, ImageDraw

W = 20          # 输出边长
S = 8           # 超采样倍数


def _px(v):
    """单位坐标(0..20)→ 超采样像素坐标"""
    return v * S


def _box(x1, y1, x2, y2):
    return [_px(x1), _px(y1), _px(x2), _px(y2)]


def stroke(d, xy, width, fill=255):
    d.line([(_px(x), _px(y)) for x, y in xy], fill=fill, width=int(round(width * S)), joint="curve")


# ---- 形状(单位坐标 0..20) ----

def draw_temp(d):
    """温度计:管 + 球泡 + 水银柱"""
    d.rounded_rectangle(_box(7.7, 2.4, 12.3, 13.0), radius=_px(2.3), outline=255, width=int(1.5 * S))
    d.ellipse(_box(5.6, 10.6, 14.4, 19.4), fill=255)
    d.rounded_rectangle(_box(9.2, 7.4, 10.8, 13.4), radius=_px(0.8), fill=255)


def draw_hum(d):
    """湿度:水滴(尖顶 + 圆底)"""
    d.polygon([(_px(10), _px(2.2)), (_px(15.0), _px(10.4)), (_px(5.0), _px(10.4))], fill=255)
    d.ellipse(_box(4.2, 7.6, 15.8, 19.0), fill=255)


def draw_pm25(d):
    """PM2.5:三条波线(霾)"""
    for i, y0 in enumerate((5.4, 10.0, 14.6)):
        pts = []
        for k in range(0, 17):
            x = 2.6 + k * 0.92
            y = y0 + (1.35 if (k % 6) < 3 else -1.35) * (0.55 if i == 1 else 0.75)
            pts.append((x, y))
        stroke(d, pts, 1.5)


def draw_hcho(d):
    """甲醛:锥形瓶(化学物质)"""
    stroke(d, [(8.0, 2.6), (8.0, 7.6), (3.4, 16.6), (16.6, 16.6), (12.0, 7.6), (12.0, 2.6)], 1.5)
    stroke(d, [(7.1, 2.6), (12.9, 2.6)], 1.5)
    d.polygon([(_px(6.6), _px(12.6)), (_px(13.4), _px(12.6)), (_px(15.6), _px(16.0)), (_px(4.4), _px(16.0))], fill=255)


def draw_wifi(d):
    """WiFi:三道弧 + 圆点"""
    for r in (13.2, 9.4, 5.6):
        d.arc([_px(10 - r), _px(17.6 - r), _px(10 + r), _px(17.6 + r)],
              start=207, end=333, fill=255, width=int(1.5 * S))
    d.ellipse(_box(8.6, 15.4, 11.4, 18.2), fill=255)


def draw_plug(d):
    """有线:RJ45 水晶头(带卡扣)"""
    d.rounded_rectangle(_box(4.4, 7.0, 15.6, 15.4), radius=_px(1.6), outline=255, width=int(1.5 * S))
    for x in (7.4, 10.0, 12.6):
        stroke(d, [(x, 9.6), (x, 12.8)], 1.3)
    stroke(d, [(8.2, 2.4), (11.8, 2.4), (11.8, 7.0)], 1.5)


def draw_bell(d):
    """铃声:铃铛(实心钟体 + 底沿 + 舌)"""
    d.pieslice(_box(3.6, 3.0, 16.4, 15.8), start=180, end=360, fill=255)
    d.rectangle(_box(3.6, 9.0, 16.4, 14.4), fill=255)
    d.rounded_rectangle(_box(2.4, 13.4, 17.6, 15.4), radius=_px(0.9), fill=255)
    d.ellipse(_box(8.5, 16.0, 11.5, 19.0), fill=255)


def draw_ha(d):
    """HA 连接:小屋(屋顶 + 墙 + 挖空的门)"""
    d.polygon([_px(1.4), _px(10.0), _px(10.0), _px(2.4), _px(18.6), _px(10.0)], fill=255)
    d.rounded_rectangle(_box(4.0, 9.2, 16.0, 18.4), radius=_px(0.9), fill=255)
    d.rectangle(_box(8.6, 12.6, 11.4, 18.4), fill=0)


ICONS = [
    ("bell", draw_bell), ("wifi", draw_wifi), ("plug", draw_plug),
    ("ha", draw_ha),
    ("temp", draw_temp), ("hum", draw_hum), ("pm25", draw_pm25), ("hcho", draw_hcho),
]


def render(fn):
    im = Image.new("L", (W * S, W * S), 0)
    fn(ImageDraw.Draw(im))
    return im.resize((W, W), Image.LANCZOS)


def to_4bit(im):
    """20x20 灰度 → LVGL ALPHA_4BIT 字节流(每字节 2 像素,高半字节=左像素)"""
    px = im.load()
    out = []
    for y in range(W):
        for x in range(0, W, 2):
            hi = round(px[x, y] * 15 / 255)
            lo = round(px[x + 1, y] * 15 / 255)
            out.append(((hi & 0xF) << 4) | (lo & 0xF))
    return out


def main():
    out_dir = os.path.join(os.path.dirname(os.path.abspath(__file__)), "intercom")
    if len(sys.argv) > 1 and sys.argv[1] == "preview":
        sheet = Image.new("L", (W * 6 * len(ICONS), W * 6), 12)
        for i, (nm, fn) in enumerate(ICONS):
            sheet.paste(render(fn).resize((W * 6, W * 6), Image.NEAREST), (i * W * 6, 0))
        sheet.save("/tmp/preview_icons.png")
        print("wrote /tmp/preview_icons.png :", " ".join(n for n, _ in ICONS))
        return

    H = ["/* ic_icons.h — 顶栏/环境条图标(20x20, LV_IMG_CF_ALPHA_4BIT, 抗锯齿)",
         " * 由 gen_icons.py 自动生成,勿手改(老 gen_icons.js 是 16x16 1-bit 版,已弃用) */",
         "#ifndef IC_ICONS_H", "#define IC_ICONS_H", "",
         '#include "../lvgl/src/lvgl.h"', ""]
    C = ["/* ic_icons.c — 顶栏/环境条图标(20x20, LV_IMG_CF_ALPHA_4BIT, 抗锯齿)",
         " * 由 gen_icons.py 自动生成,勿手改 */",
         '#include "ic_icons.h"', ""]
    for nm, fn in ICONS:
        bits = to_4bit(render(fn))
        H.append("extern const lv_img_dsc_t ic_icon_%s;" % nm)
        C.append("static const uint8_t ic_icon_%s_bits[%d] = {" % (nm, len(bits)))
        for i in range(0, len(bits), 10):
            C.append("    " + ", ".join("0x%02X" % b for b in bits[i:i + 10]) + ",")
        C.append("};")
        C.append("const lv_img_dsc_t ic_icon_%s = {" % nm)
        C.append("  .header.always_zero = 0,")
        C.append("  .header.w = %d," % W)
        C.append("  .header.h = %d," % W)
        C.append("  .header.cf = LV_IMG_CF_ALPHA_4BIT,")
        C.append("  .data_size = %d," % len(bits))
        C.append("  .data = ic_icon_%s_bits," % nm)
        C.append("};")
        C.append("")
    H += ["#endif /* IC_ICONS_H */", ""]
    with open(os.path.join(out_dir, "ic_icons.h"), "w") as f:
        f.write("\n".join(H))
    with open(os.path.join(out_dir, "ic_icons.c"), "w") as f:
        f.write("\n".join(C))
    print("已生成 intercom/ic_icons.h + ic_icons.c (%dx%d, ALPHA_4BIT)" % (W, W))


if __name__ == "__main__":
    main()