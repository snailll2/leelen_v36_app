# VENDOR_INTERCOM_PROTOCOL — 立林(LEELEN)现场网对讲/监视协议(互通参考)

> 来源:原厂固件(Anyka AK37E + RT-Thread)逆向 + 真机抓包/真机互通双证。
> **可编译参考实现即本仓库**:`app/intercom/ic_sdp.c`(信令编解码+自检)、`ic_aes.c`、`ic_addr.c`(发现)——
> `ic_sdp_selftest()` 用真机抓包样本逐字节验证。本文件只保留协议本体;取证过程与配置提取细节在仓库外存档。

## 1. 端口总览

| 端口 | 用途 |
|---|---|
| 5060/udp | 私有信令(net_tr SDP,下 §4) |
| 9078/udp | 视频 RTP(H.264 或 JPEG,PT 动态) |
| 7078/udp | 音频 RTP(PCMA/G.711A @8000Hz,20ms/包) |
| 7079/udp | RTCP(收流方每 5s 发 RR 保活) |
| 6789/udp | 明文发现:号码→IP(主路径,无需 GroupId) |
| 9876/udp | C5C6 组发现(组播 239.0.0.10 + 广播 255.255.255.255) |
| 17722/udp | net_tr 传输层(平台/网关侧,同 27B 头 + 会话级重传) |
| 9999/tcp | 平台 Esafe-Server-Web REST(RTSP URL 下发等) |

## 2. 号码与设备类型

* 屏显号码 `XXXX-XXXX`(8 位;`9999` 前缀为管理机/物业类)。线上统一 **5 字节编码**:
  8 位 = `FF` + 4 对 BCD;9 位 = 个位(无 FF 前缀)+ 4 对 BCD(低位在前)。
  例:`0006-3001` → `FF 01 1E 06 00`。
* 文本 SDP 里 From/To 可带后缀 `?N` = 设备类型:**1=室内机,4=门口机**(如 `From=0006-3001?1`)。

## 3. 号码 → IP 发现(按优先级)

1. **6789 明文发现(主路径,无需 GroupId)**:向 `224.0.0.1:6789` 发 ASCII 号码串,
   门口机**单播**回 `IP?类型*型号_固件`(如 `10.99.15.3?4*RV1109-M26-T3BT-V3.40_20230627`)。
2. **C5C6 组发现(需 GroupId)**:36 字节报文(无载荷),发**组播 239.0.0.10:9876 与广播
   255.255.255.255:9876** 两路:

   | 偏移 | 内容 |
   |---|---|
   | [0..1] | `C5 C6` 魔数 |
   | [2..5] | 长度域 u32 LE(=总长−6) |
   | [6..7] | 版本 u16 LE(`01 00`) |
   | [8] | 保留 |
   | [9..16] | **GroupId 8 字节**(解析侧按大端读;对端要求与本机一致) |
   | [17..18] | **dev_type=0x1002 大端**(对端只接受 0x1002 / 0xFFFF) |
   | [19..20] | 本机号码编码第 2、3 字节 |
   | [21..24] | 目标号码 4 字节(5B 编码去 FF 前缀) |
   | [25..26] | msg type u16 LE:0x0101 查询 / 0x0102 应答 / 0x8102 通知 |
   | [27..28] | seq u16 LE |
   | [29..30] | `01 01` |
   | [31..34] | 载荷长度 u32 LE |
   | [35..] | 载荷(AES-128-CBC,key `h9sv5JUzjeJKW81z`,IV 派生自 GroupId) |
   | [末] | CRC8(原厂表,覆盖前面全部字节) |

   校验链:魔数 → CRC8 → GroupId 一致 → dev_type 合法 → 号码匹配 → 取**源 IP** 入表。
   **应答的源地址就是对端 IP,互通实现无需解 AES 载荷。**
3. 静态表 `/usr/addrtable/addrtab.txt`(号码 ↔ IP);云端查询作最后回退。

## 4. 私有信令 net_tr SDP(核心)

`UDP:5060` 载荷 = 27B 明文头 + AES-128-ECB 密文 + 1 字节 LRC:

```
[0..2]   D1 D2 D5                      魔数
[3..4]   01 04        u16 LE 0x0401
[5..6]   FF FF        u16 LE 0xFFFF
[7..10]  会话号 u32 LE                ★AES-128-ECB 密钥由它派生
[11]     mode                          0=INVITE 族 1=ACK 族 2=动作族
[12]     11                            常量
[13..16] 总长 u32 LE(=整包长度)
[17..21] From 5B 号码
[22..26] To   5B 号码
[27..-2] AES-128-ECB( 12B 子头 + SDP 文本 + 0x00 补零到 16 倍数 )
         子头: [0..3]=文本长+9 u32 LE | [4]=cmd | [5]=mode | [6..7]=role u16(主叫 0xFFFF/被叫 0)
               | [8..11]=token u32(ACK 原样回显)
[-1]     LRC = (-sum(前面全部字节)) & 0xff
```

