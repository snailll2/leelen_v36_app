#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""sdp_decode.py — 解码立林现场网 5060 信令(2026-09-21 完整破解)

协议(全部经 22/22 回环验证):
  UDP:5060 载荷 =
    [0..26]   27 字节明文头(顺序排布,无空洞)
                [0..2]  D1 D2 D5          魔数
                [3..4]  01 04             u16 0x0401 (小端)
                [5..6]  FF FF             u16 0xFFFF
                [7..10] 会话号 u32(小端)  ★ AES 密钥由它派生
                [11]    模式              0=INVITE 1=MONITOR 2=LISTEN
                [12]    0x11              常量
                [13..16] 总长 u32(小端)   = 整个 UDP 载荷长度
                [17..21] From 5B 号码
                [22..26] To   5B 号码
    [27..-2]  AES-128-ECB(12 字节子头 + SDP 文本 + 0x00 补零到 16 倍数)
    [-1]      1 字节校验(算法待定)

  5B 号码编码(固件 0x106654): 8 位 = FF 前缀 + 4 个 BCD 对(低位在前);
    9 位 = byte0 是个位数字(无 FF)+ 4 个 BCD 对。

  AES 密钥派生(固件 FUN_8001da70,素材 = ASCII "<aes@leelen.com>" 重排):
    设 sid 的 4 个字节 b0=sid&0xff, b1=(sid>>8)&0xff, b2=(sid>>16)&0xff, b3=sid>>24
    key[0..3]  = b1 & {0x6c,0x65,0x6e,0x2e}      # "len."
    key[4..7]  = b3 ^ {0x3c,0x61,0x65,0x73}      # "<aes"
    key[8..11] = b0 | {0x63,0x6f,0x6d,0x3e}      # "com>"
    key[12..15]= b2 + {0x40,0x6c,0x65,0x65}      # "@lee"

  SDP 文本(明文,两个方向模板不同):
    主叫: From=<本机号>?<dev_flag>\nTo=<对端号>\nAudio=PCMA/8000\nAudioPort=7078\n
          Video=H264/90000\nVideo=JPEG/90000\nVideoPort=9078\nResolution=4,3,0\nGroupId=<gid>\n
    被叫: From=<本机号>?<dev_flag>\nTo=\nAudio=PCMA/8000\nAudioPort=7078\n
          Video=H264/90000\nVideoPort=9078\nResolution=4\n
    ★ "?N" 里的 N 是**发送方设备类型标志**(实测本机=1, 门口机=4),不是常量!

媒体(明文,不加密):
  9078 视频: 12B RTP + 4B + 2B 长度 + H.264 Annex-B(可直接 ffmpeg 解)
  7078 音频: 标准 RTP, PT=8 (PCMA/G.711A)
  7079 RTCP

用法:
  python3 imaging/sdp_decode.py <pcap|pcapng>            # 解码所有 5060 信令
  python3 imaging/sdp_decode.py <pcap|pcapng> --media    # 附带媒体流摘要
