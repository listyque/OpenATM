#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/fb.h>
#include <linux/input.h>
#include <linux/reboot.h>
#include <sys/syscall.h>
#include <sys/file.h>
#include <linux/kd.h>
#include <math.h>
#include <sys/statvfs.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <sys/utsname.h>
#include <time.h>
#include <unistd.h>
#include "font8x16.h"
#include "menu-font.h"
#include "menu-font-ru.h"
#include "menu-rgb565.h"
#include "openatm-buttons.h"
#include "../include/openatm-language.h"
#include "../include/openatm-appearance.h"

static struct openatm_language menu_language;

static const char *menu_text(const char *text)
{
    return openatm_message(&menu_language,text);
}

struct menu_surface {
    int width, height, cached_row, cached_theme;
    uint16_t *pixels, *backdrop, *previous, *target;
    uint16_t *settings_preview;
    int settings_preview_theme,settings_preview_width,settings_preview_height;
    struct scroll_layer *scroll;
    unsigned target_revision;
    int fading, prepared_page, prepared_item, rail_cached;
};
static struct menu_surface lcd = {.width=480, .height=320}, hdmi;
static struct menu_surface *canvas = &lcd;
static volatile sig_atomic_t launcher_resumed;

static void handle_continue(int signal_number)
{
    (void)signal_number;
    launcher_resumed=1;
}
#define W (canvas->width)
#define H (canvas->height)
#define back (canvas->pixels)
#define wall (canvas->backdrop)
#define RGB(r, g, b) ((uint16_t)((((r) >> 3) << 11) | (((g) >> 2) << 5) | ((b) >> 3)))

static struct openatm_palette menu_palette;
static int palette_revision;

static uint16_t color565(uint32_t color)
{
    return RGB((color>>16)&255,(color>>8)&255,color&255);
}

static uint16_t menu_ink(void)
{
    return menu_palette.id[0]?color565(menu_palette.ink):RGB(250,252,255);
}

static uint16_t menu_muted(void)
{
    return menu_palette.id[0]?color565(menu_palette.muted):RGB(198,228,245);
}

#define C_BG       RGB(16, 20, 28)
#define C_TOP      RGB(26, 33, 48)
#define C_CARD     RGB(28, 36, 52)
#define C_SEL      RGB(42, 98, 188)
#define C_ACCENT   RGB(82, 182, 255)
#define C_GREEN    RGB(76, 209, 115)
#define C_WARN     RGB(245, 178, 66)
#define C_TEXT     RGB(238, 242, 248)
#define C_DIM      RGB(142, 156, 178)

static int launcher_mode, launcher_input_seen, rotate_panel = 1;
enum { SYSTEM_MENU, INITRAMFS_MENU, WAITING_FOR_SYSTEM };
static int boot_phase, pending_launch;
static struct {
    int delay, period, held;
    int64_t next_ms;
} repeat[8];
static uint16_t *fb_mem;
static int fb_fd = -1, fb_xres = 320, fb_yres = 480, fb_stride16 = 320;
static unsigned fb_pages = 1;
static int fb_present_pending, fb_unblank_pending;
static int evfds[8] = { -1, -1, -1, -1, -1, -1, -1, -1 };
static int vol_cur = 28, bri_cur = 675; /* max vol=40, max bri=900 */

static void fill_rect(int x, int y, int w, int h, uint16_t col)
{
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > W) w = W - x;
    if (y + h > H) h = H - y;
    for (int r = y; r < y + h; r++) {
        uint16_t *row = back + r * W + x;
        for (int c = 0; c < w; c++) row[c] = col;
    }
}

static void draw_str(int x, int y, const char *s, uint16_t fg, int scale)
{
    for (; *s; s++, x += 8 * scale) {
        unsigned char ch = (unsigned char)*s;
        if (ch >= 128) ch = '?';
        const unsigned char *g = font8x16 + ch * 16;
        for (int gy = 0; gy < 16; gy++) {
            unsigned char bits = g[gy];
            if (!bits) continue;
            for (int gx = 0; gx < 8; gx++) {
                if (bits & (0x80 >> gx)) {
                    int px = x + gx * scale, py = y + gy * scale;
                    for (int sy = 0; sy < scale; sy++)
                        for (int sx = 0; sx < scale; sx++)
                            if ((unsigned)(px + sx) < W && (unsigned)(py + sy) < H)
                                back[(py + sy) * W + (px + sx)] = fg;
                }
            }
        }
    }
}

static void settings_to_panel(uint16_t *page);
static void copy_to_lcd(uint16_t *page)
{
    if(lcd.rail_cached==2) {
        settings_to_panel(page);
        return;
    }
    if (rotate_panel) rotate_panel565(page,fb_stride16,back,W,H,0,H,0,W,rotate_panel);
    else for (int y=0;y<H;y++) copy565(page+y*fb_stride16,back+y*W,W);
}

// fbdev has no buffer age. Track changes missed by each physical page
// since its last complete menu frame. A handoff or a full redraw resets it.
enum { TRACKED_PAGES=4 };
static unsigned valid_pages;
static void copy_menu_page(uint16_t *page,unsigned index,const struct scroll_layer *changes);

static void present_menu(const struct scroll_layer *changes)
{
    if(!changes || fb_present_pending) valid_pages=0;
    if (fb_pages==1) {
        copy_to_lcd(fb_mem);
        return;
    }

    fb_present_pending=1;
    if (flock(fb_fd,LOCK_EX|LOCK_NB)<0) { valid_pages=0; return; }
    struct fb_var_screeninfo v;
    if (ioctl(fb_fd,FBIOGET_VSCREENINFO,&v)==0 && !v.xoffset && v.yres==(unsigned)fb_yres &&
        !(v.yoffset%v.yres) && v.yoffset/v.yres<fb_pages) {
        /* SGX may have left any complete page on screen. Prepare the next page before the vblank flip. */
        v.yoffset=((v.yoffset/v.yres+1)%fb_pages)*v.yres;
        v.activate=FB_ACTIVATE_VBL;
        uint16_t *page=fb_mem+(size_t)v.yoffset*fb_stride16;
        if(changes && fb_pages<=TRACKED_PAGES) copy_menu_page(page,v.yoffset/v.yres,changes);
        else copy_to_lcd(page);
        if (ioctl(fb_fd,FBIOPAN_DISPLAY,&v)==0) {
            fb_present_pending=0;
            if(fb_unblank_pending) {
                ioctl(fb_fd,FBIOBLANK,FB_BLANK_UNBLANK);
                fb_unblank_pending=0;
            }
        }
    }
    if(fb_present_pending) valid_pages=0;
    flock(fb_fd,LOCK_UN);
}

static void present(void) { present_menu(NULL); }

static void fb_reinit(void)
{
    valid_pages=0;
    if(fb_pages>1) {
        fb_unblank_pending=1;
        return;
    }
    struct fb_var_screeninfo v;
    if (ioctl(fb_fd, FBIOGET_VSCREENINFO, &v) < 0) { perror("get fb0"); exit(1); }
    ioctl(fb_fd, FBIOBLANK, FB_BLANK_UNBLANK);
    if (!v.xoffset && !v.yoffset) return;
    v.xoffset = v.yoffset = 0;
    for (int attempt = 0; ; attempt++) {
        if (ioctl(fb_fd, FBIOPAN_DISPLAY, &v) == 0) return;
        if (errno != EBUSY || attempt == 4) { perror("select fb0 page zero"); exit(1); }
        usleep(25000);
    }
}

struct volume_keys {
    unsigned down;
    int action;
    int64_t together_ms;
};
static struct volume_keys volume_keys[8];

#include "openatm-menu-axis.h"
static struct menu_axis menu_stick[8][2];
static void open_inputs(int grab)
{
    for (int i = 0; i < 8; i++) {
        if (evfds[i] >= 0) continue;
        char p[32]; snprintf(p, sizeof(p), "/dev/input/event%d", i);
        int fd = open(p, O_RDONLY | O_NONBLOCK);
        if (fd < 0) continue;
        memset(menu_stick[i],0,sizeof menu_stick[i]);
        char name[80] = "";
        if (ioctl(fd, EVIOCGNAME(sizeof(name)), name) < 0 || strstr(name, "onoff")) {
            close(fd);
            continue;
        }
        evfds[i] = fd;
        volume_keys[i] = (struct volume_keys){0};
        if (launcher_mode) {
            unsigned int ms[2];
            repeat[i].held = -1;
            repeat[i].delay = 500;
            repeat[i].period = 66;
            if (ioctl(fd, EVIOCGREP, ms) == 0 && ms[0] && ms[1] && ms[0] <= 60000 && ms[1] <= 60000) {
                repeat[i].delay = 2 * ms[0];
                repeat[i].period = 2 * ms[1];
                fprintf(stderr, "%s repeat %u/%u -> %d/%d ms\n", name, ms[0], ms[1],
                        repeat[i].delay, repeat[i].period);
            }
        }
        (void)grab;
    }
}

static void close_inputs(void)
{
    for (int i = 0; i < 8; i++) {
        if (evfds[i] >= 0) { ioctl(evfds[i], EVIOCGRAB, 0); close(evfds[i]); evfds[i] = -1; }
    }
}

static int read_int_file(const char *path, int dflt)
{
    FILE *f = fopen(path, "r");
    if (!f) return dflt;
    int v = dflt;
    if (fscanf(f, "%d", &v) != 1) v = dflt;
    fclose(f);
    return v;
}

static int free_ram_mb(void)
{
    FILE *f = fopen("/proc/meminfo", "r");
    if (!f) return 0;
    char line[128];
    int free_kb = 0, buf_kb = 0, cached_kb = 0, srecl_kb = 0;
    while (fgets(line, sizeof(line), f)) {
        sscanf(line, "MemFree: %d", &free_kb);
        sscanf(line, "Buffers: %d", &buf_kb);
        sscanf(line, "Cached: %d", &cached_kb);
        sscanf(line, "SReclaimable: %d", &srecl_kb);
    }
    fclose(f);
    return (free_kb + buf_kb + cached_kb + srecl_kb) / 1024;
}

static int total_ram_mb(void)
{
    FILE *f = fopen("/proc/meminfo", "r");
    if (!f) return 0;
    char line[128]; int total_kb = 0;
    while (fgets(line, sizeof(line), f)) if (sscanf(line, "MemTotal: %d", &total_kb) == 1) break;
    fclose(f);
    return total_kb / 1024;
}

static void set_volume(int v)
{
    if (v < 0) v = 0;
    if (v > 40) v = 40;
    vol_cur = v;
    char cmd[96];
    snprintf(cmd, sizeof(cmd), "LD_LIBRARY_PATH=/lib /bin/tinymix 15 %d >/dev/null 2>&1", vol_cur);
    system(cmd);
}

static void set_brightness(int b)
{
    if (b < 90) b = 90;
    if (b > 900) b = 900;
    bri_cur = b;
    FILE *f = fopen("/sys/class/backlight/owl_backlight/brightness", "w");
    if (f) { fprintf(f, "%d\n", bri_cur); fclose(f); }
}

static int led_cur = 0;
static void set_led(int on)
{
    led_cur = on ? 1 : 0;
    FILE *f = fopen("/sys/class/custom/led_control", "w");
    if (f) { fprintf(f, "%d\n", led_cur); fclose(f); }
}

static const char *const cpu_modes[6] = { "stock", "smart", "eco", "balanced", "turbo", "max" };
static const char *const cpu_labels[6] = {
    "STOCK 900M (1.15V)", "SMART 240M-1.26G (UV)", "ECO 240M (1.00V)",
    "BAL 600M (1.03V)", "TURBO 1.20G (OC)", "MAX 1.27G (+41%)"
};
static int cpu_idx = 0;

static void sync_cpu_idx(void)
{
    FILE *f = fopen("/tmp/cpu_profile", "r");
    if (!f) f = fopen("/mnt/sd/linux/cpu_profile", "r");
    if (!f) f = fopen("/mnt/media/linux/cpu_profile", "r");
    if (!f) return;
    char buf[32] = "";
    if (fscanf(f, "%31s", buf) == 1) {
        for (int i = 0; i < 6; i++)
            if (!strcmp(buf, cpu_modes[i])) { cpu_idx = i; break; }
    }
    fclose(f);
}

static void set_cpu_mode(int idx)
{
    cpu_idx = (idx + 6) % 6;
    char cmd[64];
    snprintf(cmd, sizeof(cmd), "/bin/perf-mode %s >/dev/null 2>&1", cpu_modes[cpu_idx]);
    system(cmd);
}

static int64_t monotonic_ms(void);
enum { EV_NONE = 0, EV_UP, EV_DOWN, EV_LEFT, EV_RIGHT, EV_A, EV_B, EV_X, EV_TAB_PREV, EV_TAB_NEXT, EV_EXIT, EV_TEST, EV_POWER_HOLD, EV_POWER_SHORT };
static int testing_pad, axis_seen[4], axes[4], pad_min[4], pad_max[4];
static unsigned char held[8][KEY_MAX+1], tested[KEY_MAX+1];
static int64_t pad_back_since;
#define PAD_BACK_HOLD_MS 600
#define PAD_FRAME_MS 16
static int64_t pwr_down_ms;
static int pwr_hold_fired;
#define POWER_HOLD_MS 1500

static void begin_pad_test(void)
{
    memset(volume_keys, 0, sizeof(volume_keys));
    pad_back_since=0;
    static const int code[]={ABS_X,ABS_Y,ABS_RX,ABS_RY};
    memset(held,0,sizeof(held)); memset(tested,0,sizeof(tested)); memset(axis_seen,0,sizeof(axis_seen));
    for(int d=0;d<8;d++) {
        if(evfds[d]<0) continue;
        unsigned char supported[(ABS_MAX+8)/8]={0};
        if(ioctl(evfds[d],EVIOCGBIT(EV_ABS,sizeof(supported)),supported)<0) continue;
        for(int i=0;i<4;i++) {
            struct input_absinfo a;
            if((supported[code[i]/8] & (1u<<(code[i]%8))) && ioctl(evfds[d],EVIOCGABS(code[i]),&a)==0) {
                axes[i]=a.value; axis_seen[i]=1; pad_min[i]=a.minimum; pad_max[i]=a.maximum;
            }
        }
    }
}

