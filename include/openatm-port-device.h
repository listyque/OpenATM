#ifndef OPENATM_PORT_DEVICE_H
#define OPENATM_PORT_DEVICE_H

#include "openatm-lcd-client.h"
#include <stdlib.h>
#include <string.h>

static inline unsigned openatm_port_number(const char *variable, unsigned fallback, unsigned maximum)
{
	const char *text = getenv(variable);
	char *end;
	if (!text || *text < '0' || *text > '9')
		return fallback;
	unsigned long number = strtoul(text, &end, 10);
	return *end || number > maximum ? fallback : (unsigned)number;
}

static inline int openatm_port_panel_matches(unsigned width, unsigned height)
{
	return width && height &&
		openatm_port_number("OPENATM_PORT_WIDTH", 0, 16384) == width &&
		openatm_port_number("OPENATM_PORT_HEIGHT", 0, 16384) == height;
}

static inline enum openatm_panel_rotation openatm_port_rotation(unsigned width, unsigned height)
{
	const char *rotation = getenv("OPENATM_PORT_ROTATION");
	if (rotation && openatm_port_panel_matches(width, height)) {
		if (!strcmp(rotation, "cw")) return OPENATM_PANEL_CW;
		if (!strcmp(rotation, "ccw")) return OPENATM_PANEL_CCW;
		if (!strcmp(rotation, "normal")) return OPENATM_PANEL_UNROTATED;
	}
	return openatm_panel_rotation_for(width, height);
}

static inline void openatm_port_fit_rgba565(uint16_t *dst, unsigned pitch,
	unsigned panel_w, unsigned panel_h, enum openatm_panel_rotation rotation,
	const uint8_t *rgba, unsigned src_w, unsigned src_h)
{
	unsigned width = rotation == OPENATM_PANEL_UNROTATED ? panel_w : panel_h;
	unsigned height = rotation == OPENATM_PANEL_UNROTATED ? panel_h : panel_w;
	unsigned fit_w = width, fit_h = height;
	if (width * src_h > height * src_w)
		fit_w = height * src_w / src_h;
	else
		fit_h = width * src_h / src_w;
	unsigned left = (width - fit_w) / 2, top = (height - fit_h) / 2;
	for (unsigned y = 0; y < panel_h; ++y) {
		for (unsigned x = 0; x < panel_w; ++x) {
			unsigned sx = x, sy = y;
			if (rotation == OPENATM_PANEL_CW) { sx = y; sy = panel_w - 1 - x; }
			if (rotation == OPENATM_PANEL_CCW) { sx = panel_h - 1 - y; sy = x; }
			if (sx < left || sx >= left + fit_w || sy < top || sy >= top + fit_h) {
				dst[y * pitch + x] = 0;
				continue;
			}
			sx = (sx - left) * src_w / fit_w;
			sy = (sy - top) * src_h / fit_h;
			const uint8_t *pixel = rgba + 4 * ((src_h - 1 - sy) * src_w + sx);
			dst[y * pitch + x] = (pixel[0] >> 3) << 11 | (pixel[1] >> 2) << 5 | (pixel[2] >> 3);
		}
	}
}

#endif