"""
import argparse, collections, math, struct, subprocess, sys, os, tempfile


# ---------------------------------------------------------------- pcap/pcapng
def read_pcap_any(path):
    d = open(path, 'rb').read()
    if d[:4] == b'\x0a\x0d\x0d\x0a':
        return _read_pcapng(d)
    return _read_pcap(d)


def _read_pcap(d):
    magic = struct.unpack('<I', d[:4])[0]
    e = '<' if magic in (0xa1b2c3d4, 0xa1b23c4d) else '>'
    link = struct.unpack(e + 'I', d[20:24])[0]
    off, pk = 24, []
    while off + 16 <= len(d):
        _ts, _tu, incl, _orig = struct.unpack(e + 'IIII', d[off:off + 16]); off += 16
        pk.append((d[off:off + incl], link)); off += incl
    return pk


def _read_pcapng(d):
    off, pk, links, e = 0, [], {}, '<'
    while off + 12 <= len(d):
        bt, bl = struct.unpack(e + 'II', d[off:off + 8])
        if bt == 0x0A0D0D0A:
            bom = struct.unpack(e + 'I', d[off + 8:off + 12])[0]
            e = '<' if bom == 0x1A2B3C4D else '>'
            bt, bl = struct.unpack(e + 'II', d[off:off + 8])
        if bl < 12 or off + bl > len(d):
            break
        body = d[off + 8:off + bl - 4]
        if bt == 0x00000001:
            links[len(links)] = struct.unpack(e + 'H', body[:2])[0]
        elif bt == 0x00000006:
            ifid, _th, _tl, cap, _o = struct.unpack(e + 'IIIII', body[:20])
            pk.append((body[20:20 + cap], links.get(ifid, 1)))
        off += bl
    return pk


def parse_udp(pkt, link):
    if link == 1:
        if len(pkt) < 14 or struct.unpack('>H', pkt[12:14])[0] != 0x0800:
            return None
        ip = pkt[14:]
    elif link in (101, 228, 113):
        ip = pkt
    else:
        return None
    if len(ip) < 20 or ip[9] != 17:
        return None
    udp = ip[(ip[0] & 0xf) * 4:]
    if len(udp) < 8:
        return None
    sp, dp, ul, _c = struct.unpack('>HHHH', udp[:8])
    return dict(src='.'.join(map(str, ip[12:16])), dst='.'.join(map(str, ip[16:20])),
                sp=sp, dp=dp, payload=udp[8:8 + max(0, ul - 8)])


# ---------------------------------------------------------------- 密钥/加解密
def derive_key(sid):
    b0, b1 = sid & 0xff, (sid >> 8) & 0xff
    b2, b3 = (sid >> 16) & 0xff, (sid >> 24) & 0xff
    return bytes([b1 & 0x6c, b1 & 0x65, b1 & 0x6e, b1 & 0x2e,
                  b3 ^ 0x3c, b3 ^ 0x61, b3 ^ 0x65, b3 ^ 0x73,
                  b0 | 0x63, b0 | 0x6f, b0 | 0x6d, b0 | 0x3e,
                  (b2 + 0x40) & 0xff, (b2 + 0x6c) & 0xff,
                  (b2 + 0x65) & 0xff, (b2 + 0x65) & 0xff])


def _aes(mode, key, data, dec=True):
    """借 openssl 做 AES-128-ECB(无第三方依赖)。"""
    with tempfile.NamedTemporaryFile(delete=False) as fk:
        fk.write(key); kp = fk.name
    with tempfile.NamedTemporaryFile(delete=False) as fd:
        fd.write(data); dp = fd.name
    try:
        cmd = ['openssl', 'enc', '-aes-128-ecb', '-d' if dec else '-e',
               '-nopad', '-K', key.hex(), '-in', dp]
        r = subprocess.run(cmd, capture_output=True)
        return r.stdout
    finally:
        os.unlink(kp); os.unlink(dp)


# ---------------------------------------------------------------- 号码
def num5_to_str(b):
    if b[0] == 0xff:
        pairs = [b[1], b[2], b[3], b[4]]
        d = ''.join('%02d' % p for p in reversed(pairs))
        return '%s-%s' % (d[:4], d[4:])
    d = ''.join('%02d' % p for p in reversed([b[1], b[2], b[3], b[4]]))
    return '%s-%s-%d' % (d[:4], d[4:8], b[0])


def ent(b):
    if not b:
        return 0.0
    c = collections.Counter(b); n = len(b)
    return -sum((v / n) * math.log2(v / n) for v in c.values())


# ---------------------------------------------------------------- 主流程
def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('pcap')
    ap.add_argument('--media', action='store_true', help='附带媒体流摘要')
    a = ap.parse_args()

    udp = [x for x in (parse_udp(p, l) for p, l in read_pcap_any(a.pcap)) if x]
    print('UDP 包: %d' % len(udp))

    sig = [x for x in udp if x['sp'] == 5060 or x['dp'] == 5060]
    print('\n=== 5060 信令 %d 包 ===' % len(sig))
    for x in sig:
        p = x['payload']
        if len(p) < 28:
            print('  %s -> %s  len=%d (太短)' % (x['src'], x['dst'], len(p)))
            continue
        sid = struct.unpack('<I', p[7:11])[0]
        ln = struct.unpack('<I', p[13:17])[0]
        key = derive_key(sid)
        pt = _aes('ecb', key, p[27:-1], dec=True)
        hdr = pt[:12]
        txt = pt[12:].rstrip(b'\x00').decode('latin1', 'replace')
        print('\n  %s -> %s   tot=%d mode=%d len=%d' %
              (x['src'], x['dst'], len(p), p[11], ln))
        print('    From=%s  To=%s  sid=%d  key=%s' %
              (num5_to_str(p[17:22]), num5_to_str(p[22:27]), sid, key.hex()))
        print('    子头: [0..3]=%d [4..5]=%#06x [6..7]=%#06x [8..11]=%s' %
              (struct.unpack('<I', hdr[0:4])[0],
               struct.unpack('<H', hdr[4:6])[0], struct.unpack('<H', hdr[6:8])[0],
               hdr[8:12].hex()))
        print('    SDP: %s' % txt.replace('\n', ' | '))

    if a.media:
        print('\n=== 媒体流 ===')
        flows = collections.Counter((x['src'], x['sp'], x['dst'], x['dp']) for x in udp)
        for (s, sp, d, dp), n in flows.most_common(12):
            tag = {9078: '视频RTP(H.264,明文)', 7078: '音频RTP(PCMA,明文)',
                   7079: 'RTCP', 5060: 'SDP信令(AES)', 17722: 'net_tr(明文)'}.get(dp, '')
            print('  %-16s:%-5d -> %-16s:%-5d  %5d 包  %s' % (s, sp, d, dp, n, tag))
        vid = [x for x in udp if x['dp'] == 9078]
        if vid:
            p = vid[0]['payload']
            print('\n  视频首包: RTP头 %s 长度域=%d' %
                  (p[:12].hex(), struct.unpack('>H', p[16:18])[0]))
            if b'\x00\x00\x00\x01\x67' in p:
                print('  含 H.264 SPS(00 00 00 01 67) → 明文可直接 ffmpeg 解码')


if __name__ == '__main__':
    main()