static int pad_event(int slot, const struct input_event *e)
{
    if (e->type == EV_KEY && e->code <= KEY_MAX) {
        int down = e->value != 0;
        if (held[slot][e->code] == down) return EV_NONE;
        held[slot][e->code] = down;
        tested[e->code] |= down;
        if (e->code == OPENATM_BUTTON_B || e->code == BTN_EAST)
            pad_back_since = down ? monotonic_ms() : 0;
        if (down && (e->code == KEY_ESC || e->code == KEY_EXIT ||
                     ((e->code == BTN_THUMBL || e->code == BTN_THUMBR) &&
                      held[slot][BTN_THUMBL] && held[slot][BTN_THUMBR])))
            return EV_B;
        if (down && (e->code == KEY_F2 || (held[slot][BTN_SELECT] && held[slot][BTN_START])))
            begin_pad_test();
        return EV_TEST;
    }
    if (e->type == EV_ABS && e->code <= ABS_RY) {
        int a = e->code == ABS_X ? 0 : e->code == ABS_Y ? 1 :
                e->code == ABS_RX ? 2 : e->code == ABS_RY ? 3 : -1;
        if (a >= 0 && (!axis_seen[a] || axes[a] != e->value)) {
            axes[a] = e->value; axis_seen[a] = 1; return EV_TEST;
        }
    }
    return EV_NONE;
}

static int menu_accept_key(int slot, const struct input_event *ev)
{
    int64_t ms = (int64_t)ev->input_event_sec * 1000 + ev->input_event_usec / 1000;
    if (ev->value == 1) {
        repeat[slot].held = ev->code;
        repeat[slot].next_ms = ms + repeat[slot].delay;
        return 1;
    }
    if (ev->value == 0 && ev->code == repeat[slot].held) repeat[slot].held = -1;
    if (ev->value != 2 || ev->code != repeat[slot].held || ms < repeat[slot].next_ms)
        return 0;
    if (ev->code != KEY_UP && ev->code != KEY_DOWN && ev->code != KEY_LEFT && ev->code != KEY_RIGHT)
        return 0;
    repeat[slot].next_ms = ms + repeat[slot].period - (ms - repeat[slot].next_ms) % repeat[slot].period;
    return 1;
}

static void wait_power_release(void)
{
    for (int waited = 0; waited < 5000 && pwr_down_ms > 0; waited += 25) {
        struct pollfd p[8];
        int nfd = 0;
        for (int i = 0; i < 8; i++)
            if (evfds[i] >= 0) { p[nfd].fd = evfds[i]; p[nfd].events = POLLIN; nfd++; }
        if (nfd > 0 && poll(p, nfd, 25) > 0) {
            for (int k = 0; k < nfd; k++) {
                struct input_event ev[8];
                if (!p[k].revents) continue;
                int n = read(p[k].fd, ev, sizeof(ev));
                for (int j = 0; j < n / (int)sizeof(ev[0]); j++)
                    if (ev[j].type == EV_KEY && ev[j].code == KEY_POWER && ev[j].value == 0)
                        pwr_down_ms = 0;
            }
        } else if (nfd == 0) {
            usleep(25000);
        }
        int pstat = -1;
        for (int idx = 0; idx < 8 && pstat < 0; idx++) {
            char sp[64];
            snprintf(sp, sizeof(sp), "/sys/class/input/input%d/powerkey_status", idx);
            FILE *f = fopen(sp, "r");
            if (f) { if (fscanf(f, "%d", &pstat) != 1) pstat = -1; fclose(f); }
        }
        if (pstat == 0) pwr_down_ms = 0;
    }
    pwr_down_ms = 0;
    pwr_hold_fired = 0;
    usleep(120000);
}

/* Decide on release so a chord never changes the volume. Count only the
 * interval for which both keys on this input device were held together. */
static int launcher_volume_event(int slot, const struct input_event *ev)
{
    struct volume_keys *keys = &volume_keys[slot];
    unsigned bit = ev->code == KEY_VOLUMEUP ? 1u : 2u;
    int64_t ms = (int64_t)ev->input_event_sec * 1000 + ev->input_event_usec / 1000;
    if (ev->value == 1 && !(keys->down & bit)) {
        keys->down |= bit;
        if (keys->down == 3) {
            keys->together_ms = ms;
            if (!keys->action) keys->action = EV_POWER_SHORT;
        }
    } else if (ev->value == 0 && (keys->down & bit)) {
        if (keys->down == 3 && ms - keys->together_ms >= POWER_HOLD_MS)
            keys->action = EV_POWER_HOLD;
        keys->down &= ~bit;
        if (!keys->down) {
            int action = keys->action;
            keys->action = EV_NONE;
            if (!action) {
                if (access("/tmp/openatm-volume-managed", F_OK)) set_volume(vol_cur + (bit == 1 ? 4 : -4));
            }
            else fprintf(stderr, "volume chord: %s\n", action == EV_POWER_HOLD ? "power off" : "select Power Off");
            return action;
        }
    }
    return EV_NONE;
}

static int poll_ui_event(int timeout_ms)
{
    open_inputs(1);
    struct pollfd p[8]; int nfd = 0, map[8];
    for (int i = 0; i < 8; i++) if (evfds[i] >= 0) { p[nfd].fd = evfds[i]; p[nfd].events = POLLIN; map[nfd++] = i; }
    if (pwr_down_ms > 0 && !pwr_hold_fired && (timeout_ms < 0 || timeout_ms > 50))
        timeout_ms = 50;
    if (testing_pad && pad_back_since > 0) {
        int64_t left=PAD_BACK_HOLD_MS-(monotonic_ms()-pad_back_since);
        if (left <= 0) { pad_back_since=0; return EV_B; }
        if (timeout_ms < 0 || timeout_ms > left) timeout_ms=(int)left;
    }
    if(!testing_pad) for(int i=0;i<nfd;i++) for(int a=0;a<2;a++) {
        struct menu_axis *axis=&menu_stick[map[i]][a];
        if(axis->dir && (timeout_ms<0 || timeout_ms>30)) timeout_ms=30;
    }
    int pr = nfd > 0 ? poll(p, nfd, timeout_ms) : 0;
    int pad_changed=0;
    for (int k = 0; pr > 0 && k < nfd; k++) {
        if (!p[k].revents) continue;
        /* Keep later menu actions queued. In Controls, coalesce a batch of axis events. */
        struct input_event ev[32];
        int n = read(p[k].fd, ev, testing_pad ? sizeof(ev) : sizeof(ev[0]));
        if (n <= 0) { if (errno != EAGAIN) { close(evfds[map[k]]); evfds[map[k]] = -1; } continue; }
        for (int j = 0; j < n / (int)sizeof(ev[0]); j++) {
            if (launcher_mode && ev[j].type==EV_KEY && ev[j].value==1)
                launcher_input_seen=1;
            if (ev[j].type == EV_KEY && ev[j].code == KEY_POWER) {
                if (ev[j].value == 1) {
                    if (!pwr_down_ms) { pwr_down_ms = monotonic_ms(); pwr_hold_fired = 0; }
                } else if (ev[j].value == 0 && pwr_down_ms > 0) {
                    long long held_ms = (long long)(monotonic_ms() - pwr_down_ms);
                    pwr_down_ms = 0;
                    if (!pwr_hold_fired) {
                        printf("power=short ms=%lld\n", held_ms);
                        fflush(stdout);
                        if (launcher_mode && !testing_pad) return EV_POWER_SHORT;
                    }
                    pwr_hold_fired = 0;
                }
                if (!testing_pad) continue;
            }
            if (testing_pad) {
                int action=pad_event(map[k], &ev[j]);
                if (action==EV_B) return EV_B;
                pad_changed |= action==EV_TEST;
                continue;
            }
            if (launcher_mode && ev[j].type == EV_KEY &&
                (ev[j].code == KEY_VOLUMEUP || ev[j].code == KEY_VOLUMEDOWN))
                return launcher_volume_event(map[k], &ev[j]);
            if (ev[j].type == EV_KEY && (launcher_mode ? menu_accept_key(map[k], &ev[j]) : ev[j].value >= 1)) {
                switch (ev[j].code) {
                case 103: return EV_UP;
                case 108: return EV_DOWN;
                case 105: return EV_LEFT;
                case 106: return EV_RIGHT;
                case OPENATM_BUTTON_A: case BTN_SOUTH: case KEY_ENTER: case BTN_START: return EV_A;
                case OPENATM_BUTTON_B: case BTN_EAST: case KEY_ESC: return EV_B;
                case 139: case KEY_X: return EV_X;
                case 412: case 312: return EV_TAB_PREV;   /* L1 / L2 */
                case 407: case 313: return EV_TAB_NEXT;   /* R1 / R2 */
                case 115: set_volume(vol_cur + 4); return EV_NONE;
                case 114: set_volume(vol_cur - 4); return EV_NONE;
                case 174: return EV_EXIT;
                }
            } else if(ev[j].type==EV_ABS && ev[j].code<=ABS_Y) {
                unsigned a=ev[j].code;
                int key=axis_move(&menu_stick[map[k]][a],p[k].fd,a,ev[j].value,monotonic_ms());
                if(key) return key==KEY_UP?EV_UP:key==KEY_DOWN?EV_DOWN:key==KEY_LEFT?EV_LEFT:EV_RIGHT;
            }
        }
    }
    if(!testing_pad) for(int i=0;i<nfd;i++) for(int a=0;a<2;a++) {
        int key=axis_repeat(&menu_stick[map[i]][a],a,monotonic_ms());
        if(key) return key==KEY_UP?EV_UP:key==KEY_DOWN?EV_DOWN:key==KEY_LEFT?EV_LEFT:EV_RIGHT;
    }
    if (pwr_down_ms > 0 && !pwr_hold_fired && (monotonic_ms() - pwr_down_ms) >= POWER_HOLD_MS) {
        pwr_hold_fired = 1;
        return EV_POWER_HOLD;
    }
    if (testing_pad && pad_back_since > 0 && monotonic_ms()-pad_back_since >= PAD_BACK_HOLD_MS) {
        pad_back_since=0;
        return EV_B;
    }
    return pad_changed ? EV_TEST : EV_NONE;
}

static void run_external(const char *cmd)
{
    close_inputs();
    fill_rect(0, 0, W, H, 0);
    present();
    system(cmd);
    fb_reinit();
    open_inputs(1);
}

/* --- Mode 2: Graphical Desktop & Game Launcher --- */
struct entry { char label[64]; char path[256]; int is_dir; const char *core; };
static struct entry games[256];
static int ngames = 0;
static char cur_dir[256] = "";

static const char *core_for_ext(const char *name, off_t sz)
{
    const char *dot = strrchr(name, '.');
    if (!dot) return NULL;
    if (!strcasecmp(dot, ".nes") || !strcasecmp(dot, ".fds")) return "fceumm_libretro.so";
    if (!strcasecmp(dot, ".gb") || !strcasecmp(dot, ".gbc")) return "gambatte_libretro.so";
    if (!strcasecmp(dot, ".gba")) return "gpsp_libretro.so";
    if (!strcasecmp(dot, ".sfc") || !strcasecmp(dot, ".smc")) return "snes9x2005_libretro.so";
    if (!strcasecmp(dot, ".pbp") || !strcasecmp(dot, ".cue") ||
        !strcasecmp(dot, ".iso") || !strcasecmp(dot, ".img") || !strcasecmp(dot, ".chd"))
        return "pcsx_rearmed_libretro.so";
    if (!strcasecmp(dot, ".bin"))
        return sz >= 8 * 1024 * 1024 ? "pcsx_rearmed_libretro.so" : "picodrive_libretro.so";
    if (!strcasecmp(dot, ".md") || !strcasecmp(dot, ".gen") || !strcasecmp(dot, ".smd"))
        return "picodrive_libretro.so";
    if (!strcasecmp(dot, ".zip")) return "fbalpha2012_libretro.so";
    return NULL;
}

static const char *find_core_path(const char *so_name, char *buf, size_t sz)
{
    static const char *dirs[] = {
        "/mnt/sd/onion/cores",
        "/mnt/media/linux/onion/cores",
        "/alpine/usr/lib/libretro",
        "/usr/lib/libretro",
        "/lib/libretro"
    };
    for (size_t i = 0; i < sizeof(dirs) / sizeof(dirs[0]); i++) {
        snprintf(buf, sz, "%s/%s", dirs[i], so_name);
        if (access(buf, R_OK) == 0) return buf;
    }
    return NULL;
}

static int nand_games_mounted(void)
{
    struct stat st;
    return stat("/mnt/sd/game", &st) == 0 || stat("/mnt/udisk/game", &st) == 0 || stat("/mnt/media/game", &st) == 0;
}

static void scan_games(void)
{
    ngames = 0;
    if (!cur_dir[0]) {
        strcpy(games[ngames].label, "* Play 2048 (Built-in Libretro)");
        strcpy(games[ngames].path, ":2048");
        games[ngames].core = "2048_libretro.so";
        ngames++;
        if (!nand_games_mounted()) {
            strcpy(games[ngames].label, "+ Mount MicroSD Card (/mnt/sd)");
            strcpy(games[ngames].path, ":mount_nand");
            ngames++;
        } else {
            static const char *roots[][2] = {
                { "[SD]    /mnt/sd/game",    "/mnt/sd/game" },
                { "[UDISK] /mnt/udisk/game", "/mnt/udisk/game" },
                { "[MEDIA] /mnt/media/game", "/mnt/media/game" },
            };
            for (int i = 0; i < 3; i++) {
                struct stat st;
                if (stat(roots[i][1], &st) == 0 && S_ISDIR(st.st_mode)) {
                    strcpy(games[ngames].label, roots[i][0]);
                    strcpy(games[ngames].path, roots[i][1]);
                    games[ngames].is_dir = 1;
                    ngames++;
                }
            }
        }
        return;
    }

    strcpy(games[ngames].label, "[..] Parent Directory");
    strcpy(games[ngames].path, ":up");
    games[ngames++].is_dir = 1;

    DIR *d = opendir(cur_dir);
    if (!d) return;
    struct dirent *de;
    while ((de = readdir(d)) && ngames < 255) {
        if (de->d_name[0] == '.') continue;
        char full[256];
        snprintf(full, sizeof(full), "%s/%s", cur_dir, de->d_name);
        struct stat st;
        if (stat(full, &st) != 0) continue;
        if (S_ISDIR(st.st_mode)) {
            snprintf(games[ngames].label, sizeof(games[ngames].label), "[DIR] %.56s", de->d_name);
            strncpy(games[ngames].path, full, sizeof(games[ngames].path) - 1);
            games[ngames++].is_dir = 1;
        } else {
            const char *core = core_for_ext(de->d_name, st.st_size);
            if (!core) continue;
            snprintf(games[ngames].label, sizeof(games[ngames].label), "      %.56s", de->d_name);
            strncpy(games[ngames].path, full, sizeof(games[ngames].path) - 1);
            games[ngames].is_dir = 0;
            games[ngames++].core = core;
        }
    }
    closedir(d);
}

