#ifndef OPENATM_LCD_CLIENT_H
#define OPENATM_LCD_CLIENT_H

#include "openatm-lcd.h"
#include <fcntl.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

struct openatm_lcd_session {
	int fd;
	struct openatm_lcd_mode mode;
	uint8_t *pixels;
	unsigned back_page;
};

enum openatm_panel_rotation {
	OPENATM_PANEL_UNROTATED,
	OPENATM_PANEL_CW,
	OPENATM_PANEL_CCW
};

enum openatm_pixel_format { OPENATM_RGB565, OPENATM_RGBA8888 };

static inline enum openatm_panel_rotation openatm_panel_rotation_for(unsigned width, unsigned height)
{
	if (width == 320 && height == 480)
		return OPENATM_PANEL_CW;
	if (width == 480 && height == 800)
		return OPENATM_PANEL_CCW;
	return OPENATM_PANEL_UNROTATED;
}

/* Fit a landscape frame to the Project X LCD, whose scanout is CCW. */
static inline void openatm_lcd_fit_ccw(uint16_t *dst, unsigned pitch,
				     unsigned panel_w, unsigned panel_h, const void *src,
				     int src_pitch, unsigned src_w, unsigned src_h,
				     enum openatm_pixel_format format)
{
	const uint16_t *src16 = (const uint16_t *)src;
	const uint8_t *rgba = (const uint8_t *)src;
	int columns[480];
	if (!src_w || !src_h || panel_w > sizeof(columns) / sizeof(columns[0]) || pitch < panel_w)
		return;
	unsigned width = panel_h, height = panel_w;
	if (width * src_h > height * src_w)
		width = height * src_w / src_h;
	else
		height = width * src_h / src_w;
	unsigned left = (panel_h - width) / 2, top = (panel_w - height) / 2;
	for (unsigned y = 0; y < height; y++)
		columns[y] = (int)(y * src_h / height) * src_pitch;

	for (unsigned row = 0; row < panel_h; row++) {
		uint16_t *out = dst + row * pitch;
		unsigned x = panel_h - 1 - row;
		if (x < left || x >= left + width) {
			for (unsigned y = 0; y < panel_w; y++) out[y] = 0;
			continue;
		}
		unsigned sx = (x - left) * src_w / width;
		for (unsigned y = 0; y < top; y++) out[y] = 0;
		for (unsigned y = 0; y < height; y++) {
			int i = columns[y] + (int)sx;
			if (format == OPENATM_RGB565) {
				out[top + y] = src16[i];
			} else {
				const uint8_t *p = rgba + 4 * i;
				out[top + y] = (p[0] >> 3) << 11 | (p[1] >> 2) << 5 | (p[2] >> 3);
			}
		}
		for (unsigned y = top + height; y < panel_w; y++) out[y] = 0;
	}
}

static inline void openatm_lcd_close(struct openatm_lcd_session *lcd)
{
	if (lcd->pixels)
		munmap(lcd->pixels, 2 * lcd->mode.page_bytes);
	if (lcd->fd >= 0)
		close(lcd->fd);
	lcd->pixels = NULL;
	lcd->fd = -1;
}

static inline int openatm_lcd_open(struct openatm_lcd_session *lcd, unsigned width, unsigned height)
{
	struct openatm_lcd_mode mode = {width, height, 0, 0};
	lcd->fd = open(OPENATM_LCD_DEVICE, O_RDWR | O_CLOEXEC);
	if (lcd->fd < 0)
		return -1;
	if (ioctl(lcd->fd, OPENATM_LCD_MODE, &mode) == 0) {
		void *pixels = mmap(NULL, 2 * mode.page_bytes, PROT_READ | PROT_WRITE, MAP_SHARED, lcd->fd, 0);
		if (pixels != MAP_FAILED) {
			lcd->mode = mode;
			lcd->pixels = (uint8_t *)pixels;
			lcd->back_page = 0;
			return 0;
		}
	}
	openatm_lcd_close(lcd);
	return -1;
}

static inline uint16_t *openatm_lcd_back(const struct openatm_lcd_session *lcd)
{
	return (uint16_t *)(lcd->pixels + lcd->mode.page_bytes * lcd->back_page);
}

static inline int openatm_lcd_present(struct openatm_lcd_session *lcd, unsigned pixel_exact)
{
	struct openatm_lcd_flip flip = {lcd->back_page, pixel_exact};
	if (ioctl(lcd->fd, OPENATM_LCD_FLIP, &flip))
		return -1;
	lcd->back_page ^= 1;
	return 0;
}

/* RGB565 or XRGB8888 landscape, rotated into the DE layer's panel order. */
static inline void openatm_lcd_blit(struct openatm_lcd_session *lcd, const void *src,
				   unsigned pitch, unsigned width, unsigned height, int rgb565)
{
	const uint16_t *src16 = (const uint16_t *)src;
	const uint32_t *src32 = (const uint32_t *)src;
	uint16_t *dst = openatm_lcd_back(lcd);
	unsigned stride = lcd->mode.stride / 2;

	for (unsigned y = 0; y < height; y += 16) {
		unsigned rows = height - y < 16 ? height - y : 16;
		for (unsigned x = 0; x < width; x++) {
			uint16_t *out = dst + x * stride + height - y - rows;
			for (unsigned row = 0; row < rows; row++) {
				unsigned i = (y + rows - 1 - row) * pitch + x;
				if (rgb565) {
					out[row] = src16[i];
				} else {
					uint32_t p = src32[i];
					out[row] = ((p >> 8) & 0xf800) | ((p >> 5) & 0x07e0) | ((p >> 3) & 0x1f);
				}
			}
		}
	}
}

#endif
