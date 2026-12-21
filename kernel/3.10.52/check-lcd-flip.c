/* XGB35 RAM LCD regression. Page zero remains owned by fbcon. */
#include <errno.h>
#include <fcntl.h>
#include <linux/fb.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

int main(void)
{
	struct fb_fix_screeninfo fix;
	struct fb_var_screeninfo var;
	struct timespec begin, end;
	unsigned int crtc = 0;
	int fd = open("/dev/fb0", O_RDWR);
	int done = 0, rc = 1;
	uint16_t *front, *back;
	const uint16_t colors[] = {0xf800, 0x07e0, 0x001f, 0xffff};
	if (fd < 0 || ioctl(fd, FBIOGET_FSCREENINFO, &fix) ||
	    ioctl(fd, FBIOGET_VSCREENINFO, &var)) { perror("fb0"); return 1; }
	printf("fb0 %ux%u virtual=%ux%u stride=%u bytes=%u panstep=%u\n",
	       var.xres, var.yres, var.xres_virtual, var.yres_virtual,
	       fix.line_length, fix.smem_len, fix.ypanstep);
	if (var.xres != 320 || var.yres != 480 || var.bits_per_pixel != 16 ||
	    var.yoffset || var.yres_virtual != 960 || fix.line_length != 640 ||
	    fix.smem_len != 614400 || fix.ypanstep != 480) return 1;
	front = mmap(NULL, fix.smem_len, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
	if (front == MAP_FAILED) { perror("mmap"); return 1; }
	back = front + 320 * 480;
	for (int y = 0; y < 480; y++)
		for (int x = 0; x < 320; x++) back[y * 320 + x] = colors[x / 80];
	var.yoffset = 1;
	if (ioctl(fd, FBIOPAN_DISPLAY, &var) == 0 || errno != EINVAL) goto restore;
	var.yoffset = 480;
	if (ioctl(fd, FBIOPAN_DISPLAY, &var)) { perror("show bars"); goto restore; }
	sleep(2);
	/* Keep the alternating pages visually similar during the timing run. */
	memcpy(back, front, 307200);
	clock_gettime(CLOCK_MONOTONIC, &begin);
	for (; done < 120; done++) {
		if (ioctl(fd, FBIO_WAITFORVSYNC, &crtc)) { perror("wait frame"); break; }
		var.yoffset = (done & 1) ? 480 : 0;
		if (ioctl(fd, FBIOPAN_DISPLAY, &var)) { perror("pan"); break; }
	}
	clock_gettime(CLOCK_MONOTONIC, &end);
	double ms = 1000. * (end.tv_sec - begin.tv_sec) + 1e-6 * (end.tv_nsec - begin.tv_nsec);
	printf("flips=%d elapsed_ms=%.2f\n", done, ms);
	rc = done != 120;
restore:
	var.yoffset = 0;
	for (int retry = 0; retry < 5; retry++) {
		usleep(25000);
		if (!ioctl(fd, FBIOPAN_DISPLAY, &var)) break;
		if (retry == 4) { perror("restore fbcon"); rc = 1; }
	}
	munmap(front, fix.smem_len);
	close(fd);
	return rc;
}