static void launch_libretro(const char *core_so, const char *rom_path)
{
    char cpath[128], cmd[512];
    if (!find_core_path(core_so, cpath, sizeof(cpath))) {
        run_external("/bin/fbterm -x 't:' -- /bin/sh -c 'echo Core not unpacked yet - open Apps -> Unpack Alpine Bundle first; sleep 3'");
        return;
    }
    const char *runner = access("/alpine/bin/xgbretro", X_OK) == 0 ?
        "chroot /alpine /bin/xgbretro" : "LD_LIBRARY_PATH=/usr/lib:/alpine/usr/lib:/alpine/lib:/lib /bin/xgbretro";
    if (rom_path && rom_path[0])
        snprintf(cmd, sizeof(cmd), "LD_LIBRARY_PATH=/lib /bin/tinymix 35 1 >/dev/null 2>&1; %s '%s' \"%s\"; LD_LIBRARY_PATH=/lib /bin/tinymix 35 0 >/dev/null 2>&1", runner, cpath, rom_path);
    else
        snprintf(cmd, sizeof(cmd), "LD_LIBRARY_PATH=/lib /bin/tinymix 35 1 >/dev/null 2>&1; %s '%s'; LD_LIBRARY_PATH=/lib /bin/tinymix 35 0 >/dev/null 2>&1", runner, cpath);
    run_external(cmd);
}

static void run_shell_ui(void)
{
    static const char *tabs[3] = { "GAMES", "LINUX APPS", "SYSTEM" };
    static const char *apps[][2] = {
        { "HDMI Linux Desktop 720p@60 (Fast, LCD Off)", "/bin/boot-desktop 720p" },
        { "HDMI Linux Desktop 1080p@60 (FullHD Max)",   "/bin/boot-desktop 1080p" },
        { ">_ Open Terminal (Alpine ash / fbterm)",     ":term" },
        { "Top / Process Monitor (htop)",               ":htop" },
        { "Text Editor (nano / vi)",                    ":nano" },
        { "Button & Analog Stick Tester",               "/bin/fbterm -1 -x 't:' -- /bin/hwtest buttons 15" },
        { "Play Speaker Audio Test Chime",              "LD_LIBRARY_PATH=/lib /bin/tinymix 35 1 >/dev/null 2>&1; /bin/hwtest sound 0; LD_LIBRARY_PATH=/lib /bin/tinymix 35 0 >/dev/null 2>&1" },
    };
    int tab = 0, sel[3] = { 0, 0, 0 }, scroll[3] = { 0, 0, 0 };
    bri_cur = read_int_file("/sys/class/backlight/owl_backlight/brightness", 675);
    sync_cpu_idx();
    scan_games();

    for (;;) {
        fill_rect(0, 0, W, H, C_BG);
        fill_rect(0, 0, W, 30, C_TOP);

        for (int t = 0; t < 3; t++) {
            int tx = 8 + t * 98;
            if (t == tab) fill_rect(tx, 4, 92, 22, C_SEL);
            draw_str(tx + 8, 7, tabs[t], t == tab ? C_TEXT : C_DIM, 1);
        }
        int bat = read_int_file("/sys/class/power_supply/battery/capacity", -1);
        char stat_str[40];
        if (bat >= 0) snprintf(stat_str, sizeof(stat_str), "%dMB %d%% V%d", free_ram_mb(), bat, vol_cur);
        else          snprintf(stat_str, sizeof(stat_str), "%dMB free V%d", free_ram_mb(), vol_cur);
        draw_str(W - (int)strlen(stat_str) * 8 - 8, 7, stat_str, C_GREEN, 1);

        int count = tab == 0 ? ngames : (tab == 1 ? 7 : 9);
        if (sel[tab] >= count) sel[tab] = count > 0 ? count - 1 : 0;
        if (sel[tab] < scroll[tab]) scroll[tab] = sel[tab];
        if (sel[tab] >= scroll[tab] + 7) scroll[tab] = sel[tab] - 6;

        for (int row = 0; row < 7 && scroll[tab] + row < count; row++) {
            int idx = scroll[tab] + row;
            int y = 38 + row * 35;
            fill_rect(10, y, W - 20, 31, idx == sel[tab] ? C_SEL : C_CARD);
            if (idx == sel[tab]) fill_rect(10, y, 4, 31, C_ACCENT);
            char line[64];
            if (tab == 0) {
                snprintf(line, sizeof(line), "%.56s", games[idx].label);
            } else if (tab == 1) {
                snprintf(line, sizeof(line), "%s", apps[idx][0]);
            } else {
                if (idx == 0) snprintf(line, sizeof(line), "CPU Profile:     < %s >", cpu_labels[cpu_idx]);
                if (idx == 1) snprintf(line, sizeof(line), "Backlight Brightness:  < %d%% >", bri_cur * 100 / 900);
                if (idx == 2) snprintf(line, sizeof(line), "Speaker Volume:        < %d%% >", vol_cur * 100 / 40);
                if (idx == 3) snprintf(line, sizeof(line), "Blue Power LED:        < %s >", led_cur ? "ON" : "OFF");
                if (idx == 4) snprintf(line, sizeof(line), "Switch to SuperX CFW (RetroArch)");
                if (idx == 5) snprintf(line, sizeof(line), "Switch to Stock XGB35 OS (480x320)");
                if (idx == 6) snprintf(line, sizeof(line), "USB Disks -> Windows PC (SD + NAND)");
                if (idx == 7) snprintf(line, sizeof(line), "Reboot to ADFU USB Mode");
                if (idx == 8) snprintf(line, sizeof(line), "Power Off Console");
            }
            draw_str(22, y + 7, line, C_TEXT, 1);
        }

        fill_rect(0, H - 26, W, 26, C_TOP);
        draw_str(10, H - 21, "[L1/R1] Tab  [A] Open  [B] Back  [VOL+/-] Sound", C_DIM, 1);
        present();

        int ev = poll_ui_event(1000);
        if (ev == EV_POWER_HOLD) {
            printf("power=hold_poweroff\n");
            fflush(stdout);
            wait_power_release();
            close_inputs();
            if (access("/bin/openatm-start", R_OK) == 0)
                execl("/bin/sh", "sh", "/bin/openatm-start", "6", NULL);
            execl("/bin/xgbpowerd", "xgbpowerd", "--off", NULL);
        }
        if (ev == EV_EXIT && getenv("OPENATM_RETURN")) { close_inputs(); return; }
        if (ev == EV_TAB_PREV) tab = (tab + 2) % 3;
        else if (ev == EV_TAB_NEXT) tab = (tab + 1) % 3;
        else if (ev == EV_UP && count > 0) sel[tab] = (sel[tab] + count - 1) % count;
        else if (ev == EV_DOWN && count > 0) sel[tab] = (sel[tab] + 1) % count;
        else if (ev == EV_LEFT && tab == 2) {
            if (sel[2] == 0) set_cpu_mode(cpu_idx - 1);
            if (sel[2] == 1) set_brightness(bri_cur - 90);
            if (sel[2] == 2) set_volume(vol_cur - 4);
            if (sel[2] == 3) set_led(!led_cur);
        } else if (ev == EV_RIGHT && tab == 2) {
            if (sel[2] == 0) set_cpu_mode(cpu_idx + 1);
            if (sel[2] == 1) set_brightness(bri_cur + 90);
            if (sel[2] == 2) set_volume(vol_cur + 4);
            if (sel[2] == 3) set_led(!led_cur);
        } else if (ev == EV_LEFT) tab = (tab + 2) % 3;
        else if (ev == EV_RIGHT) tab = (tab + 1) % 3;
        else if (ev == EV_B && tab == 0 && cur_dir[0]) {
            char *slash = strrchr(cur_dir, '/');
            if (slash && strcmp(cur_dir, "/mnt/udisk/game") && strcmp(cur_dir, "/mnt/media/game") && strcmp(cur_dir, "/mnt/sd/game"))
                *slash = 0;
            else
                cur_dir[0] = 0;
            sel[0] = scroll[0] = 0;
            scan_games();
        } else if (ev == EV_A && count > 0) {
            if (tab == 0) {
                struct entry *g = &games[sel[0]];
                if (!strcmp(g->path, ":2048")) launch_libretro("2048_libretro.so", NULL);
                else if (!strcmp(g->path, ":mount_nand")) {
                    run_external("/bin/mount-games");
                    scan_games();
                } else if (!strcmp(g->path, ":up")) {
                    char *slash = strrchr(cur_dir, '/');
                    if (slash && strcmp(cur_dir, "/mnt/udisk/game") && strcmp(cur_dir, "/mnt/media/game") && strcmp(cur_dir, "/mnt/sd/game"))
                        *slash = 0;
                    else
                        cur_dir[0] = 0;
                    sel[0] = scroll[0] = 0;
                    scan_games();
                } else if (g->is_dir) {
                    strncpy(cur_dir, g->path, sizeof(cur_dir) - 1);
                    sel[0] = scroll[0] = 0;
                    scan_games();
                } else if (g->core) {
                    launch_libretro(g->core, g->path);
                }
            } else if (tab == 1) {
                const char *act = apps[sel[1]][1];
                if (!strcmp(act, ":term")) {
                    if (access("/alpine/bin/ash", X_OK) == 0)
                        run_external("/bin/fbterm -1 -x 't:' -x 'umon->state' -- chroot /alpine /bin/ash -l");
                    else
                        run_external("/bin/fbterm -1 -x 't:' -x 'umon->state' -- /bin/sh -i");
                } else if (!strcmp(act, ":htop")) {
                    if (access("/alpine/usr/bin/htop", X_OK) == 0)
                        run_external("/bin/fbterm -1 -x 't:' -- chroot /alpine /usr/bin/htop");
                    else
                        run_external("/bin/fbterm -1 -x 't:' -- /bin/busybox top");
                } else if (!strcmp(act, ":nano")) {
                    if (access("/alpine/usr/bin/nano", X_OK) == 0)
                        run_external("/bin/fbterm -1 -x 't:' -- chroot /alpine /usr/bin/nano /root/notes.txt");
                    else
                        run_external("/bin/fbterm -1 -x 't:' -- /bin/busybox vi /tmp/notes.txt");
                } else {
                    run_external(act);
                }
            } else if (tab == 2) {
                if (sel[2] == 0) set_cpu_mode(cpu_idx + 1);
                if (sel[2] == 1) set_brightness(bri_cur >= 900 ? 180 : bri_cur + 180);
                if (sel[2] == 2) set_volume(vol_cur >= 40 ? 8 : vol_cur + 8);
                if (sel[2] == 3) set_led(!led_cur);
                if (sel[2] == 4) { close_inputs(); execl("/bin/boot-superx", "boot-superx", NULL); open_inputs(1); }
                if (sel[2] == 5) { close_inputs(); execl("/bin/boot-stock", "boot-stock", NULL); open_inputs(1); }
                if (sel[2] == 6) { run_external("/bin/usb-mode pc-disks"); scan_games(); }
                if (sel[2] == 7) { close_inputs(); execl("/bin/reboot-adfu", "reboot-adfu", NULL); }
                if (sel[2] == 8) { close_inputs(); execl("/bin/xgbpowerd", "xgbpowerd", "--off", NULL); }
            }
        }
    }
}

static int smaller(int a, int b) { return a < b ? a : b; }

static unsigned next_menu_char(const char **text)
{
    const unsigned char *s=(const unsigned char *)*text;
    unsigned c=*s++;
    if(c>=0xc2 && c<=0xf4) {
        int extra=c<0xe0 ? 1 : c<0xf0 ? 2 : 3;
        c&=(1u<<(6-extra))-1;
        while(extra && (*s&0xc0)==0x80) {
            c=(c<<6)|(*s++&0x3f);
            extra--;
        }
        if(extra) c='?';
    }
    *text=(const char *)s;
    return c;
}

static uint16_t mix565(uint16_t base, uint16_t light, int a);

struct face {
    const struct menu_glyph *glyphs;
    const unsigned char *pixels;
    const struct menu_glyph *russian;
    const unsigned char *russian_pixels;
    float density;
};

#define MENU_FACE(name, density) {name##_glyphs,name##_pixels,name##_ru_glyphs,name##_ru_pixels,density}
enum { FACE_REGULAR, FACE_TITLE, FACE_MEDIUM };
static const struct face *menu_face(float scale, int role)
{
    static const struct face faces[][3] = {
        {MENU_FACE(body,1),MENU_FACE(title,1),MENU_FACE(medium,1)},
        {MENU_FACE(body_hd,22.f/14),MENU_FACE(title_hd,32.f/25),MENU_FACE(medium_hd,22.f/14)},
        {MENU_FACE(body_fhd,3),MENU_FACE(title_fhd,68.f/25),MENU_FACE(medium_fhd,3)}
    };
    return &faces[scale<=1 ? 0 : scale<=1.8f ? 1 : 2][role];
}
#undef MENU_FACE

