#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""sdp_vendor_probe.py — 按**真机实测协议**发监控请求并收明文视频(2026-09-21)

协议依据 docs/VENDOR_COMMS.md §9.25(真机抓包 pac.pcapng + 固件反汇编双证):

  UDP:5060 载荷 =
    [0..26]  27B 明文头: D1D2D5 | 0104 | FFFF | sid(u32LE) | mode | 11 | 总长(u32LE) | From(5B) | To(5B)
             mode: 0=INVITE 1=MONITOR 2=LISTEN
    [27..-2] AES-128-ECB( 12B 子头 + SDP文本 + 0x00补零到16倍数 )
             子头: [0..3]=len(文本)+9 (u32LE) | [4..5]=0x0002 | [6..7]=0xFFFF | [8..11]=会话token
    [-1]     LRC = (-sum(整包前 len-1 字节)) & 0xff

  AES 密钥由 sid 派生(素材 ASCII "<aes@leelen.com>" 重排,见 derive_key)

媒体(明文,不加密):
  9078 视频: 12B RTP + 4B + 2B 长度 + H.264 Annex-B
  7078 音频: 标准 RTP PT=8 PCMA
  7079 RTCP

用法(在 Mac 上,网桥接口需配一个现场网段 IP):
  sudo ifconfig bridge9 inet 10.99.15.200 netmask 255.255.224.0
  sudo python3 imaging/sdp_vendor_probe.py --src-ip 10.99.15.200 \
        --my-num 0006-3001 --peer-num 0006-0001 --peer-ip 10.99.15.3
  # 收完 Ctrl-C;视频落 /tmp/mon.h264(ffmpeg -i /tmp/mon.h264 -c copy mon.mp4)

⚠️ From 用 0006-3001 会**冒用真机号码**;若那台室内机同时在用,可能互相干扰。
   测的时候别在原机上点监视。
