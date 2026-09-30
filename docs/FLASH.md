# FLASH — 分区布局 / 烧录矩阵 / 恢复

## 1. Flash 分区布局(NEW layout / v4)

设备:16MiB SPI NOR **XM25QH128C**,u-boot 从 SPI 启动。

| 分区 | 偏移 | 容量 | 内容 | 挂载/角色 |
|---|---|---|---|---|
| UBOOT | 0x00000 | 464K | u-boot | mtd0 |
| **ENV** | 0x74000 | 4K | u-boot env | mtd1 |
| DTB | 0x75000 | 64K | dtb_flash_wifi.dtb | mtd2 |
| KERNEL | 0x85000 | 2M | uImage | mtd3 |
| ROOTFS | 0x285000 | 2M | root.sqsh4(squashfs) | mtd4 `/` |
| CONFIG | 0x485000 | 300K | config.jffs2(jffs2) | mtd5 → `/etc/config` |
| **APP** | 0x4D0000 | 5M | usr.sqsh4.new(squashfs) | mtd6 → `/usr` |
| DATA | 0x9D0000 | 6.2M | data.jffs2(jffs2) | mtd7 → `/data` |

u-boot 启动 env 中 `mtdparts`:
```
spi0.0:464K(UBOOT),4K(ENV),64K(DTB),2M(KERNEL),2M(ROOTFS),300K(CONFIG),5M(APP),-(DATA)
```
且 `bootargs` = `console=ttySAK0,115200 root=/dev/mtdblock4 rootfstype=squashfs init=/linuxrc ...`
(RAM 内存启动时 cmdline **无 mtdparts**,只解析 `spi0.0` → 只有 1 个 MTD 分区,root 走 initramfs)。

## 2. u-boot env 的真实位置(易踩坑)

- **真正的 env 在 SPI `0x37000`(主)/ `0x38000`(备份)**,藏在 UBOOT 分区内部;
  Linux 看到的 `mtd1(ENV@0x74000)` 是**幌子**,u-boot 不读它。
- env 格式:4B CRC32(zlib,小端)+ `k=v\0...` + 0xFF padding,共 4096 字节。
- **dtb_size 坑**:内核从读到的多份 DTB 挑选实际 FDT = 63745B(0xf901);
  若 env `dtb_size=f841`(63553)会**截断 192B** → bootm/内核 panic。
  恢复动作(若误写坏):把 env `dtb_size` 改回 `f901` 重烧,或烧干净 env 镜像。

> 只读巡检:板内 `fw_printenv`(sbin,本链交叉编译)。回写:`sf write`(u-boot)或
> `mtd_debug erase /dev/mtd0 <off> 0x1000` + `dd`(Linux 侧)。

## 3. 烧录矩阵

| 场景 | 烧法 | 工具 |
|---|---|---|
| 首次 / 救砖(整片) | 全 16MB | u-boot `sf erase 0 1000000; sf update`;或 `burn_parts_v4.py --all` |
| 常规验收(默认七区) | DTB KERNEL ROOTFS CONFIG APP LOGO DATA | `burn_parts_v4.py`(默认集;每区写后回读 CRC 校验) |
| 只改 app | 只 APP 分区 | `burn_parts_v4.py --parts APP` |
| 只改内核 | 只 KERNEL | `burn_parts_v4.py --parts KERNEL` |
| 开发迭代 | 不写 flash | `flash_ram_boot.sh`(RAM boot) |

**串口 / 宿主 IP**:默认值为 Windows + tftpd64 习惯(COM3 / .199 / .220)。换机器按
`--port`/`--baud`/`--ser-ip`/`--host` > 环境变量 `INTERCOM_SERIAL`/`INTERCOM_UBOOT_IP`/`INTERCOM_TFTP_HOST`
> 默认值 的优先级覆盖;macOS 上 `--port` 自动探测 USB 串口,`--host auto` 按到板子的路由自动取宿主 IP。
**宿主 tftp 二选一**:① 让脚本自带一个极简 TFTP(`sudo python burn_parts_v4.py --serve`,
根目录自动 = 产物目录,支持 u-boot 的 blksize/tsize 协商,不依赖系统 tftpd);
② 自己起 tftp 服务,根目录指向 `imaging/output`。先用 `python burn_parts_v4.py --dry`
看解析结果(不碰硬件)。