static const struct menu_glyph *menu_glyph(const struct face *face,unsigned ch,const unsigned char **pixels)
{
    if(ch==0x2013 || ch==0x2014) ch=45;
    if(ch>=0x2190 && ch<=0x2194) { *pixels=face->pixels; return &face->glyphs[95+ch-0x2190]; }
    if(ch==0x401 || ch==0x451 || (ch>=0x410 && ch<=0x44f)) {
        *pixels=face->russian_pixels;
        return &face->russian[ch==0x401 ? 64 : ch==0x451 ? 65 : ch-0x410];
    }
    *pixels=face->pixels;
    return &face->glyphs[(ch>=32 && ch<=126 ? ch : '?')-32];
}

static int glyph_advance(const struct face *f, unsigned ch, float scale)
{
    const unsigned char *pixels;
    return (int)(menu_glyph(f,ch,&pixels)->advance*scale/f->density+.5f);
}

static int label_width_raw(const char *s, float scale)
{
    const struct face *face=menu_face(scale,0);
    int width=0;
    while(*s) width+=glyph_advance(face,next_menu_char(&s),scale);
    return width;
}

static int label_width(const char *s,float scale)
{
    return label_width_raw(menu_text(s),scale);
}

static int coverage(const unsigned char *mask, int i)
{
    return (i&1) ? mask[i/2]&15 : mask[i/2]>>4;
}

/* When baking a menu row, retain coverage and which of its two inks it uses. */
static uint8_t *row_ink;
static int kit_alpha=32,kit_clip_left,kit_clip_right;
static inline void paint_mask(int x,int y,int alpha,uint16_t color)
{
    if(kit_clip_right && (x<kit_clip_left || x>=kit_clip_right)) return;
    if(kit_alpha<32) alpha=(alpha*kit_alpha+16)>>5;
    if (row_ink) {
        uint8_t *p=row_ink+y*W+x;
        int weight=(32*alpha+7)/15;
        if (*p) weight+=((32-weight)*(*p&63))/32;
        *p=weight | (color==RGB(250,252,255)?64:0);
    } else {
        uint16_t *pixel=back+y*W+x;
        *pixel=alpha==15?color:mix565(*pixel,color,(32*alpha+7)/15);
    }
}

/* Place an antialiased coverage mask directly on the destination pixel grid. */
static void draw_mask(const unsigned char *mask, int sw, int sh, int x, int y,
                      int dw, int dh, uint16_t color, int top, int end)
{
    if (!dw || !dh || !sw || !sh) return;
    if (top<0) top=0;
    if (end>H) end=H;
    if (dw==sw && dh==sh) {
        int left=x<0?-x:0, right=smaller(dw,W-x);
        for(int j=y<top?top-y:0;j<dh && y+j<end;j++)
            for(int i=left;i<right;i++) {
                int a=coverage(mask,j*sw+i);
                if(a) paint_mask(x+i,y+j,a,color);
            }
        return;
    }
    int xstep=sw*65536/dw, ystep=sh*65536/dh;
    for (int j=0;j<dh;j++) {
        if (y+j<top || y+j>=end) continue;
        int v=j*ystep+(ystep-65536)/2;
        if(v<0) v=0;
        int row=(v>>16)*sw, row2=smaller((v>>16)+1,sh-1)*sw, fy=(v>>8)&255;
        for(int i=0;i<dw;i++) {
            if ((unsigned)(x+i)>=(unsigned)W) continue;
            int u=i*xstep+(xstep-65536)/2;
            if(u<0) u=0;
            int col=u>>16, a=coverage(mask,row+col);
            if (dw!=sw || dh!=sh) {
                int col2=smaller(col+1,sw-1), fx=(u>>8)&255;
                int hi=a*(256-fx)+coverage(mask,row+col2)*fx;
                int lo=coverage(mask,row2+col)*(256-fx)+coverage(mask,row2+col2)*fx;
                a=(hi*(256-fy)+lo*fy+32768)>>16;
            }
            if(a) paint_mask(x+i,y+j,a,color);
        }
    }
}

static void menu_label_raw(int x,int y,const char *s,uint16_t color,float scale,int title,int top,int end)
{
    const struct face *f=menu_face(scale,title);
    float ratio=scale/f->density;
    while(*s) {
        const unsigned char *pixels;
        const struct menu_glyph *g=menu_glyph(f,next_menu_char(&s),&pixels);
        // Both edges are relative to the line origin. Rounding the height
        // separately moved B, h and k a pixel below e and n at 2/3 scale.
        int upper=(int)roundf(g->y*ratio);
        int lower=(int)roundf((g->y+g->h)*ratio);
        draw_mask(pixels+g->offset,g->w,g->h,x+(int)roundf(g->x*ratio),y+upper,
                  (int)(g->w*ratio+.5f),lower-upper,color,top,end);
        x+=(int)(g->advance*ratio+.5f);
    }
}

static void menu_label_clipped(int x,int y,const char *s,uint16_t color,float scale,int title,int top,int end)
{
    menu_label_raw(x,y,menu_text(s),color,scale,title,top,end);
}

static void menu_label(int x,int y,const char *s,uint16_t color,float scale,int title)
{
    menu_label_clipped(x,y,s,color,scale,title,0,H);
}

struct boot_target { const char *name, *detail; int code; const char *description; };
#include "launcher-board.h"

#define NTARGETS ((int)(sizeof(targets) / sizeof(targets[0])))
static const struct boot_target settings_target={"Settings", "Display, performance, time", -3,
    "Adjust display and performance, set the date and time, run benchmarks, inspect the system and test the controls."};
#define SD_BOOT_HELPER "/bin/project-x-boot-image"
#define SD_BOOT_DIRECTORY "/mnt/microsd/openatm/images"
#define SD_BOOT_CODE 1000
#define RETRO_CODE 90
#define RETRO_SHORTCUT "/mnt/microsd/Roms/PORTS/OpenATM LCD Demo.sh"
static const struct boot_target retro_target={"OpenATM Retro Launcher","microSD",RETRO_CODE,
    "Open the local OpenATM application launcher."};
static const struct boot_target *menu_targets[NTARGETS+1];
static struct boot_target *sd_targets;
static int builtin_count, sd_count, menu_count;

static const struct boot_target *target_at(int index)
{
    if(index<builtin_count) return menu_targets[index];
    index-=builtin_count;
    return index<sd_count ? &sd_targets[index] : &settings_target;
}

static const char *target_label(const struct boot_target *target)
{
    return target->code==SD_BOOT_CODE ? target->name : menu_text(target->name);
}

static int firmware_target(int code)
{
    return code==RETRO_CODE || code==5 || code==8 || code==4 || code==7 || code==1;
}

static int target_index(long long code)
{
    /* Project X stays in OpenATM until the user chooses a startup target. */
    if(code==-1 && !strcmp(device_name,"Project X")) return -1;
    for (int i=0;i<menu_count;i++)
        if (target_at(i)->code==code || (code==-1 && firmware_target(target_at(i)->code))) return i;
    return -1;
}

static int launch_file(const char *path)
{
    struct stat st;
    return !stat(path,&st) && S_ISREG(st.st_mode) && st.st_size>0;
}

static int sd_boot_folder(const struct dirent *entry)
{
    static const char *files[]={"uImage", "ramdisk.img", "kernel.dtb"};
    char path[sizeof(SD_BOOT_DIRECTORY)+sizeof(entry->d_name)+sizeof("/ramdisk.img")];
    struct stat st;
    if(entry->d_name[0]=='.') return 0;
    snprintf(path,sizeof(path),"%s/%s",SD_BOOT_DIRECTORY,entry->d_name);
    if(lstat(path,&st) || !S_ISDIR(st.st_mode)) return 0;
    for(unsigned i=0;i<sizeof(files)/sizeof(files[0]);i++) {
        snprintf(path,sizeof(path),"%s/%s/%s",SD_BOOT_DIRECTORY,entry->d_name,files[i]);
        if(lstat(path,&st) || !S_ISREG(st.st_mode) || !st.st_size) return 0;
    }
    return 1;
}

static int refresh_sd_targets(void)
{
    struct dirent **folders=NULL;
    int count=0;
    if(!strcmp(device_name,"Project X") && !access(SD_BOOT_HELPER,X_OK)) {
        count=scandir(SD_BOOT_DIRECTORY,&folders,sd_boot_folder,alphasort);
        if(count<0) count=0;
    }
    int changed=count!=sd_count;
    for(int i=0;!changed && i<count;i++) changed=strcmp(folders[i]->d_name,sd_targets[i].name)!=0;
    struct boot_target *found=changed && count ? calloc((size_t)count,sizeof(*found)) : NULL;
    if(changed && (!count || found)) {
        for(int i=0;i<count;i++) {
            found[i]=(struct boot_target){strdup(folders[i]->d_name),"MicroSD boot image",SD_BOOT_CODE,
                "Start this Project X system from MicroSD."};
            if(!found[i].name) {
                for(int j=0;j<i;j++) free((void *)found[j].name);
                free(found);
                found=NULL;
                break;
            }
        }
        if(!count || found) {
            for(int i=0;i<sd_count;i++) free((void *)sd_targets[i].name);
            free(sd_targets);
            sd_targets=found;
            sd_count=count;
        } else changed=0;
    } else changed=0;
    for(int i=0;i<count;i++) free(folders[i]);
    free(folders);
    return changed;
}

static int sd_target_index(const char *name)
{
    for(int i=0;i<sd_count;i++) if(!strcmp(name,sd_targets[i].name)) return builtin_count+i;
    return -1;
}

static int boot_sd_image(const char *name)
{
    pid_t pid=fork();
    if(pid<0) return 1;
    if(!pid) {
        execl(SD_BOOT_HELPER,SD_BOOT_HELPER,name,(char *)NULL);
        _exit(127);
    }
    int status;
    while(waitpid(pid,&status,0)<0) if(errno!=EINTR) return 1;
    return status;
}

static int target_available(int code)
{
    if(code==RETRO_CODE) {
        if(!launch_file(RETRO_SHORTCUT)) return 0;
        // A versioned port installed by the legacy package owns its shortcut.
        // On current cards require both halves of the matching UI runtime.
        if(access("/mnt/microsd/openatm/retro",F_OK)!=0)
            return strcmp(device_name,"Project X")!=0;
        return launch_file("/mnt/microsd/openatm/retro/OpenATM-LCD-Demo.sh") &&
               launch_file("/mnt/microsd/openatm/retro/openatm-lvgl-demo") &&
               launch_file("/mnt/microsd/openatm/retro/scene.so");
    }
    if(!strcmp(device_name,"Project X")) {
        switch(code) {
        case 4: return launch_file("/mnt/microsd/superx/rootfs.ext3");
        case 7: return launch_file("/mnt/microsd/linux/desktop.ext2");
        case 8: return launch_file("/mnt/microsd/linux/desktop.ext2") &&
                       launch_file("/mnt/microsd/ports/fcamod/launch.sh");
        }
    }
    switch (code) {
    case 5:
        return (launch_file("/mnt/microsd/onion/bin/MainUI") &&
                access("/mnt/microsd/onion/miyoo/app",X_OK)==0 &&
                access("/lib/ld-musl-armhf.so.1",X_OK)==0) ||
               (!access("/bin/boot-onion",X_OK) &&
                (launch_file("/mnt/sd/onion/bin/MainUI") || launch_file("/mnt/media/linux/onion/bin/MainUI")));
    case 8:
        return !access("/bin/boot-fcamod",X_OK) &&
               ((launch_file("/mnt/sd/ports/fcamod/boot-lcd.sh") && launch_file("/mnt/sd/ports/fcamod/fcamod-xgb35.ext2")) ||
                (launch_file("/mnt/media/ports/fcamod/boot-lcd.sh") && launch_file("/mnt/media/ports/fcamod/fcamod-xgb35.ext2")));
    case 4:
        return !access("/bin/boot-superx",X_OK) &&
               ((launch_file("/mnt/sd/rootfs.ext3") && !access("/mnt/sd/cfw/simplermenu_plus",X_OK)) ||
                (launch_file("/mnt/media/linux/rootfs.ext3") && !access("/mnt/media/linux/card/cfw/simplermenu_plus",X_OK)));
    case 7:
        return !access("/bin/boot-desktop",X_OK) &&
               (launch_file("/mnt/sd/linux/desktop.ext2") || launch_file("/mnt/media/linux/desktop.ext2") ||
                !access("/desktop/usr/libexec/Xorg",X_OK));
    case 1:
        if(!strcmp(device_name,"Project X")) return !access("/bin/ram-restart",X_OK);
        return !access("/bin/boot-stock",X_OK) &&
               (launch_file("/mnt/sd/linux/stock-system.img") || launch_file("/mnt/media/linux/stock-system.img"));
    default: return 1;
    }
}

static int refresh_targets(void)
{
    const struct boot_target *available[NTARGETS+1];
    int n=0;
    if(target_available(RETRO_CODE)) available[n++]=&retro_target;
    for (int i=0;i<NTARGETS;i++)
        if (target_available(targets[i].code)) available[n++]=&targets[i];
    int sd_changed=refresh_sd_targets();
    if (menu_count && !sd_changed && n==builtin_count && !memcmp(menu_targets,available,n*sizeof(*available))) return 0;
    memcpy(menu_targets,available,n*sizeof(*available));
    builtin_count=n;
    menu_count=n+sd_count+1;
    printf("boot_targets=");
    for (int i=0;i<menu_count;i++) printf("%s%d",i ? "," : "",target_at(i)->code);
    puts("");
    for(int i=0;i<sd_count;i++) printf("sd_boot_image=%s\n",sd_targets[i].name);
    return 1;
}
static const char launcher_title[] = "OpenATM";

/* Interpolate RGB565 lanes independently; a is in [0,32]. */
static uint16_t mix565(uint16_t base, uint16_t light, int a)
{
    unsigned b = (base | ((unsigned)base << 16)) & 0x07e0f81f;
    unsigned l = (light | ((unsigned)light << 16)) & 0x07e0f81f;
    unsigned v = (b + (((l-b)*a) >> 5)) & 0x07e0f81f;
    return (uint16_t)(v | (v >> 16));
}

static int clamp_coord(int v, int limit)
{
    return v < 0 ? 0 : v >= limit ? limit-1 : v;
}

#include "menu-settings.h"