**AES-128-ECB 密钥由会话号现推**(素材 ASCII `<aes@leelen.com>` 重排,b0..b3 = sid 小端 4 字节):
`key[0..3]=b1&{6c,65,6e,2e}`;`key[4..7]=b3^{3c,61,65,73}`;`key[8..11]=b0|{63,6f,6d,3e}`;`key[12..15]=b2+{40,6c,65,65}`(逐字节)。

**命令码**(子头 [4];线上常记作 `cmd|mode<<8`,如 0x0214=0x14+mode 2):

| cmd | 含义 |
|---|---|
| 0x01 | 呼叫/对讲 INVITE |
| 0x02 | 监视 INVITE |
| 0x10 | ACK(全量应答:接受,文本含媒体参数;token 回显) |
| 0x11 | 短 ACK(拒绝/不同域/不给媒体) |
| 0x14 | 挂断(mode=2)。⚠️ 监视会话里 `0x0214` 同时是 **7s 保活子类型**——处理"远端挂断"必须限定呼叫会话,否则会话被保活误杀 |
| 0x15 | hook(门口机能力清单) |
| 0x16 | 开门解锁(mode=2,可复用会话或临时会话) |
| 0x17 | rec |

SDP 文本(URL 风格,`\n` 分隔)实测模板:

```
From=<本机号码>?1
To=<对端号码>
Audio=PCMA/8000
AudioPort=7078
Video=H264/90000        # 或 Video=JPEG/90000
VideoPort=9078
Resolution=4            # 或降级列表 4,3,0
```

原厂文本命令名对照:`INVITE/MONITOR/LISTEN/HOOK/REC/OPEN/CANCEL ↔ 0x01/0x02/-/0x15/0x17/0x16/-`;
应答 `MONITOR_ACK/LISTEN_ACK/... ↔ 0x10`、`ACKOK/ACKBUSY`。

## 5. 会话流程(实测时序)

* **监视**:INVITE(0x02,mode=0,每 200ms 重传×5)→ ACK 0x10 → 门口机推流 9078。
  收流期间**每 5s 发 RTCP RR**(不发 RR 通常只给一个关键帧);**停流 >3s 先"同会话原样重发
  INVITE"**(门口机会续流),试满数次仍无媒体再 0x14 挂断、换新会话号重邀(新 sid = 门口机
  换 SSRC 重推整段 GOP)。keepalive 每 7s(0x0214 子类型)。
* **呼叫**:INVITE 0x01 → ACK 0x10 → 双向 PCMA 7078。挂断方发 0x14(mode=2);**对端收到
  0x14 后本地收尾且不回发**(回发会两边互挂打乒乓)。
* **解锁**:0x16(mode=2)→ ACK。
* **编码协商**:部分门禁**只支持 JPEG**——对 H264 INVITE 一律回 0x11 短 ACK 不给媒体;
  `Video=JPEG/90000` 实测稳定可用。`Resolution=1` 部分设备不认(ACK 回 res=3);
  `Resolution=4` 实测 720p(非厂商文档所写 1080p);门口机编码器 **15fps 写死**
  (SPS VUI timescale 证据),实测拉不到 25fps 不是丢帧。

## 6. 媒体

* RTP:视频 9078(PT 动态,H.264 或 JPEG)、音频 7078(PCMA 8000)、RTCP 7079。
  换会话号门口机会换 SSRC;新流可能从 GOP 中间开推,**解码端先等 IDR 再喂**。
* net_tr(17722):同 27B 头传输层 + 会话级重传,平台/网关链路使用。

## 7. 云与平台(简)

* 云 MQTT:`rd.iot.leelen.com`,主题 `lliot/receiver/<…>`、`lliot/dev_report/`;报文 JSON
  `method/params/seq/did/secretKey`,**params 为 AES-128 加密**(素材 `<aes@leelen.com>`);
  物模型 siid/piid/fiid 三级。MQTT 同时是「号码→IP / RTSP URL」的下发通道。
* 平台:Esafe-Server-Web,HTTP :9999,`/Esafe-Server-Web/rest/...`(含 REALTIME 实时流
  RTSP URL 下发)。
* 校时:NTP(`cn.ntp.org.cn` 等)→ 写 RTC。

## 8. 原厂运维对照(互通参考,勿沿用)

* 默认口令:用户 123456 / 工程 999999;出厂热点 `sky37d1-8 : 12345678`。
* msh 命令:`set_ip / set_server_addr / set_groupid / get_config / set_passwd / reset_device /
  reboot_device / set_mac / set_sn / iot_connect|disconnect / lcd_brightness -s 0..99 /
  get_dev_ip / get_dir_file / get_dev_ver / ai_*/ao_* / iperf`。
* 原厂自带 Web 控制台(webnet):路由 `web/action/{login,paramshow,submit,reboot,setpassword,
  resetting,beatheart}`;参数模型 `{"member":[...],"opt":{},"data":{}}`。
* 本机摄像头出流规格(`anyka_app.ini [rtsp_server]`):1080p / 2048kbps / 25fps / gop50 /
  CBR / enc_type=2(H265);Sensor GC4653 主、5268 备。