**生死区**:UBOOT(0x0)与 ENV(0x37000/0x38000/0x74000)。`burn_parts_v4.py` 默认跳过;
务必确保新 env 的 dtb_size/mtdparts 正确再动。

**jffs2 分区(CONFIG/DATA)必须先整区擦除**:jffs2 是日志式文件系统,节点带版本号、
挂载时"版本号大的赢"。在旧内容之上增量写(`sf update`)时,分区里残留的旧节点版本号
可能更高 → 挂载后旧文件压过新镜像,表现为**新素材不见、旧文件阴魂不散、内容花掉**。
`burn_parts_v4.py` 已对此两区改为 `sf erase <off> <cap>` + `sf write`(2026-09-18),
并在擦除前先用 `crc32` 校验 tftp 落到 RAM 的内容 —— tftp 失败则整区跳过,**绝不擦空**。
(排查现场:某次只 `sf update` 的 DATA 刷写后,`/data` 主题 212 张 PNG 里 77 张内容被
抹成 256B 零块、150 个名字缺失、一个 `wifi_guard.sh` 副本占着 `homepage/layout` 目录名。)

**断电安全**:分区烧录是「坏哪区补哪区」——tftp 到 RAM 期间掉电无损;`sf write` 中途掉电仅坏该区,
u-boot 完好可重跑。避免整片 erase 后断电(哑砖)。

## 4. 恢复流程

### 4.1 误改 env → 起不来
板就停在 u-boot(它从 `0x37000/0x38000` 读 env,坏 env 会显示 CRC 错误但仍给 `=> `):
```text
tftp 0x81000000 <env_fix.bin>        # 例如 dtb_size 已改回 f901 的健康 env
sf probe
sf erase 0x37000 0x1000
sf write 0x81000000 0x37000 0x1000
sf erase 0x38000 0x1000
sf write 0x81000000 0x38000 0x1000
reset
```

### 4.2 整片砖(无穷重启 / 无输出)
用 `registry`/UART 打断到 u-boot(电源上电 1s 内按住空格/回车),此时能 tftp + sf write 则重烧 ENV→DTB→KERNEL→ROOTFS→…;`mtdw`(build_mtdw.sh 产物)是 Linux 侧 NOR 写入应急通道。

### 4.3 RAM boot 恢复(不碰 flash)
`flash_ram_boot.sh` — 仅 tftp 载入 + bootm,零写 flash,用来在 flash 未知态下先救起系统。

## 5. 常见错误签名速查

| 串口/行为 | 含义 | 处置 |
|---|---|---|
| u-boot 反复重启,无 kernel 日志 | env 坏 / dtb_size 截断 | 停 autoboot → 烧健康 env |
| `Kernel panic - not syncing: VFS: Unable to mount root fs` | root=/dev/mtdblock4 无(无 mtdparts) | 内存启动期需 initramfs;flash 期确认 bootargs 带 mtdparts |
| kernel 起但 `/proc/mtd` 只有 `spi0.0` | 走的 RAM boot(无 mtdparts) | 正常(内存启动) |
| `offset 0x8f8f...` squashfs/cpio 解包截断 | initrd-end 超出实际 | `patch_initrd.py` 重设 `linux,initrd-start/end` |
| app 起不来 `./usr/bin/leelen_intercom: not found` | 缺 uClibc 符号链接 | 重打 root.sqsh4(build_sqsh.sh) |
| 刷了新镜像却"像没刷":`/data` 里新素材缺失、旧文件还在 | jffs2 增量写(`sf update`),旧节点版本号压过新镜像 | `burn_parts_v4.py --parts DATA`(已改为整区 erase 后写) |
| `/bg/*.png` 或磁贴背景"只画出一半" | 该 PNG 的 deflate 流中间被抹了 256B 零块(文件已损坏) | 同上重刷 DATA;刷完比对主题目录 md5 复验 |