static int refresh_menu_palette(void)
{
    struct openatm_palette palettes[OPENATM_PALETTE_COUNT];
    openatm_palettes_load(palettes);
    struct openatm_palette next=palettes[openatm_selected_palette(NULL)];
    if(!memcmp(&menu_palette,&next,sizeof(next))) return 0;
    menu_palette=next;
    palette_revision++;
    return 1;
}

static int menu_theme_key(void) { return palette_revision*4+theme; }

static int save_menu_palette(const struct openatm_palette *p)
{
    char path[512];
    int n=snprintf(path,sizeof(path),"%s/%s",openatm_sd_root(),OPENATM_THEME_FILE);
    if(n>0 && n<(int)sizeof(path) && openatm_theme_write(path,p)) return 1;
    if(strcmp(openatm_sd_root(),"/mnt/microsd")) return 0;
    char tmp[]="/tmp/openatm-theme.XXXXXX";
    int fd=mkstemp(tmp);
    if(fd<0) return 0;
    close(fd);
    int status=1;
    if(openatm_theme_write(tmp,p)) {
        char command[256];
        snprintf(command,sizeof(command),
                 "/bin/sh /mnt/microsd/openatm/retro/OpenATM-LCD-Demo.sh --set-shared-theme %s",tmp);
        status=system(command);
    }
    unlink(tmp);
    return status==0;
}

static int change_shared_palette(int direction)
{
    struct openatm_palette palettes[OPENATM_PALETTE_COUNT];
    openatm_palettes_load(palettes);
    unsigned current=openatm_selected_palette(NULL);
    struct openatm_palette next=palettes[(current+OPENATM_PALETTE_COUNT+direction)%OPENATM_PALETTE_COUNT];
    if(!save_menu_palette(&next)) return -2;
    menu_palette=next;
    palette_revision++;
    return 0;
}

static long long card_boot_setting(const char *name,long long fallback)
{
    char path[512];
    if(snprintf(path,sizeof(path),"%s/openatm/config/multiboot/%s",openatm_sd_root(),name)>=(int)sizeof(path))
        return fallback;
    return read_ll(path,fallback);
}

static int card_boot_override(int row,long long *value)
{
    const char *name=row==BOOT_DEFAULT ? "boot-default" :
                     row==BOOT_AUTOSTART ? "boot-autostart" : row==THEME && !menu_palette.id[0] ? "theme" : NULL;
    if(!name) return 0;
    *value=card_boot_setting(name,INT64_MIN);
    return *value!=INT64_MIN;
}

static int change_menu_setting(int row,int direction)
{
    if(row==THEME) return change_shared_palette(direction);
#ifdef OPENATM_CARD_PREFS
    if(row==IDLE_LED && direction>0 && pref_number(row,LED_AUTO)==LED_MODES-1)
        return save_number(row,LED_AUTO)?-2:0;
    return change_setting(row,direction);
#else
    long long value;
    return card_boot_override(row,&value) ? -3 : change_setting(row,direction);
#endif
}

struct list_layout { float scale; int pad, top, row, rows, end, foot; };

static struct list_layout list_layout(int count)
{
    struct list_layout l;
    l.scale=H/480.f*22/14;
    l.pad=roundf(20*H/480.f);
    l.foot=roundf(H*421/480.f);
    l.top=roundf(H*82/480.f);
    l.rows=smaller(count,5);
    l.row=roundf(H*63/480.f);
    l.end=l.top+l.rows*l.row;
    return l;
}

static struct openatm_glass_surface menu_glass(uint16_t *pixels)
{
    const struct openatm_palette *p=menu_palette.id[0]?&menu_palette:&openatm_default_palettes[0];
    return (struct openatm_glass_surface){pixels,W,H,1,0,0,p};
}

static int kit_list_wall;
static void draw_wall(const struct list_layout *l)
{
    if (!wall || !canvas->cached_row || canvas->cached_theme!=menu_theme_key()*2+kit_list_wall) {
        if (!wall) wall = malloc((size_t)W*H*sizeof(*wall));
        if (!wall) { perror("allocate launcher backdrop"); exit(1); }
        canvas->cached_theme=menu_theme_key()*2+kit_list_wall;
        struct openatm_glass_surface glass=menu_glass(wall);
        openatm_glass_background(glass);
        if(kit_list_wall) {
            glass.scale=H/480.f;
            openatm_kit_panel(glass,19,72,W/glass.scale-39,336,22,0);
        }
    }
    canvas->cached_row=l->row;
    copy565(back,wall,(size_t)W*H);
}

static void draw_focus_lens(int x, int y, int w, int h, int r)
{
    struct openatm_glass_surface s=menu_glass(back);
    float k=H/480.f;
    x=roundf(28*k); w=W-roundf(60*k);
    openatm_kit_panel(s,x,y,w,h,14*k,1);
    uint32_t key=openatm_style(s.palette)->key;
    openatm_glass_shape(s,x+6*k,y+h*.5f-12*k,5*k,24*k,2*k,key,key,255);
}

#include "menu-pages.h"
#include "menu-settings-home.h"
#include "menu-kit.h"
static int kit_selected_row;
static void draw_list_row(int n,int baseline,struct list_layout l,int top,int end)
{
    int center=baseline+(int)(8*l.scale);
    uint16_t white=row_ink?RGB(250,252,255):menu_ink(),ice=row_ink?RGB(198,228,245):menu_muted();
    const struct boot_target *t=target_at(n);
    if(kit_selected_row) white=ice=selected_ink();
    const char *detail=t->detail;
    if(!strcmp(detail,"MainUI game library")) detail="MainUI";
    if(!strcmp(detail,"RetroArch frontend")) detail="RetroArch";
    if(!strcmp(detail,"X11 on HDMI or LCD")) detail="X11";
    icon_mask(t->code==RETRO_CODE?1:t->code==SD_BOOT_CODE?10:t->code+3,25,px(46),center-px(12),
              kit_scale(),ice,top,end);
    int right=W-px(49);
    int role=kit_selected_row ? FACE_MEDIUM : FACE_REGULAR;
    float size=l.scale;
    while(size>.64f*l.scale && home_text_width(target_label(t),size,role)+label_width(detail,size)>right-px(106))
        size*=.95f;
    menu_label_raw(px(85),center-roundf(8*size),target_label(t),white,size,role,top,end);
    int start=right-label_width(detail,size);
    if(start>px(96)+home_text_width(target_label(t),size,role))
        menu_label_clipped(start,center-roundf(8*size),detail,ice,size,0,top,end);
}

static void draw_list_footer(struct list_layout l,int visual)
{
    kit_footer(LIST,(visual+128)/256);
}

static const int lcd_test_controls[]={LCD_LIGHT,LCD_BRIGHTNESS,LCD_CONTRAST,LCD_GAMMA,LCD_LIFT,LCD_SATURATION};

static void draw_lcd_test(struct list_layout l)
{
    static const uint16_t palette[]={
        RGB(255,255,255),RGB(255,255,0),RGB(0,255,255),RGB(0,255,0),
        RGB(255,0,255),RGB(255,0,0),RGB(0,0,255),RGB(0,0,0),
        RGB(248,228,192),RGB(222,167,129),RGB(193,126,94),RGB(123,77,59),
        RGB(85,49,41),RGB(69,90,166),RGB(75,141,111),RGB(111,80,141),
    };
    const uint16_t white=RGB(255,255,255), gray=RGB(128,128,128);
    const int x=l.pad, w=W-2*x, bar=H/5, ramp=H/10, y=H/6;
    float s=l.scale;
    fill_rect(0,0,W,H,RGB(20,20,20));
    int curve=lcd_test-LCD_TEST_E0;
    const char *title=curve<0 ? "LCD test pattern" : settings[PANEL_E0+curve].name;
    menu_label(x,l.pad,title,white,s,1);
    for(int i=0;i<16;i++) {
        int c=i%8, left=x+c*w/8, width=x+(c+1)*w/8-left;
        fill_rect(left,y+(i/8)*bar,width,bar,palette[i]);
    }
    for(int i=0;i<32;i++) {
        int level=(i*255+15)/31, left=x+i*w/32;
        fill_rect(left,y+2*bar,w*(i+1)/32-w*i/32,ramp,RGB(level,level,level));
    }
    int detail_y=y+2*bar+ramp;
    for(int i=0;i<8;i++) {
        int dark=i*4, light=227+i*4, left=x+i*w/24, right=x+(i+16)*w/24;
        int width=(i+1)*w/24-i*w/24;
        fill_rect(left,detail_y,width,ramp,RGB(dark,dark,dark));
        fill_rect(right,detail_y,width,ramp,RGB(light,light,light));
    }
    for(int yy=0;yy<ramp;yy++)
        for(int xx=w/3;xx<2*w/3;xx++)
            back[(detail_y+yy)*W+x+xx]=((xx^yy)&1)?gray:0;
    char label[100];
    if(curve>=0) {
        snprintf(label,sizeof(label),"Gray %02d / 63   < %+d steps >",panel_gray_levels[lcd_test_row],
                 panel_trim.gamma[curve][lcd_test_row]);
    } else {
        int row=lcd_test_controls[lcd_test_row];
        char value[32];
        setting_value(row,value,sizeof(value));
        snprintf(label,sizeof(label),"%s   < %s >",settings[row].name,value);
    }
    menu_label(x,detail_y+ramp+l.pad/2,label,white,s,0);
    menu_label(x,l.foot,notice[0]?notice:curve>=0?"Up/Down   Point   Left/Right   Adjust   B   Back":
               "Up/Down   Setting   Left/Right   Adjust   B   Back",white,s,0);
}

static int preparing_storage(int target)
{
    return (target==2 || target==3 || target==6 || target==7) &&
           access("/tmp/openatm-state-preparing",F_OK)==0;
}

/* Offset is in 1/256 rows, relative to the selected item. */
static void draw_launcher(int index, int opened, const char *key, int diagnostic, int seconds, int offset)
{
    int count = menu_count;
    struct list_layout l = opened ? page_layout() : list_layout(count);
    if(opened==SETTINGS && lcd_test) {
        draw_lcd_test(l);
        return;
    }
    kit_list_wall=!opened || opened==DETAILS || opened==LAUNCH_ERROR;
    draw_wall(&l);
    if(opened==SETTINGS) { kit_settings(); return; }
    if(opened==SYSTEM) { kit_info(); return; }
    kit_header(opened==CONTROLS?setting_groups[GROUP_CONTROLS].name:launcher_title,!opened);
    if(opened) {
        if(!kit_list_wall) kit_panel(19,72,kit_width()-39,336,22,0);
        if(opened==CONTROLS) kit_gamepad();
        else draw_page(opened,index,l);
        kit_footer(opened,0);
        return;
    }
    int visual=clamp_coord(index*256-offset,(count-1)*256+1);
    int camera=smaller(clamp_coord(visual-3*256,(count-l.rows)*256+1),(count-l.rows)*256);
    int focus_y=l.top+(visual-camera)*l.row/256;
    draw_focus_lens(0,focus_y+px(2),0,l.row-2*px(2),0);
    for(int n=camera/256;n<count;n++) {
        int y=l.top+n*l.row-camera*l.row/256;
        if(y>=l.end) break;
        // Match the composited ink used by the damage-only path.
        int selected=n==index;
        kit_selected_row=selected;
        draw_list_row(n,y+(l.row-16*l.scale)/2,l,l.top,l.end);
        kit_selected_row=0;
    }
    kit_scrollbar(kit_width()-20,336,count,camera/256,l.rows);
    draw_list_footer(l,visual);
    if(pending_launch || seconds>=0) {
        char msg[100];
        if(pending_launch) snprintf(msg,sizeof(msg),"%s",prefs_busy()?"Saving settings...    B   Cancel":
            preparing_storage(target_at(index)->code)?"Preparing storage...    B   Cancel":"Opening after storage is ready    B   Cancel");
        else snprintf(msg,sizeof(msg),"%s %d %s",menu_text("Auto-start in"),seconds,menu_text("s"));
        kit_box(0,421,kit_width(),59,0,kit_style()->bar);
        kit_text(20,451,kit_width()-40,msg,20,0xffff,0);
    }
}

static int64_t monotonic_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC,&ts);
    return (int64_t)ts.tv_sec*1000 + ts.tv_nsec/1000000;
}

#include "menu-scroll.h"

static void copy_menu_page(uint16_t *page,unsigned index,const struct scroll_layer *changes)
{
    static uint32_t *missed;
    static size_t capacity;
    size_t words=(size_t)H*changes->words;
    if(capacity!=words) {
        valid_pages=0;
        uint32_t *next=realloc(missed,TRACKED_PAGES*words*sizeof(*missed));
        if(!next) { copy_to_lcd(page); return; }
        missed=next;
        capacity=words;
    }
    struct list_layout l=list_layout(menu_count);
    for(unsigned i=0;i<fb_pages;i++) if(valid_pages&(1u<<i)) {
        uint32_t *bits=missed+i*words;
        for(int j=l.top*changes->words;j<l.end*changes->words;j++)
            bits[j]|=changes->damage[j];
        if(changes->footer_dirty)
            memset(bits+l.foot*changes->words,255,(H-l.foot)*changes->words*sizeof(*bits));
    }
    struct scroll_layer update=*changes;
    update.damage=missed+index*words;
    if(valid_pages&(1u<<index)) present_dirty(&update,l.top,H,page,fb_stride16,rotate_panel);
    else copy_to_lcd(page);
    memset(update.damage,0,words*sizeof(*missed));
    valid_pages|=1u<<index;
}

enum { FADE_MS = 160, FRAME_MS = 16 };

static int fade_weight(int elapsed)
{
    if (elapsed >= FADE_MS) return 32;
    /* Smoothstep, normalized to the RGB565 interpolator's 32 steps. */
    int cube = FADE_MS * FADE_MS * FADE_MS;
    return (32 * elapsed * elapsed * (3*FADE_MS - 2*elapsed) + cube/2) / cube;
}

static uint16_t *hdmi_scanout;
static size_t hdmi_map_bytes;
static int hdmi_stride;
static unsigned hdmi_requested_width;

