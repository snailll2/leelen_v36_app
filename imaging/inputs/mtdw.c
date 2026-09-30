/* mtdw.c — 在运行中的 Linux 里烧 SPI NOR mtd 分区(独立静态二进制)。
 * 用法: mtdw <mtddev> <imgfile>        # 全区擦除 -> 写入 img -> 回读逐字节校验
 * 针对 Anyka AK37E 32MB... (NOR XM25QH128C, erasesize=4K)。
 * 编译(见 _imgwork/build_mtdw.sh)。
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <mtd/mtd-user.h>

int main(int argc, char **argv)
{
	if (argc < 3) {
		fprintf(stderr, "usage: %s <mtddev> <imgfile> [offset [len]]\n"
		                "  offset/len: only that range is erased+written\n"
		                "  (NOR needs erase first; for env inside mtd0 at 0x37000)\n", argv[0]);
		return 1;
	}
	const char *dev = argv[1];
	const char *img = argv[2];
	unsigned long off = 0; long want = -1;
	if (argc >= 4) off = strtoul(argv[3], NULL, 0);
	if (argc >= 5) want = strtol(argv[4], NULL, 0);

	int fd = open(dev, O_RDWR);
	if (fd < 0) { perror("open mtd"); return 1; }

	struct mtd_info_user mi;
	if (ioctl(fd, MEMGETINFO, &mi) < 0) { perror("MEMGETINFO"); return 1; }
	printf("mtd %s: size=%u erasesize=%u writesize=%u\n",
	       dev, mi.size, mi.erasesize, mi.writesize);

	FILE *f = fopen(img, "rb");
	if (!f) { perror("fopen img"); return 1; }
	if (fseek(f, 0, SEEK_END) < 0) { perror("seek end"); return 1; }
	long fsz = ftell(f);
	if (fsz < 0) { perror("ftell"); return 1; }
	rewind(f);
	if ((long)fsz > (long)mi.size) {
		fprintf(stderr, "img %ld > mtd %u\n", fsz, mi.size);
		return 1;
	}
	printf("img %s: %ld bytes\n", img, fsz);

	/* 1) 擦除:默认整区;给了 offset/len 则只擦 [off, off+len) 并按 erasesize 对齐 */
	long span = (long)mi.size;
	if (off || want > 0) {
		span = (want > 0) ? want : fsz;
		span = (span + mi.erasesize - 1) / mi.erasesize * mi.erasesize;
		if (off % mi.erasesize || off + span > mi.size) {
			fprintf(stderr, "offset/len misaligned or out of range (off=%#lx len=%ld erasesize=%u size=%u)\n",
			        off, span, mi.erasesize, mi.size);
			return 1;
		}
		printf("partial write: off=%#lx len=%ld\n", off, span);
	}
	{
		struct erase_info_user ei;
		unsigned poff, n = 0;
		for (poff = (unsigned)off; poff < (unsigned)(off + span); poff += mi.erasesize) {
			unsigned p_off = poff;
			ei.start = p_off;
			ei.length = mi.erasesize;
			if (ioctl(fd, MEMERASE, &ei) < 0) {
				perror("MEMERASE");
				fprintf(stderr, "  at off=%#x\n", p_off);
				return 1;
			}
			if ((++n % 256) == 0)
				printf("  erased %uK/%uK\n", p_off / 1024, (unsigned)(off + span) / 1024);
		}
		printf("erase done: %u blocks (%ld bytes from %#lx)\n", n, span, off);
	}

	/* 2) 写入镜像数据(前 fsz 字节;其余分区空间保持擦除态 0xFF) */
	{
		char sbuf[4096];
		size_t r;
		long done = 0;
		if (lseek(fd, off, SEEK_SET) < 0) { perror("lseek write"); return 1; }
		while ((r = fread(sbuf, 1, sizeof(sbuf), f)) > 0) {
			ssize_t w = write(fd, sbuf, r);
			if (w != (ssize_t)r) {
				perror("write");
				fprintf(stderr, "  off=%ld want=%zu got=%zd\n", done, r, w);
				return 1;
			}
			done += (long)w;
		}
		printf("write done: %ld bytes\n", done);
	}
	fclose(f);

	/* 3) 回读校验:整区回读 vs 镜像实际数据 */
	{
		/* reseek 镜像 */
		f = fopen(img, "rb");
		if (!f) { perror("reopen img"); return 1; }
		lseek(fd, off, SEEK_SET);
		char wbuf[4096], rbuf[4096];
		size_t r;
		long cmp = 0, bad = 0;
		while ((r = fread(wbuf, 1, sizeof(wbuf), f)) > 0) {
			ssize_t rr = read(fd, rbuf, r);
			if (rr != (ssize_t)r) { perror("readback"); return 1; }
			if (memcmp(wbuf, rbuf, r) != 0) {
				long i;
				if (!bad) {
					fprintf(stderr, "MISMATCH at offset %ld:\n", cmp);
					for (i = 0; i < (long)r && i < 64; i++)
						if (wbuf[i] != rbuf[i])
							fprintf(stderr, "  img[%ld]=%02x dev[%ld]=%02x\n",
								(long)i, (unsigned char)wbuf[i],
								(long)i, (unsigned char)rbuf[i]);
				}
				bad += (long)r;
			}
			cmp += (long)r;
		}
		fclose(f);
		if (bad) { fprintf(stderr, "VERIFY FAIL: %ld/%ld bad bytes\n", bad, cmp); return 1; }
		printf("VERIFY OK (%ld bytes)\n", cmp);
	}

	close(fd);
	printf("DONE\n");
	return 0;
}