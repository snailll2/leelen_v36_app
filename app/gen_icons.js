// 已弃用(2026-09-19):本机无 node,生成器已改为 app/gen_icons.py(20x20 抗锯齿
// 4bit;老的 16x16 1-bit ASCII art 边缘锯齿、形状粗糙,顶栏看着"看不清")。
// 本文件仅作历史参考,不要再改它——改图标请改 gen_icons.py 并重跑。
// gen_icons.js — 生成顶栏 7 个 16x16 1-bit 图标(铃铛/无线/有线/温度/湿度/PM2.5/甲醛)
// 每行恰好 16 字符,'#'=不透明;输出 intercom/ic_icons.h + ic_icons.c
// 用法: node gen_icons.js [preview]   (带 preview 只打印 ascii,不写文件)
"use strict";
const fs = require('fs');
const path = require('path');

const bell = [
  ".....######......",  // 钟顶
  "....#......#.....",
  "...##......##....",
  "..##........##...",
  "..##........##...",
  "..##........##...",
  ".#......#.....#.",  // 两侧 1,14;舌 8
  ".#......#.....#.",
  ".#......#.....#.",
  "#......#......#.",  // 外扩
  "#......#......#.",
  ".##############.",  // 底沿
  ".......####......",  // 舌珠
  ".......####......",
  "................",
  "................",
];
const wifi = [
  "................",
  "..############..",  // 外层弧顶
  ".#............#.",
  "#..............#",
  "#....######....#",  // 中层
  "#....######....#",
  "#....######....#",
  "#.....####.....#",
  "#.....####.....#",
  "#......##......#",
  "..##........##..",
  "...##......##...",
  "................",
  ".......##.......",  // 信号点
  "......####......",
  "................",
];
const plug = [
  "................",
  ".#.#.#.#.#.#.#.#",  // 8 针
  ".#.#.#.#.#.#.#.#",
  ".##############.",  // 头身
  ".#............#.",
  ".##############.",
  ".#............#.",
  ".##############.",
  "........####....",  // 卡扣
  ".......##..##...",
  "........####....",
  "................",
  "................",
  "................",
  "................",
  "................",
];
const temp = [
  "......###.......",
  "......###.......",
  "......###.......",
  "......###.......",
  "......###.......",
  "......###.......",
  "......###.......",
  "......###.......",
  "......###.......",
  "....########....",
  "...##########...",
  "..############..",
  "..############..",
  "...##########...",
  "....########....",
  "................",
];
const hum = [
  "................",
  "........##......",
  ".......####.....",
  ".......####.....",
  "......######....",
  "......######....",
  ".....########...",
  ".....########...",
  "....##########..",
  "....##########..",
  "...############.",
  "...############.",
  "...############.",
  "....##########..",
  ".....########...",
  "................",
];
const eye = [
  "................",
  "................",
  "...##########...",
  "..##........##..",
  ".#............#.",
  "#..............#",
  "#....######....#",
  "#...########...#",
  "#....######....#",
  "#..............#",
  ".#............#.",
  "..##........##..",
  "...##########...",
  "................",
  "................",
  "................",
];
const hcho = [
  "................",
  ".......##.......",
  "......####......",
  "......#..#......",
  ".....#....#.....",
  "....#......#....",
  "...#........#...",
  "...#........#...",
  "..#.....#....#..",
  "..#.....#....#..",
  "..#.....#....#..",
  "..#.....#....#..",
  "..#....###..#...",
  "################",
  "................",
  "................",
];

const ICONS = { bell, wifi, plug, temp, hum, eye, hcho };

function rowsToBytes(rows) {
  const out = [];
  for (const raw of rows) {
    /* 行尾多打的点自动剪掉,短行右侧补点;中间不允许缺 */
    let r = raw.length > 16 ? raw.slice(0, 16) : raw;
    if (raw.length > 16 && /[^.]/.test(raw.slice(16))) throw new Error('row too long (non-dot beyond 16): >>>' + raw + '<<<');
    r = r.padEnd(16, '.');
    if (r.length !== 16) throw new Error('bad row len ' + r.length + ' >>>' + raw + '<<<');
    out.push(parseInt(r.slice(0, 8).replace(/\./g, '0').replace(/#/g, '1'), 2));
    out.push(parseInt(r.slice(8, 16).replace(/\./g, '0').replace(/#/g, '1'), 2));
  }
  return out;
}

if (process.argv[2] === 'preview') {
  for (const name of Object.keys(ICONS)) {
    console.log('\n-- ' + name + ' --');
    console.log(ICONS[name].join('\n'));
  }
  process.exit(0);
}

const H = `/* ic_icons.h — 顶栏/环境条图标(16x16, LV_IMG_CF_ALPHA_1BIT,运行时着色) */
/* 由 gen_icons.js 自动生成,勿手改 */
#ifndef IC_ICONS_H
#define IC_ICONS_H
#include "../../lvgl/lvgl.h"

extern const lv_img_dsc_t ic_icon_bell;
extern const lv_img_dsc_t ic_icon_wifi;
extern const lv_img_dsc_t ic_icon_plug;
extern const lv_img_dsc_t ic_icon_temp;
extern const lv_img_dsc_t ic_icon_hum;
extern const lv_img_dsc_t ic_icon_eye;
extern const lv_img_dsc_t ic_icon_hcho;

#endif /* IC_ICONS_H */
`;

let C = `/* ic_icons.c — 顶栏/环境条图标(16x16, LV_IMG_CF_ALPHA_1BIT) */
/* 由 gen_icons.js 自动生成,勿手改 */
#include "ic_icons.h"

`;
const NAMES = { bell: 'bell', wifi: 'wifi', plug: 'plug', temp: 'temp', hum: 'hum', eye: 'eye', hcho: 'hcho' };
for (const key of Object.keys(NAMES)) {
  const nm = NAMES[key];
  const bytes = rowsToBytes(ICONS[key]);
  C += `/* ${nm} (16x16, msb=最左像素): */\nstatic const uint8_t ic_icon_${nm}_bits[${bytes.length}] = {\n    `;
  const lines = [];
  for (let i = 0; i < bytes.length; i += 8) {
    lines.push(bytes.slice(i, i + 8).map(b => '0x' + b.toString(16).padStart(2, '0').toUpperCase()).join(', '));
  }
  C += lines.join(',\n    ') + '\n};\n\n';
  C +=
    `const lv_img_dsc_t ic_icon_${nm} = {\n` +
    `  .header.always_zero = 0,\n  .header.w = 16,\n  .header.h = 16,\n  .header.cf = LV_IMG_CF_ALPHA_1BIT,\n` +
    `  .data_size = ${bytes.length},\n  .data = ic_icon_${nm}_bits,\n};\n\n`;
}

const outDir = path.join(__dirname, 'intercom');
fs.writeFileSync(path.join(outDir, 'ic_icons.h'), H);
fs.writeFileSync(path.join(outDir, 'ic_icons.c'), C);
console.log('已生成 intercom/ic_icons.h + intercom/ic_icons.c');
for (const name of Object.keys(ICONS)) {
  console.log(' -- ' + name + ' -- ');
  console.log(ICONS[name].join('\n'));
}