static void close_hdmi(void)
{
    if (!hdmi_scanout) return;
    munmap(hdmi_scanout,hdmi_map_bytes);
    hdmi_scanout=NULL;
    free_scroll(hdmi.scroll);
    free(hdmi.target);
    free(hdmi.previous);
    free(hdmi.backdrop);
    free(hdmi.settings_preview);
    free(hdmi.pixels);
    hdmi=(struct menu_surface){0};
}

static int refresh_hdmi(void)
{
    int connected=read_int_file("/sys/class/graphics/fb1/device/connected",-1);
    if (connected!=1) {
        close_hdmi();
        return 0;
    }
    char pref[32];
    read_line(hdmi_file(),pref,sizeof(pref));
    const unsigned width=!strcmp(pref,"1080p")?1920:1280;
    const unsigned height=width==1920?1080:720;
    if (hdmi_scanout && hdmi_requested_width==width) return 0;
    close_hdmi();
    int fd=open("/dev/fb1",O_RDWR|O_CLOEXEC);
    if (fd<0) return 0;
    struct fb_var_screeninfo v;
    struct fb_fix_screeninfo f;
    if (ioctl(fd,FBIOGET_FSCREENINFO,&f) || strncmp(f.id,"OpenATM HDMI",sizeof(f.id))
        || ioctl(fd,FBIOGET_VSCREENINFO,&v)) {
        close(fd);
        return 0;
    }
    if (v.xres!=width || v.yres!=height) {
        struct fb_var_screeninfo next=v;
        next.xres=next.xres_virtual=width;
        next.yres=next.yres_virtual=height;
        next.activate=FB_ACTIVATE_NOW;
        if (ioctl(fd,FBIOPUT_VSCREENINFO,&next))
            fprintf(stderr,"OpenATM HDMI: could not select %ux%u: %s\n",width,height,strerror(errno));
        if (ioctl(fd,FBIOGET_VSCREENINFO,&v) || ioctl(fd,FBIOGET_FSCREENINFO,&f)) {
            close(fd);
            return 0;
        }
    }
    if (v.xoffset || v.yoffset || v.bits_per_pixel!=16
        || v.red.offset!=11 || v.red.length!=5 || v.green.offset!=5 || v.green.length!=6
        || v.blue.offset || v.blue.length!=5 || v.xres<240 || v.yres<144
        || v.xres>8192 || v.yres>8192 || (f.line_length&1) || f.line_length<v.xres*2
        || v.yres>f.smem_len/f.line_length) {
        close(fd);
        return 0;
    }
    uint16_t *scanout=mmap(NULL,f.smem_len,PROT_READ|PROT_WRITE,MAP_SHARED,fd,0);
    close(fd);
    if (scanout==MAP_FAILED) return 0;
    hdmi_scanout=scanout;
    hdmi_requested_width=width;
    hdmi_stride=f.line_length/2;
    hdmi_map_bytes=f.smem_len;
    hdmi.width=v.xres;
    hdmi.height=v.yres;
    size_t bytes=(size_t)v.xres*v.yres*sizeof(*scanout);
    hdmi.pixels=malloc(bytes);
    hdmi.backdrop=malloc(bytes);
    hdmi.previous=malloc(bytes);
    if (!hdmi.pixels || !hdmi.backdrop) {
        close_hdmi();
        return 0;
    }
    fprintf(stderr,"OpenATM HDMI menu %ux%u RGB565, HPD=%d\n",v.xres,v.yres,connected);
    return 1;
}

static int differs565(const uint16_t *a,const uint16_t *b,int n)
{
#ifdef __ARM_NEON
    if(n==16) {
        uint16x8_t d=vorrq_u16(veorq_u16(vld1q_u16(a),vld1q_u16(b)),
                               veorq_u16(vld1q_u16(a+8),vld1q_u16(b+8)));
        return vget_lane_u64(vreinterpret_u64_u16(vorr_u16(vget_low_u16(d),vget_high_u16(d))),0)!=0;
    }
#endif
    return memcmp(a,b,n*sizeof(*a))!=0;
}

static void fade_damage(struct scroll_layer *c,const uint16_t *old,const uint16_t *target,int refresh)
{
    memset(c->damage,0,(size_t)H*c->words*sizeof(*c->damage));
    for(int y=0;y<H;y++) for(int x=0;x<W;x+=16) {
        int n=smaller(16,W-x);
        int i=y*W+x;
        if(differs565(old+i,target+i,n) || (refresh && differs565(back+i,target+i,n)))
            c->damage[y*c->words+x/512]|=1u<<((x/16)%32);
    }
}

static void blend_damage(const struct scroll_layer *c,const uint16_t *old,const uint16_t *target,int weight)
{
    for(int y=0;y<H;y++) for(int w=0;w<c->words;w++) {
        uint32_t bits=c->damage[y*c->words+w];
        int first,len;
        while((len=next_run(&bits,&first))) {
            int x=w*512+16*first;
            int i=y*W+x, end=i+smaller(len,W-x);
#ifdef __ARM_NEON
            for(;i+8<=end;i+=8)
                vst1q_u16(back+i,lerp565x8(vld1q_u16(old+i),vld1q_u16(target+i),weight));
#endif
            for(;i<end;i++) back[i]=mix565(old[i],target[i],weight);
        }
    }
}

static unsigned menu_revision;

static void prepare_page(struct menu_surface *output,int index,int page)
{
    canvas=output;
    size_t bytes=(size_t)W*H*sizeof(*back);
    if(!output->target) output->target=malloc(bytes);
    if(output->target && output->previous && output->scroll) {
        copy565(output->previous,back,bytes/2);
        uint16_t *current=back;
        back=output->target;
        draw_launcher(index,page,"",1,-1,0);
        back=current;
        fade_damage(output->scroll,output->previous,output->target,0);
        output->prepared_page=page+1;
        output->prepared_item=index;
    } else output->prepared_page=-1;
    canvas=&lcd;
}

/* Portrait LCDs scan logical columns. Prepare the two snapshots in
 * scanout order once and stream each column straight to the pending page.
 * No transpose or reads from uncached display memory during the slide. */
static void settings_to_panel(uint16_t *page)
{
    const uint16_t *home=lcd.previous,*editor=lcd.target;
    float p=rail_phase*rail_phase*(3-2*rail_phase);
    int rail=px(90),wide=px(roundf(.508f*kit_width()));
    int split=wide-roundf((wide-rail)*p);
    int bevel=px(16),gap=px(14),stop=W-px(36);
    int start=rotate_panel<0?px(70):H-px(414);
    int end=rotate_panel<0?px(414):H-px(70);
    int sign=rotate_panel<0?-1:1;
    const uint16_t *chrome=p<.5f?home:editor;
    int opacity=clamp_coord(roundf(32*(p-.14f)/.58f),33);
    for(int i=0;i<W;i++) {
        int x=sign<0?W-1-i:i;
        uint16_t *dst=page+i*fb_stride16;
        const uint16_t *bar=chrome+i*H,*src=bar,*under=NULL;
        if(p>0 && p<1 && x<stop) {
            if(x<split-bevel) src=(split==rail?editor:home)+i*H;
            else if(x<split+gap) src=home+(i+sign*(wide-split))*H;
            else {
                src=editor+(i-sign*(split-rail))*H;
                if(opacity<32) {
                    // When the preview contracts, clip its contents to the
                    // original pane. Extend just its blank inner margin.
                    under=home+(i+sign*(x<wide+gap?wide+gap+px(5)-x:0))*H;
                }
            }
        }
        if(!under && src==bar) { copy565(dst,bar,H); continue; }
        copy565(dst,bar,start);
        if(under) {
            int j=start;
#ifdef __ARM_NEON
            for(;j+8<=end;j+=8)
                vst1q_u16(dst+j,lerp565x8(vld1q_u16(under+j),vld1q_u16(src+j),opacity));
#endif
            for(;j<end;j++) dst[j]=mix565(under[j],src[j],opacity);
        } else copy565(dst+start,src+start,end-start);
        copy565(dst+end,bar+end,H-end);
    }
}

/* Prepare both ends once per gesture in the existing X/Back buffers.
 * During the gesture only the split moves, never sample the framebuffer.
 * Reversing A/B reuses the same snapshots and current phase. */
static int settings_slide(struct menu_surface *o,int index)
{
    size_t count=(size_t)W*H;
    if(!o->previous) return 0;
    if(!o->target) o->target=malloc(count*sizeof(*back));
    if(!o->target) return 0;
    if(!o->rail_cached) {
        if(!rail_direction || !o->cached_row) return 0;
        uint16_t *current=back;
        float phase=rail_phase;
        int group=settings_group,row=subrow;
        uint16_t *from=rail_direction>0?o->previous:o->target;
        uint16_t *to=rail_direction>0?o->target:o->previous;
        int native=o==&lcd && rotate_panel && fb_pages>1 && W>=H;
        if(native) rotate_panel565(from,H,current,W,H,0,H,0,W,rotate_panel);
        else { copy565(from,current,count); back=to; }
        rail_phase=rail_direction>0?1:0;
        if(rail_direction<0) { subrow=group; settings_group=-1; }
        draw_launcher(index,SETTINGS,"",1,-1,0);
        back=current;
        rail_phase=phase; settings_group=group; subrow=row;
        if(native) rotate_panel565(to,H,current,W,H,0,H,0,W,rotate_panel);
        o->rail_cached=native?2:1;
    }
    if(o->rail_cached==2) {
        // On an A/B reversal the original screen may be the final one.
        if(!rail_direction)
            rotate_panel565(back,W,rail_phase>=1?o->target:o->previous,H,W,0,W,0,H,-rotate_panel);
        return 1;
    }
    const uint16_t *home=o->previous,*editor=o->target;
    float p=rail_phase*rail_phase*(3-2*rail_phase);
    if(p<=0 || p>=1) {
        copy565(back,p>=1?editor:home,count);
        return 1;
    }
    int top=px(70),bottom=px(414);
    const uint16_t *chrome=p<.5f?home:editor;
    copy565(back,chrome,(size_t)top*W);
    copy565(back+bottom*W,chrome+bottom*W,(size_t)(H-bottom)*W);
    int rail=px(90),wide=px(roundf(.508f*kit_width()));
    int split=wide-roundf((wide-rail)*p);
    int bevel=px(16),gap=px(14),end=W-px(20);
    int reveal=split+gap,shift=split-rail;
    int opacity=clamp_coord(roundf(32*(p-.14f)/.58f),33);
    // Keep the rail icons in place. The incoming pane slides from the
    // right and is clipped to the split. Values finish at native resolution.
    for(int y=top;y<bottom;y++) {
        int base=y*W;
        uint16_t *dst=back+base;
        const uint16_t *src=home+base,*detail=editor+base;
        int start=split-bevel;
        copy565(dst,split==rail?detail:src,start);
        copy565(dst+start,src+wide-bevel,bevel);
        copy565(dst+split,wall+base+split,gap);
        int x=reveal;
        int stop=end-bevel;
        if(opacity==32) copy565(dst+x,detail+x-shift,stop-x);
        else {
            // The preview stays aligned with its original background.
            int cut=wide+gap;
            for(int part=0;part<2;part++) {
                int limit=part?stop:smaller(cut,stop);
                const uint16_t *a=part?src:wall+base;
#ifdef __ARM_NEON
                for(;x+8<=limit;x+=8)
                    vst1q_u16(dst+x,lerp565x8(vld1q_u16(a+x),vld1q_u16(detail+x-shift),opacity));
#endif
                for(;x<limit;x++) dst[x]=mix565(a[x],detail[x-shift],opacity);
            }
        }
        copy565(dst+stop,chrome+base+stop,W-stop);
    }
    return 1;
}

static void render_output(struct menu_surface *output,int index,int opened,const char *key,
                          int diagnostic,int seconds,int offset,int transition,int fade)
{
    canvas=output;
    size_t bytes=(size_t)W*H*sizeof(*back);
    struct list_layout l=list_layout(menu_count);
    int visual=clamp_coord(index*256-offset,(menu_count-1)*256+1);
    if (!opened && !output->scroll) output->scroll=prepare_scroll(l);
    struct scroll_layer *c=output->scroll;
    int fast=!opened && output->cached_theme==menu_theme_key()*2+1 && !pending_launch && seconds<0 && !transition && fade==32 && c && c->visual>=0 &&
             c->last_theme==menu_theme_key() && c->seconds==seconds && c->pending==pending_launch &&
             !strcmp(c->battery,battery_label) && !strcmp(c->clock,clock_label);
    int has_frame=output->cached_row!=0;
    int prepared=transition && output->prepared_page==opened+1 && output->prepared_item==index &&
        c && c->last_theme==menu_theme_key() && !strcmp(c->battery,battery_label) && !strcmp(c->clock,clock_label);
    output->prepared_page=0;
    if (fade<32 && !output->target) output->target=malloc(bytes);
    int sparse_fade=has_frame && c && output->target && output->previous &&
        (fade<32 || (output->fading && !transition && output->target_revision==menu_revision));
    int pad_damage=opened==CONTROLS && has_frame && c && output->previous &&
        !transition && fade==32 && !sparse_fade;
    int sliding=opened==SETTINGS && (rail_direction || output->rail_cached) &&
        settings_slide(output,index);
    if(sliding) {
        sparse_fade=pad_damage=0;
    } else if (fast) {
        scroll_frame(c,l,visual);
    } else {
        if (sparse_fade) {
            if(!prepared && (transition || !output->fading)) copy565(output->previous,back,bytes/2);
            if(!prepared && (transition || !output->fading || menu_revision!=output->target_revision)) {
                uint16_t *current=back;
                back=output->target;
                draw_launcher(index,opened,key,diagnostic,seconds,offset);
                back=current;
                fade_damage(c,output->previous,output->target,!transition && output->fading);
            }
            output->target_revision=menu_revision;
            if(fade || !transition) blend_damage(c,output->previous,output->target,fade);
        } else {
            if(pad_damage) copy565(output->previous,back,bytes/2);
            draw_launcher(index,opened,key,diagnostic,seconds,offset);
            if(pad_damage) fade_damage(c,output->previous,back,0);
            /* A newly plugged output already shows the destination of the fade. */
            if (fade<32 && output->previous) copy565(output->previous,back,bytes/2);
        }
        if(c) {
            c->lens_top=-1;
            c->seconds=seconds;
            c->pending=pending_launch;
            c->last_theme=menu_theme_key();
            strcpy(c->battery,battery_label);
            strcpy(c->clock,clock_label);
        }
    }
    output->fading=sparse_fade && fade<32;
    if(c) c->visual=!opened && fade==32?visual:-1;
    if (output==&lcd && fb_pages>1) present_menu(fast?c:NULL);
    else if (fast) present_scroll(c,l,output==&lcd?fb_mem:hdmi_scanout,
                             output==&lcd?fb_stride16:hdmi_stride,output==&lcd?rotate_panel:0);
    else if (sparse_fade || pad_damage) {
        if(pad_damage || fade || !transition)
            present_dirty(c,0,H,output==&lcd?fb_mem:hdmi_scanout,
                          output==&lcd?fb_stride16:hdmi_stride,output==&lcd?rotate_panel:0);
    }
    else if (output==&lcd) present();
    else if (hdmi_stride==W) copy565(hdmi_scanout,back,bytes/2);
    else for(int y=0;y<H;y++) copy565(hdmi_scanout+y*hdmi_stride,back+y*W,W);
    if(!rail_direction) output->rail_cached=0;
    canvas=&lcd;
}

