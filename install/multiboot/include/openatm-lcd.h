#ifndef OPENATM_LCD_H
#define OPENATM_LCD_H

#include <linux/ioctl.h>
#include <linux/types.h>

#define OPENATM_LCD_DEVICE "/dev/openatm-lcd"

/* RGB565 in panel order, aligned stride, two buffers in a single mmap. */
struct openatm_lcd_mode {
	__u32 width, height;
	__u32 stride, page_bytes;
};

#define OPENATM_LCD_VIEW_W 424
#define OPENATM_LCD_VIEW_H 318

struct openatm_lcd_flip {
	__u32 page, pixel_exact;
};

/* Pins the active scaled framebuffer until the observer closes its mapping. */
struct openatm_lcd_active {
	struct openatm_lcd_mode mode;
	__u32 base;
};

/* 100 is neutral; gamma affects midtones, contrast pivots around middle gray. */
struct openatm_lcd_colors {
	__u32 gamma, contrast;
};

#define OPENATM_LCD_SATURATION_NEUTRAL 7
#define OPENATM_LCD_SATURATION_MAX 14
#define OPENATM_LCD_TONE_LIMIT 20

struct openatm_lcd_calibration {
	__s32 gamma, contrast; /* 100 is neutral */
	__s32 brightness, lift; /* signed percentage of the signal range */
	__s32 saturation; /* hardware steps, 7 is neutral */
};

#define OPENATM_PANEL_POINTS 16
#define OPENATM_PANEL_VCOM_LIMIT 2
#define OPENATM_PANEL_VRH_LIMIT 1
#define OPENATM_PANEL_GAMMA_LIMIT 2

/* Register steps relative to the panel's board-specific startup sequence. */
struct openatm_lcd_panel_trim {
	__s8 vcom, vrh;
	__s8 gamma[2][OPENATM_PANEL_POINTS]; /* E0, E1 */
};

#define OPENATM_LCD_MODE   _IOWR('L', 0x40, struct openatm_lcd_mode)
#define OPENATM_LCD_FLIP   _IOW('L', 0x41, struct openatm_lcd_flip)
#define OPENATM_LCD_ACTIVE _IOR('L', 0x47, struct openatm_lcd_active)
#define OPENATM_LCD_COLORS _IOW('L', 0x42, struct openatm_lcd_colors)
#define OPENATM_LCD_CALIBRATE _IOW('L', 0x43, struct openatm_lcd_calibration)
#define OPENATM_LCD_PANEL_GET _IOR('L', 0x44, struct openatm_lcd_panel_trim)
#define OPENATM_LCD_PANEL_SET _IOW('L', 0x45, struct openatm_lcd_panel_trim)
#define OPENATM_LCD_CALIBRATION_GET _IOR('L', 0x46, struct openatm_lcd_calibration)

#endif
