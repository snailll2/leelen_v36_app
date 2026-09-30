# DTB 变体与回滚镜像（ION 预留区大小）

设备(192.168.50.239) mtd2 是 64K DTB 分区，里面只有两个字段随"ION 预留区大小"变化，
其余（屏参 sat070BR50、地址、节点）一字不动 —— 见 commit 说明与下面的字节差异。

| 文件 | ION 预留 | 实测 MemTotal | md5 |
|---|---|---|---|
| `dev_mtd2_ion20_20260926.bin` | 20M（原厂档位） | 39540 kB | 6152dacd30f472bdc74d3215df216c4f |
| `dtb_ion12.dtb` | 12M（**当前设备在用**） | **47732 kB** | ec307fa24821d09e2c2d63b1418da1ad |

字节级差异（big-endian，只有两处 4 字节）：
```
off 0x0e965  ... 6b 01 40 00 00 ...   →   6b 00 c0 00 00      (dma_reserved 区大小 20M→12M)
off 0x0e979  ... 40 00 00 01 40 00 00 →   40 00 00 00 c0 00 00 (ion dma_reserved_heap 同改)
```
还有 `imaging/output/_deploy/dtb_ion16.dtb` / `dtb_ion8.dtb`（同源，只改这两处）。

烧写/回滚（设备侧）：
```
/tmp/mtdw /dev/mtd2 /tmp/dtb_ion12.dtb     # 烧；mtdw 自带 erase+write+回读 VERIFY
dd if=/dev/mtd2 bs=4096 count=16 | md5sum  # 复核 md5 必须等于目标文件 md5
reboot -f
```
回滚到原厂档位：把 `dev_mtd2_ion20_20260926.bin` 传上去用同一条 mtdw 命令烧回即可。
⚠️ DTB 烧坏会**静默不启动**，那时只能串口进 u-boot(`sf write`)或用编程器写回 mtd2@0x75000。