static int request_menu_storage(void)
{
    static int requested;
    if (boot_phase!=INITRAMFS_MENU || requested) return 0;
    int fd=open("/tmp/openatm-storage",O_WRONLY|O_NONBLOCK|O_CLOEXEC|O_NOFOLLOW);
    if (fd<0) return -1;
    ssize_t sent=write(fd,"mount\n",6);
    close(fd);
    if (sent!=6) return -1;
    requested=1;
    return 0;
}

static int onion_ready(int target)
{
    return target==5 && boot_phase==WAITING_FOR_SYSTEM &&
           access("/tmp/openatm-microsd-ready",F_OK)==0;
}

static int run_launcher(int diagnostic,int settings_only)
{
    struct sigaction action={.sa_handler=handle_continue};
    sigemptyset(&action.sa_mask);
    if(sigaction(SIGCONT,&action,NULL)<0) { perror("SIGCONT"); return 1; }
    const char *keys[] = {"","Up","Down","Left","Right","A","B","X"};
    int index = 0, opened = 0, key = EV_NONE, redraw = 1, shown = -2;
    int language_loaded=openatm_language_load(&menu_language,"multiboot");
    refresh_targets();
    if (target_index(RETRO_CODE)<0 && target_index(-1)<0 && target_index(0)>=0) index=target_index(0);
    if(settings_only) { index=target_index(-3); opened=SETTINGS; }
    int boot_lcd = boot_phase==INITRAMFS_MENU && getenv("OPENATM_BOOT_LCD");
    int auto_wait=0, auto_config=0;
    long long auto_code=-1;
    if (!settings_only && (boot_phase==INITRAMFS_MENU || !diagnostic || getenv("OPENATM_USERDATA") ||
                           getenv("OPENATM_CARD_MENU"))) {
        int once=open("/tmp/openatm-autostart-seen",O_WRONLY|O_CREAT|O_EXCL|O_CLOEXEC,0600);
        if (once>=0) { close(once); auto_wait=1; }
    }
    load_ddr_rates();
    sample_ddr_receipt();
    load_settings(!boot_lcd);
    theme=clamp_coord(card_boot_setting("theme",theme),3);
    refresh_menu_palette();
    load_bindings();
    load_bench_results();
    notice[0]=0;
    header_status();
    int64_t refresh=monotonic_ms()+1000;
    int64_t deadline=0, scan_at=0;
    int offset=0, from=0, last_opened=0;
    int64_t started=0, next_frame=0;
    size_t bytes=(size_t)W*H*sizeof(*back);
    lcd.previous=malloc(bytes);
    refresh_hdmi();
    int fading=0;
    int test_dirty=0;
    int64_t pad_frame=0;
    if (boot_phase == INITRAMFS_MENU) open_inputs(1);
    for (;;) {
        if(launcher_resumed) {
            launcher_resumed=0;
            memset(menu_stick,0,sizeof menu_stick);
            close_inputs();
            refresh_menu_palette();
            fb_reinit();
            lcd.cached_row=lcd.prepared_page=lcd.fading=lcd.rail_cached=0;
            if(lcd.scroll) lcd.scroll->visual=-1;
            hdmi.cached_row=hdmi.prepared_page=hdmi.fading=0;
            if(hdmi.scroll) hdmi.scroll->visual=-1;
            last_opened=opened;
            from=offset=started=fading=0;
            redraw=1;
        }
        int launch_now=0;
        int saved=poll_pref_updates();
        if(saved<0 || (saved>0 && !prefs_busy() && !strncmp(notice,"Saving",6))) {
            strcpy(notice,saved<0 ? "Could not save settings" : "Saved");
            if(saved<0 && pending_launch) {
                pending_launch=0;
                opened=LAUNCH_ERROR;
            }
            redraw=1;
        }
        if (boot_phase==INITRAMFS_MENU && access("/newroot/tmp/openatm-menu-root",F_OK)==0) {
            if (chroot("/newroot") || chdir("/")) return 1;
            int ack=open("/tmp/openatm-menu-adopted",O_CREAT|O_WRONLY|O_EXCL,0600);
            if (ack<0) return 1;
            close(ack);
            boot_phase=WAITING_FOR_SYSTEM;
        }
        if (boot_lcd && shown == -2 && access("/tmp/openatm-boot-lcd-done",F_OK)!=0) {
            request_menu_storage();
            usleep(20000);
            continue;
        }
        if (boot_phase==WAITING_FOR_SYSTEM && access("/tmp/openatm-system-ready",F_OK)==0) {
            boot_phase=SYSTEM_MENU;
            setenv("OPENATM_USERDATA","1",1);
            load_settings(1);
            theme=clamp_coord(card_boot_setting("theme",theme),3);
            load_bindings();
            load_bench_results();
            header_status();
            notice[0]=0;
            redraw=1;
        }
        if (pending_launch && !prefs_busy() && !preparing_storage(target_at(index)->code) &&
            (boot_phase==SYSTEM_MENU || onion_ready(target_at(index)->code))) {
            launch_now=1;
            pending_launch=0;
        }
        int64_t now=monotonic_ms();
        if (!opened && !started && now>=scan_at && (boot_phase!=INITRAMFS_MENU || access("/proc/uptime",F_OK)==0)) {
            if(!language_loaded && (language_loaded=openatm_language_load(&menu_language,"multiboot"))) {
                free_scroll(lcd.scroll); lcd.scroll=NULL;
                free_scroll(hdmi.scroll); hdmi.scroll=NULL;
                lcd.prepared_page=hdmi.prepared_page=0;
                theme=clamp_coord(card_boot_setting("theme",theme),3);
                refresh_menu_palette();
                redraw=1;
            }
            int old_code=target_at(index)->code;
            char old_image[256];
            if(old_code==SD_BOOT_CODE) snprintf(old_image,sizeof(old_image),"%s",target_at(index)->name);
            if (refresh_targets()) {
                index=old_code==SD_BOOT_CODE ? sd_target_index(old_image) : target_index(old_code);
                if(!key && !deadline && !pending_launch && !launch_now && target_at(0)->code==RETRO_CODE)
                    index=0;
                if (index<0) {
                    index=0;
                    if (opened==DETAILS || opened==LAUNCH_ERROR) opened=LIST;
                    if (deadline) auto_wait=0;
                    deadline=0;
                    launch_now=pending_launch=0;
                }
                free_scroll(lcd.scroll); lcd.scroll=NULL;
                free_scroll(hdmi.scroll); hdmi.scroll=NULL;
                offset=from=0;
                started=0; fading=0; redraw=1;
            }
            scan_at=now+(boot_phase ? 250 : 750);
        }
        int start_timer=0;
        if (auto_wait && !auto_config && (!getenv("OPENATM_CARD_MENU") || !access("/mnt/microsd/openatm/config",F_OK)) &&
            (boot_phase==SYSTEM_MENU || access("/tmp/openatm-boot-settings-ready",F_OK)==0)) {
            long long enabled=boot_phase ? read_ll("/tmp/openatm-boot-autostart",1) : pref_number(BOOT_AUTOSTART,1);
            auto_wait=card_boot_setting("boot-autostart",getenv("OPENATM_CARD_MENU")?0:enabled)==1;
            auto_code=boot_phase ? read_ll("/tmp/openatm-boot-default",-1) : pref_number(BOOT_DEFAULT,-1);
            auto_code=card_boot_setting("boot-default",auto_code);
            if(auto_wait && auto_code==-1 && getenv("OPENATM_CARD_MENU"))
                auto_code=RETRO_CODE;
            auto_config=1;
        }
        if (auto_wait && auto_config && !deadline && opened==LIST) {
            int chosen=target_index(auto_code);
            if (chosen>=0 && firmware_target(target_at(chosen)->code) && target_available(target_at(chosen)->code)) {
                index=chosen;
                start_timer=1;
                redraw=1;
            }
        }
        int ms=deadline && deadline>now ? (int)(deadline-now) : 0;
        int seconds=start_timer ? 5 : deadline ? (ms+999)/1000 : -1;
        int tick=!started && !rail_direction && now>=refresh;
        int status_changed=0;
        if(tick) {
            char battery[sizeof battery_label], clock[sizeof clock_label];
            strcpy(battery,battery_label);
            strcpy(clock,clock_label);
            header_status();
            int palette_changed=refresh_menu_palette();
            status_changed=refresh_hdmi() || palette_changed || strcmp(battery,battery_label) ||
                           strcmp(clock,clock_label) || opened==SYSTEM || opened==SETTINGS;
            refresh=now+1000;
        }
        if(fb_present_pending && !redraw && !started) present();
        int beginning=rail_direction && !lcd.rail_cached;
        if(rail_direction) {
            rail_phase+=rail_direction*(now-rail_time)/280.f;
            rail_time=now;
            if(rail_direction>0 && rail_phase>=1) { rail_phase=1; rail_direction=0; }
            if(rail_direction<0 && rail_phase<=0) { rail_phase=0; rail_direction=0; subrow=settings_group; settings_group=-1; }
            redraw=1;
        }
        if (redraw || status_changed || (test_dirty && now>=pad_frame) || seconds!=shown || (started && now>=next_frame)) {
            if (redraw || status_changed || test_dirty) menu_revision++;
            if (opened!=last_opened) {
                fading=opened==DETAILS || last_opened==DETAILS;
                from=offset=0;
                started=fading ? now : 0;
            }
            int weight=started ? fade_weight((int)(now-started)) : 32;
            offset=from*(32-weight)/32;
            render_output(&lcd,index,opened,keys[key],diagnostic,seconds,offset,opened!=last_opened,fading?weight:32);
            if (shown == -2) {
                printf("first_lcd_frame_uptime_ms=%lld\n",(long long)monotonic_ms());
                request_menu_storage();
            }
            if (start_timer) {
                int64_t shown_at=monotonic_ms();
                deadline=shown_at+5000;
                printf("autostart_countdown_uptime_ms=%lld target=%d\n",(long long)shown_at,target_at(index)->code);
            }
            if (hdmi_scanout) {
                render_output(&hdmi,index,opened,keys[key],diagnostic,seconds,offset,opened!=last_opened,fading?weight:32);
            }
            if(beginning && rail_direction && lcd.rail_cached) rail_time=monotonic_ms();
            test_dirty=0; pad_frame=now+PAD_FRAME_MS;
            if (weight==32) { started=0; fading=0; }
            else next_frame=started+((now-started)/FRAME_MS+1)*FRAME_MS;
            if (diagnostic && redraw && !rail_direction) {
                printf("key=%s item=%d open=%d group=%d row=%d\n",keys[key],index,opened,settings_group,subrow);
                if(opened==SETTINGS && settings_group<0)
                    printf("settings_label=%s\n",menu_text(settings_target.name));
                fflush(stdout);
            }
            shown=seconds; last_opened=opened; redraw=0;
        }
        int timeout=deadline ? smaller(start_timer ? 5000 : ms,100) : 250;
        if(rail_direction) {
            // A queued page is already paced by the LCD. Do not lose the
            // next vblank to a second, coarser millisecond timer.
            timeout=lcd.rail_cached==2 && !fb_present_pending?0:
                smaller(timeout,clamp_coord(16-(int)(monotonic_ms()-now),17));
        }
        if(fb_present_pending) timeout=smaller(timeout,16);
        if(prefs_busy()) timeout=smaller(timeout,25);
        if (pending_launch && target_at(index)->code==5) timeout=smaller(timeout,20);
        if(test_dirty) timeout=smaller(timeout,clamp_coord((int)(pad_frame-now),PAD_FRAME_MS+1));
        if (started) {
            int until=(int)(next_frame-monotonic_ms());
            timeout=smaller(timeout,until>0 ? until : 0);
        }
        /* Use an idle interval to prepare X / Back, one native screen at a time. */
        struct menu_surface *idle_output=NULL;
        if(!started && diagnostic && (opened==LIST || opened==DETAILS)) {
            if(!lcd.prepared_page) idle_output=&lcd;
            else if(hdmi_scanout && !hdmi.prepared_page) idle_output=&hdmi;
        }
        check_benchmark();
        int ev=launch_now ? EV_A : poll_ui_event(idle_output?smaller(timeout,40):timeout);
        if(launcher_resumed) continue;
        if (launcher_input_seen || ev!=EV_NONE) {
            auto_wait=0;
            deadline=0;
        } else if (deadline && monotonic_ms()>=deadline) {
            auto_wait=0;
            deadline=0;
            if (target_available(target_at(index)->code)) {
                printf("autostart_launch_uptime_ms=%lld target=%d\n",(long long)monotonic_ms(),target_at(index)->code);
                ev=EV_A;
            }
        }
        if (pending_launch && ev!=EV_B && ev!=EV_POWER_HOLD) continue;
        if (ev==EV_B || ev==EV_POWER_HOLD) pending_launch=0;
        if (ev == EV_POWER_SHORT) {
            if(settings_only) continue;
            for (int i=0; i<menu_count; i++) {
                if (target_at(i)->code != 6) continue;
                index=i; opened=LIST; redraw=1; deadline=0; started=0;
                break;
            }
            continue;
        }
        if (ev == EV_POWER_HOLD) {
            printf("power=hold_poweroff\n");
            fflush(stdout);
            wait_power_release();
            if(prefs_busy() || preparing_storage(6)) {
                int power=target_index(6);
                if(power>=0) { index=power; opened=LIST; pending_launch=1; redraw=1; }
                continue;
            }
            close_inputs();
            close_hdmi();
            if (diagnostic) {
                system("/bin/sh /bin/openatm-start 6");
                launcher_resumed=1;
                open_inputs(1);
                continue;
            }
            free_scroll(lcd.scroll);
            free(lcd.target);
            free(lcd.previous);
            return 6;
        }
        if(idle_output && ev==EV_NONE)
            prepare_page(idle_output,index,opened==LIST?DETAILS:LIST);
        if(ev==EV_TEST) { test_dirty=1; continue; }
        if (ev<EV_UP || ev>EV_X) continue;
        if(rail_direction) {
            if(ev==EV_B) { key=ev; rail_direction=-1; }
            else if(ev==EV_A && rail_direction<0) rail_direction=1;
            continue;
        }
        key=ev;
        deadline=0;
        if(opened!=LAUNCH_ERROR || ev==EV_B) notice[0]=0;
        const struct boot_target *t=target_at(index);
        if(opened==SETTINGS && confirm_reset) {
            if(ev==EV_A || ev==EV_B) {
                confirm_reset=0;
                strcpy(notice,ev==EV_A ? reset_group() : "Reset cancelled");
                header_status();
            } else strcpy(notice,"Reset this section? A confirms, B cancels.");
            redraw=1;
            continue;
        }
        if (ev==EV_B) {
            if(settings_only && opened==SETTINGS && settings_group<0) break;
            if(lcd_test) lcd_test=0;
            else if(opened==SYSTEM) { opened=SETTINGS; subrow=0; }
            else if(opened==CONTROLS) { opened=SETTINGS; testing_pad=0; subrow=GROUP_CONTROLS; }
            else if(opened==SETTINGS && settings_group==GROUP_LCD_ADVANCED) {
                settings_group=GROUP_DISPLAY;
                subrow=lcd_advanced_parent;
            }
            else if(opened==SETTINGS && settings_group>=0) {
                rail_direction=-1; rail_time=monotonic_ms();
            } else { opened=LIST; testing_pad=0; subrow=0; }
        }
        else if(ev==EV_X && !opened) opened=DETAILS;
        else if(ev==EV_A && (!opened || opened==DETAILS)) {
            subrow=0;
            if(t->code<0) {
                opened=SETTINGS;
                settings_group=-1;
                if(request_menu_storage()<0) snprintf(notice,sizeof(notice),"Internal storage unavailable");
            } else if(prefs_busy() || preparing_storage(t->code) ||
                      (boot_phase && t->code!=6 && t->code!=3 && !onion_ready(t->code))) {
                if(request_menu_storage()==0) pending_launch=1;
                else {
                    snprintf(notice,sizeof(notice),"Internal storage unavailable");
                    opened=LAUNCH_ERROR;
                }
                redraw=1;
                continue;
            } else if(!diagnostic && t->code!=SD_BOOT_CODE && t->code!=RETRO_CODE) break;
            else {
                char command[96];
                snprintf(command,sizeof(command),"/bin/sh /bin/openatm-start %d",t->code);
                if(t->code==5) {
                    printf("onion_launch_uptime_ms=%lld system_ready=%d\n",
                           (long long)monotonic_ms(),boot_phase==SYSTEM_MENU);
                    fflush(stdout);
                }
                close_inputs();
                close_hdmi();
                if(t->code==SD_BOOT_CODE || t->code==RETRO_CODE) unlink("/tmp/openatm-launch-error");
                if(t->code==RETRO_CODE) {
                    snprintf(command,sizeof(command),"/bin/sh '" RETRO_SHORTCUT "'");
                    puts("retro_shortcut_start");
                    fflush(stdout);
                }
                int status=t->code==SD_BOOT_CODE ? boot_sd_image(t->name) : system(command);
                if(t->code==RETRO_CODE) printf("retro_shortcut_status=%d\n",status);
                refresh_hdmi();
                load_settings(!boot_lcd || boot_phase==SYSTEM_MENU);
                theme=clamp_coord(card_boot_setting("theme",theme),3);
                launcher_resumed=1;
                open_inputs(1);
                if(status!=0) {
                    read_line("/tmp/openatm-launch-error",notice,sizeof(notice));
                    if(!notice[0]) strcpy(notice,"This target needs the full multiboot image.");
                    opened=LAUNCH_ERROR;
                } else opened=LIST;
            }
        } else if(opened==SETTINGS) {
            if(lcd_test) {
                int curve=lcd_test-LCD_TEST_E0;
                if(ev==EV_UP || ev==EV_DOWN)
                    lcd_test_row=clamp_coord(lcd_test_row+(ev==EV_DOWN?1:-1),curve>=0 ? OPENATM_PANEL_POINTS :
                                           sizeof(lcd_test_controls)/sizeof(lcd_test_controls[0]));
                if(ev==EV_LEFT || ev==EV_RIGHT) {
                    int dir=ev==EV_RIGHT?1:-1;
                    int rc=boot_phase ? -1 : curve>=0 ? change_panel_gamma(curve,lcd_test_row,dir) :
                                           change_setting(lcd_test_controls[lcd_test_row],dir);
                    if(rc==-2) strcpy(notice,"Could not save to storage");
                    else if(rc) strcpy(notice,"Limit reached or driver unavailable");
                    else if(prefs_busy()) strcpy(notice,"Saving settings...");
                }
                redraw=1;
                continue;
            }
            if(ev==EV_UP || ev==EV_DOWN) subrow=clamp_coord(subrow+(ev==EV_DOWN?1:-1),settings_count());
            if(settings_group<0) {
                if(ev==EV_A || ev==EV_RIGHT) {
                    if(subrow==GROUP_CONTROLS) {
                        opened=CONTROLS;
                        testing_pad=1;
                        begin_pad_test();
                    } else {
                        rail_phase=0; rail_direction=1; rail_time=monotonic_ms();
                        settings_group=subrow;
                        subrow=0;
                        refresh_settings_group(settings_group);
                    }
                }
            } else if(setting_row(subrow)==RESET_GROUP) {
                if(ev==EV_A) {
                    confirm_reset=1;
                    strcpy(notice,"Reset this section? A confirms, B cancels.");
                }
            } else if(settings_group==GROUP_BINDINGS) {
                if(binding_count) {
                    if(ev==EV_LEFT || ev==EV_RIGHT) step_binding(subrow,ev==EV_RIGHT?1:-1);
                    if(ev==EV_X) {
                        memcpy(binding_to,binding_from,binding_count*sizeof(binding_to[0]));
                        strcpy(notice,"Defaults selected. A saves.");
                    }
                    if(ev==EV_A) strcpy(notice,boot_phase || !getenv("OPENATM_USERDATA") ?
                                       "Loading saved settings" : save_bindings());
                }
            } else {
                int row=setting_row(subrow);
                if(row==SYSTEM_INFO && (ev==EV_A || ev==EV_RIGHT)) {
                    opened=SYSTEM;
                    subrow=0;
                }
                if(ev==EV_A && row==LCD_ADVANCED) {
                    lcd_advanced_parent=subrow;
                    settings_group=GROUP_LCD_ADVANCED;
                    subrow=0;
                    refresh_settings_group(settings_group);
                }
                if(ev==EV_A && (row==LCD_TEST || ((row==PANEL_E0 || row==PANEL_E1) && panel_trim_available))) {
                    lcd_test=row==LCD_TEST ? LCD_TEST_PATTERN : LCD_TEST_E0+row-PANEL_E0;
                    lcd_test_row=0;
                }
                if(ev==EV_A && row>=BENCH_CPU && row<=BENCH_SD) {
                    if(boot_phase) strcpy(notice,"Loading storage");
                    else if(bench_child) strcpy(notice,"Wait for the current benchmark to finish");
                    else start_bench(row);
                }
                if(row!=SYSTEM_INFO && (ev==EV_LEFT || ev==EV_RIGHT ||
                    ((row==GPU_CLOCK || row==BOOT_DEFAULT || row==BOOT_AUTOSTART || row==IDLE_LED) && ev==EV_A))) {
                    if(boot_phase) strcpy(notice,"Loading saved settings");
                    else if(row!=MEMORY && row!=LAST_DDR && !(row==DDR_CLOCK && !ddr_count) &&
                            (row<BENCH_CPU || row>=IDLE_DIM)) {
                        int rc=change_menu_setting(row,ev==EV_A && row==GPU_CLOCK?0:ev==EV_LEFT?-1:1);
                        if(rc==-3) strcpy(notice,"This setting is configured on MicroSD");
                        else if(rc==-2) strcpy(notice,"Could not save to storage");
                        else if(rc) strcpy(notice,"Limit reached or driver unavailable");
                        else {
                            strcpy(notice,prefs_busy()?"Saving settings...":"Saved for this session");
                        }
                    }
                }
            }
        } else if(opened==SYSTEM && (ev==EV_UP || ev==EV_DOWN)) {
            int pages=13-8+1;
            subrow=clamp_coord(subrow+(ev==EV_DOWN?1:-1),pages>0?pages:1);
        }
        else if (!opened) {
            if(ev<EV_UP || ev>EV_RIGHT) continue;
            int step= ev==EV_UP || ev==EV_LEFT ? -1 : 1;
            int next=clamp_coord(index+step,menu_count);
            if (index==next) continue;
            index=next;
            from=offset+step*256;
            // Show the first moving sample on the next flip, not a duplicate of the idle frame.
            started=monotonic_ms()-FRAME_MS; fading=0;
        }
        redraw=1;
    }
    close_inputs();
    close_hdmi();
    free_scroll(lcd.scroll);
    free(lcd.target);
    free(lcd.previous);
    return settings_only?0:target_at(index)->code;
}

