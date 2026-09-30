# -*- coding: utf-8 -*-
"""把 intercom/web/index.html 重生成到 ic_web.c 的 IC_WEB_INDEX[]。

C 字符串日字面量按 HTML 源行切分,每行以 \\n 结尾(保去除换行,JS 不丢行);
对 HTML 内的 " 与 \\ 做 C 转义。逐字节保真。
"""
import sys
import os

_BASE = os.path.dirname(os.path.abspath(__file__))          # .../intercom/s1e_web(自定位)
WEB = os.path.normpath(os.path.join(_BASE, '..', 'web', 'index.html'))
C   = os.path.normpath(os.path.join(_BASE, '..', 'ic_web.c'))

html = open(WEB, encoding="utf-8").read()
assert "\x00" not in html, "NUL in html, cannot embed"

lines = html.split("\n")
if lines and lines[-1] == "":
    lines.pop()   # 源文件以 \n 结尾:每行已带尾 \n,去掉空尾段避免多出一个换行
segs = []
for ln in lines:
    esc = ln.replace("\\", "\\\\").replace('"', '\\"')
    segs.append('"' + esc + '\\n"')
body_segs = "\n".join(segs)

block = (
    "/* ---- 内嵌管理页(单文件 SPA,由 s1e_web/gen_ic_web_index.py 从 intercom/web/index.html 生成) ---- */\n"
    "static const char IC_WEB_INDEX[] =\n"
    + body_segs +
    "\n;\n"
)

s = open(C, encoding="utf-8").read()
# 幂等:先清掉历次生成留下的横幅,再由 block 统一插入一条(否则每跑一次多一行)
BANNER = block.split("\n")[0] + "\n"
s = s.replace(BANNER, "")
start = s.index("static const char IC_WEB_INDEX[] =")
end = s.index(";\n", start) + 2  # 该数组的收尾分号及其换行
s = s[:start] + block + s[end:]
open(C, "w", encoding="utf-8").write(s)

print("OK", len(html), "chars ->", len(segs), "seqs; ic_web.c updated")