"""
import argparse, os, random, socket, struct, subprocess, sys, time

KEY_MAT = b'<aes@leelen.com>'


# ---------------------------------------------------------------- 协议
def derive_key(sid):
    b0, b1 = sid & 0xff, (sid >> 8) & 0xff
    b2, b3 = (sid >> 16) & 0xff, (sid >> 24) & 0xff
    return bytes([b1 & 0x6c, b1 & 0x65, b1 & 0x6e, b1 & 0x2e,
                  b3 ^ 0x3c, b3 ^ 0x61, b3 ^ 0x65, b3 ^ 0x73,
                  b0 | 0x63, b0 | 0x6f, b0 | 0x6d, b0 | 0x3e,
                  (b2 + 0x40) & 0xff, (b2 + 0x6c) & 0xff,
                  (b2 + 0x65) & 0xff, (b2 + 0x65) & 0xff])


def aes_ecb_enc(key, data):
    import tempfile
    with tempfile.NamedTemporaryFile(delete=False) as f:
        f.write(data); p = f.name
    try:
        r = subprocess.run(['openssl', 'enc', '-aes-128-ecb', '-e', '-nopad',
                            '-K', key.hex(), '-in', p], capture_output=True)
        return r.stdout
    finally:
        os.unlink(p)


def aes_ecb_dec(key, data):
    import tempfile
    with tempfile.NamedTemporaryFile(delete=False) as f:
        f.write(data); p = f.name
    try:
        r = subprocess.run(['openssl', 'enc', '-aes-128-ecb', '-d', '-nopad',
                            '-K', key.hex(), '-in', p], capture_output=True)
        return r.stdout
    finally:
        os.unlink(p)


def num_to_5b(s):
    d = [int(c) for c in s if c.isdigit()]
    if len(d) <= 8:
        d = [0] * (8 - len(d)) + d
        return bytes([0xff, d[6] * 10 + d[7], d[4] * 10 + d[5], d[2] * 10 + d[3], d[0] * 10 + d[1]])
    d = [0] * (9 - len(d)) + d
    return bytes([d[8], d[6] * 10 + d[7], d[4] * 10 + d[5], d[2] * 10 + d[3], d[0] * 10 + d[1]])


def num5_to_str(b):
    if b[0] == 0xff:
        s = ''.join('%02d' % x for x in reversed([b[1], b[2], b[3], b[4]]))
        return '%s-%s' % (s[:4], s[4:])
    s = ''.join('%02d' % x for x in reversed([b[1], b[2], b[3], b[4]]))
    return '%s-%s-%d' % (s[:4], s[4:8], b[0])


SDP_MAIN = ("From={my}?1\nTo={peer}\nAudio=PCMA/8000\nAudioPort=7078\n"
            "Video=H264/90000\nVideo=JPEG/90000\nVideoPort=9078\n"
            "Resolution=4,3,0\nGroupId={gid}\n")
SDP_ACK = ("From={my}?1\nTo={peer}\nAudio=PCMA/8000\nAudioPort=7078\n"
           "Video=H264/90000\nVideoPort=9078\nResolution=4\n")


# 子头 [4..5] = 消息子类型(实测): 0=INVITE→0x0002, 1=MONITOR/应答→0x0110, 2=LISTEN→0x0214
# 子头 [4..5] = cmd | (mode<<8), 实测+固件双证(§9.27.1):
#   0x0001 呼叫INVITE  0x0002 监视INVITE  0x0110 ACK
#   0x0214 挂断(handup) 0x0216 开门解锁(open)
SUBTYPE = {0: 0x0002, 1: 0x0110, 2: 0x0216}   # mode2 默认用 open(解锁);要挂断传 subtype=0x0214


def build(mode, sid, token, my, peer, text, gid, subtype=None, role=0xffff):
    """role: 0xffff=主叫(我们) / 0x0000=被叫(应答时)。"""
    sub = SUBTYPE.get(mode, 0x0002) if subtype is None else subtype
    pt = struct.pack('<IHH', len(text) + 9, sub, role) + token + text.encode()
    pt += b'\x00' * ((-len(pt)) % 16)                    # 补零到 16 倍数
    ct = aes_ecb_enc(derive_key(sid), pt)
    total = 27 + len(ct) + 1
    hdr = (b'\xd1\xd2\xd5' + struct.pack('<H', 0x0401) + b'\xff\xff' +
           struct.pack('<I', sid) + bytes([mode, 0x11]) + struct.pack('<I', total) +
           num_to_5b(my) + num_to_5b(peer))
    pkt = hdr + ct
    pkt += bytes([(-sum(pkt)) & 0xff])                   # LRC
    return pkt


def parse(pkt):
    if len(pkt) < 28 or pkt[:3] != b'\xd1\xd2\xd5':
        return None
    sid = struct.unpack('<I', pkt[7:11])[0]
    pt = aes_ecb_dec(derive_key(sid), pkt[27:-1])
    return dict(mode=pkt[11], sid=sid, frm=num5_to_str(pkt[17:22]),
                to=num5_to_str(pkt[22:27]), text=pt[12:].rstrip(b'\x00').decode('latin1', 'replace'),
                token=pt[8:12].hex(), lrc_ok=(pkt[-1] == (-sum(pkt[:-1])) & 0xff))


# ---------------------------------------------------------------- 主流程
def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--src-ip', required=True, help='本机在现场网的 IP(网桥上配的)')
    ap.add_argument('--my-num', default='0006-3001')
    ap.add_argument('--peer-num', default='0006-0001')
    ap.add_argument('--peer-ip', default='10.99.15.3')
    ap.add_argument('--gid', default='0')
    ap.add_argument('--sid', type=int, default=None, help='会话号(默认随机)')
    ap.add_argument('--secs', type=int, default=25)
    ap.add_argument('--h264', default='/tmp/mon.h264')
    ap.add_argument('--jpg', default='/tmp/mon_frames')
    ap.add_argument('--keepalive', action='store_true',
                    help='显式发保活(默认不发 —— 曾用 0x0214=挂断当保活,可能致断流)')
    ap.add_argument('--unlock', action='store_true', help='会话建立后发一次 0x0216 开门解锁')
    a = ap.parse_args()

    sid = a.sid if a.sid is not None else random.randint(1, 0xffff)
    token = bytes(random.getrandbits(8) for _ in range(4))
    print('sid=%d token=%s key=%s' % (sid, token.hex(), derive_key(sid).hex()))

    def mk(mode, text):
        return build(mode, sid, token, a.my_num, a.peer_num, text, a.gid)

    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    s.bind((a.src_ip, 5060))
    s.settimeout(0.4)
    v = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    v.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    v.bind((a.src_ip, 9078)); v.settimeout(0.4)
    au = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    au.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    au.bind((a.src_ip, 7078)); au.settimeout(0.4)
    # RTCP(7079):真机每 ~5s 发一次接收者报告(RR);不发发送端可能只给一个关键帧就停
    rc = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    rc.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    rc.bind((a.src_ip, 7079)); rc.settimeout(0.4)

    tgt = (a.peer_ip, 5060)
    main_txt = SDP_MAIN.format(my=a.my_num, peer=a.peer_num, gid=a.gid)
    unlock_txt = "From=%s?1\nTo=%s\n" % (a.my_num, a.peer_num)

    print('\n[1] 发 INVITE(mode=0)…')
    pkt = mk(0, main_txt)
    print('    包长 %d, LRC=%#04x' % (len(pkt), pkt[-1]))
    for i in range(6):
        s.sendto(pkt, tgt)
        try:
            d, frm = s.recvfrom(4096)
        except socket.timeout:
            continue
        r = parse(d)
        if r:
            print('    ← %s 回: mode=%d From=%s To=%s LRC=%s' %
                  (frm[0], r['mode'], r['frm'], r['to'], r['lrc_ok']))
            print('      SDP: %s' % r['text'].replace('\n', ' | '))
            break
        print('    ← 收到非协议包 %d 字节' % len(d))
    else:
        print('    ✗ 无应答(检查 src-ip 是否在现场网段、门口机是否在线)')

    if not a.keepalive:
        print('\n[2] (不发保活 —— 0x0214 是挂断不是保活;靠 RTCP+重发维持)')
    if a.unlock:
        upkt = build(2, sid, token, a.my_num, a.peer_num, unlock_txt, a.gid, subtype=0x0216)
        print('\n[2+] 发 OPEN/解锁 cmd=0x0216 (76B, LRC=%#04x)' % upkt[-1])
        for _ in range(3):
            s.sendto(upkt, tgt); time.sleep(0.4)

    print('\n[3] 收媒体 %d 秒 → %s / %s' % (a.secs, a.h264, a.jpg))
    os.makedirs(a.jpg, exist_ok=True)
    # ★ 关键:必须用 select 多路复用 + 排空,不能对 3 个 socket 顺序阻塞 recvfrom
    #   (视频是突发式 ~21KB/s,顺序阻塞会把接收缓冲顶爆 → 大量丢包,实测只收到 40KB)
    import select
    for sk in (v, au, s):
        sk.setblocking(False)
        try: sk.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 4 << 20)
        except OSError: pass
    tagof = {v: 'V', au: 'A', s: 'S'}
    hf = open(a.h264, 'wb')
    nv = na = jpg = 0; nv2 = [0]; t0 = time.time()
    last_vid = t0; last_inv = t0; rearm = 0
    last_ka = t0                # 首次 LISTEN 在 7s 后(贴近真机节奏)
    last_rtcp = t0
    last_report = t0
    vs = 0                      # 视频 SSRC(从 RTP 头取)
    while time.time() - t0 < a.secs:
        r, _, _ = select.select([v, au, s], [], [], 0.3)
        for sk in r:                      # 排空每个就绪 socket
            while True:
                try:
                    d, frm = sk.recvfrom(65536)
                except (BlockingIOError, socket.timeout):
                    break
                except OSError:
                    break
                tag = tagof[sk]
                if tag == 'S':
                    r2 = parse(d)
                    if r2:
                        print('  [S] mode=%d From=%s SDP=%s' %
                              (r2['mode'], r2['frm'], r2['text'].replace('\n', ' | ')[:80]))
                    continue
                if len(d) < 14:
                    continue
                if tag == 'V':
                    if frm[1] != 9078:      # 门口机还会从 9080 发第二路视频,别混进主流
                        nv2[0] += 1
                        continue
                    nv += 1; last_vid = time.time()
                    hf.write(d[18:])      # 跳过 12B RTP + 4B + 2B 长度
                    if nv == 1:
                        vs = struct.unpack('>I', d[8:12])[0]
                        print('  首个视频包: RTP=%s 长度域=%d SSRC=%#010x' %
                              (d[:12].hex(), struct.unpack('>H', d[16:18])[0], vs))
                    if b'\xff\xd8' in d:
                        st = d.find(b'\xff\xd8'); en = d.rfind(b'\xff\xd9')
                        if en > st:
                            open('%s/f%04d.jpg' % (a.jpg, jpg), 'wb').write(d[st:en + 2]); jpg += 1
                else:
                    na += 1
        now = time.time()
        # 兜底:门口机中途会停流(实测 2~43s 不等)。停 >3s 就重发 INVITE 重新拉起。
        if now - last_vid > 3 and now - last_inv > 5:
            s.sendto(pkt, tgt)
            last_inv = now; rearm += 1
            print('  [re-arm] 视频停了 %.1fs,重发 INVITE(#%d)' % (now - last_vid, rearm))
        if a.keepalive and now - last_ka > 7:           # 可选:保活(默认不发)
            s.sendto(mk(2, SDP_ACK.format(my=a.my_num, peer=a.peer_num)), tgt)
            last_ka = now
        if now - last_rtcp > 5:                        # RTCP 接收者报告(RR),源端口 7079
            rr = (b'\x80\xc9\x00\x07' + struct.pack('>I', 0x12345678) +
                  struct.pack('>IIIIII', vs, 0, 0, 0, 0, 0))
            rc.sendto(rr, (a.peer_ip, 7079))
            last_rtcp = now
        if now - last_report > 5:
            print('  ... %.0fs: 主流 %d 包 (%.0f KB) 音频 %d 包  (另一路 %d 包已忽略)' %
                  (now - t0, nv, hf.tell() / 1024, na, nv2[0]))
            last_report = now
    hf.close()
    print('\n[结果] 主流 %d 包, 音频 %d 包, JPEG %d (另忽略 9080 那路 %d 包, 重新拉起 %d 次)' %
          (nv, na, jpg, nv2[0], rearm))
    if nv:
        print('  用 ffmpeg 看: ffmpeg -i %s -c copy /tmp/mon.mp4' % a.h264)
    else:
        print('  ✗ 没收到视频 —— 若门口机回了 SDP 但没推流,可能需要先发 LISTEN 或用它的 mode=0 反向流程')


if __name__ == '__main__':
    main()