int main(int argc, char **argv)
{
    if(argc==2 && !strcmp(argv[1],"--apply-boot-lcd")) {
        early_lcd_dir="/mnt/userdata/config/";
        return load_lcd_settings(1) ? 1 : 0;
    }
    if(argc==3 && !strcmp(argv[1],"--bench")) {
        for(int i=BENCH_CPU;i<=BENCH_SD;i++) {
            if(strcmp(argv[2],settings[i].name) && !(i==BENCH_NAND && !strcmp(argv[2],"User NAND read"))) continue;
            char result[40];
            if(bench_measure(i,result,sizeof(result))) return 1;
            puts(result);
            return 0;
        }
        return 2;
    }
    if (argc==2 && !strcmp(argv[1],"--reboot-adfu")) {
        sync();
        syscall(SYS_reboot, LINUX_REBOOT_MAGIC1, LINUX_REBOOT_MAGIC2,
                LINUX_REBOOT_CMD_RESTART2, "adfu");
        perror("reboot to ADFU");
        return 1;
    }
    if (argc==2 && !strcmp(argv[1],"--early-menu")) boot_phase=INITRAMFS_MENU;
    int diagnostic = boot_phase || (argc > 1 && !strcmp(argv[1], "--ram-menu"));
    int settings_only=argc==2 && !strcmp(argv[1],"--settings");
    launcher_mode = diagnostic || settings_only || (argc > 1 && !strcmp(argv[1], "--bootmenu"));
    fb_fd = open("/dev/fb0", O_RDWR);
    if (fb_fd < 0) { perror("/dev/fb0"); return 1; }
    struct fb_var_screeninfo v; struct fb_fix_screeninfo f;
    if (ioctl(fb_fd, FBIOGET_VSCREENINFO, &v) || ioctl(fb_fd, FBIOGET_FSCREENINFO, &f)
        || (!launcher_mode && (v.xres != 320 || v.yres != 480)) || v.bits_per_pixel != 16
        || v.red.offset != 11 || v.red.length != 5 || v.green.offset != 5 || v.green.length != 6
        || v.blue.offset != 0 || v.blue.length != 5 || !v.xres || !v.yres
        || v.xres > 65535 || v.yres > 65535 || (f.line_length & 1)
        || f.line_length < v.xres * 2 || v.yres > f.smem_len / f.line_length) {
        fprintf(stderr, "Unsupported framebuffer geometry or RGB format\n");
        return 1;
    }
    fb_xres = v.xres; fb_yres = v.yres; fb_stride16 = f.line_length / 2;
    if(launcher_mode && f.ypanstep && !(v.yres%f.ypanstep) && !v.xoffset && !(v.yoffset%v.yres)) {
        unsigned pages=v.yres_virtual/v.yres, mapped=(f.smem_len/f.line_length)/v.yres;
        if(mapped<pages) pages=mapped;
        if(pages>=2 && v.yoffset/v.yres<pages) fb_pages=pages;
    }
    rotate_panel = fb_yres > fb_xres;
#ifdef OPENATM_LCD_ROTATE_CCW
    rotate_panel = -rotate_panel;
#endif
    W = rotate_panel ? fb_yres : fb_xres;
    H = rotate_panel ? fb_xres : fb_yres;
    if (W < 240 || H < 144) { fprintf(stderr, "Menu requires 240x144 or larger\n"); return 1; }
    back = calloc((size_t)W * H, sizeof(*back));
    if (!back) { perror("allocate menu framebuffer"); return 1; }
    fb_mem = mmap(NULL, f.smem_len, PROT_READ | PROT_WRITE, MAP_SHARED, fb_fd, 0);
    if (fb_mem == MAP_FAILED) { perror("mmap fb0"); return 1; }
    fb_reinit();

    if (diagnostic) {
        int vt = open("/dev/tty1", O_RDWR);
        if (vt < 0 || ioctl(vt, KDSETMODE, KD_GRAPHICS) < 0) {
            perror("tty1 graphics mode");
            return 1;
        }
    }
    if (launcher_mode) return run_launcher(diagnostic,settings_only);
    run_shell_ui();
    return 0;
}
