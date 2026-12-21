#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/fb.h>
#include <linux/input.h>
#include <linux/reboot.h>
#include <sys/syscall.h>
#include <linux/kd.h>
#include <math.h>
#include <sys/statvfs.h>
#include <poll.h>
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
#include "menu-rgb565.h"

struct menu_surface {
    int width, height, cached_row, cached_end, cached_theme;
    uint16_t *pixels, *backdrop, *previous, *target;
    struct scroll_layer *scroll;
    unsigned target_revision;
    int fading, prepared_page, prepared_item;
};
static struct menu_surface lcd = {.width=480, .height=320}, hdmi;
static struct menu_surface *canvas = &lcd;
#define W (canvas->width)
#define H (canvas->height)
#define back (canvas->pixels)
#define wall (canvas->backdrop)
#define RGB(r, g, b) ((uint16_t)((((r) >> 3) << 11) | (((g) >> 2) << 5) | ((b) >> 3)))

#define C_BG       RGB(16, 20, 28)
#define C_TOP      RGB(26, 33, 48)
#define C_CARD     RGB(28, 36, 52)
#define C_SEL      RGB(42, 98, 188)
#define C_ACCENT   RGB(82, 182, 255)
#define C_GREEN    RGB(76, 209, 115)
#define C_WARN     RGB(245, 178, 66)
#define C_TEXT     RGB(238, 242, 248)
#define C_DIM      RGB(142, 156, 178)

static int launcher_mode, rotate_panel = 1;
enum { SYSTEM_MENU, INITRAMFS_MENU, WAITING_FOR_SYSTEM };
static int boot_phase, pending_launch;
static struct {
    int delay, period, held;
    int64_t next_ms;
} repeat[8];
static uint16_t *fb_mem;
static int fb_fd = -1, fb_xres = 320, fb_yres = 480, fb_stride16 = 320;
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

static void present(void)
{
    if (rotate_panel) rotate565(fb_mem,fb_stride16,back,W,H,0,H,0,W);
    else for (int y=0;y<H;y++) copy565(fb_mem+y*fb_stride16,back+y*W,W);
}

static void fb_reinit(void)
{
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

static void open_inputs(int grab)
{
    for (int i = 0; i < 8; i++) {
        if (evfds[i] >= 0) continue;
        char p[32]; snprintf(p, sizeof(p), "/dev/input/event%d", i);
        int fd = open(p, O_RDONLY | O_NONBLOCK);
        if (fd < 0) continue;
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
static int testing_pad, axis_seen[4], axes[4];
static unsigned char held[8][KEY_MAX+1], tested[KEY_MAX+1];
static int64_t pwr_down_ms;
static int pwr_hold_fired;
#define POWER_HOLD_MS 1500

static void begin_pad_test(void)
{
    memset(volume_keys, 0, sizeof(volume_keys));
    static const int code[]={ABS_X,ABS_Y,ABS_RX,ABS_RY};
    memset(held,0,sizeof(held)); memset(tested,0,sizeof(tested)); memset(axis_seen,0,sizeof(axis_seen));
    for(int d=0;d<8;d++) {
        if(evfds[d]<0) continue;
        unsigned char supported[(ABS_MAX+8)/8]={0};
        if(ioctl(evfds[d],EVIOCGBIT(EV_ABS,sizeof(supported)),supported)<0) continue;
        for(int i=0;i<4;i++) {
            struct input_absinfo a;
            if((supported[code[i]/8] & (1u<<(code[i]%8))) && ioctl(evfds[d],EVIOCGABS(code[i]),&a)==0) {
                axes[i]=a.value; axis_seen[i]=1;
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
        if (down && (e->code == KEY_ESC || e->code == 174)) return EV_B;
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
            if (!action) set_volume(vol_cur + (bit == 1 ? 4 : -4));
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
    int pr = nfd > 0 ? poll(p, nfd, timeout_ms) : 0;

    static int stick_x, stick_y, base_x = -1, base_y = -1;
    for (int k = 0; pr > 0 && k < nfd; k++) {
        if (!p[k].revents) continue;
        /* A returned UI action must leave later keypresses queued in evdev. */
        struct input_event ev[1];
        int n = read(p[k].fd, ev, sizeof(ev));
        if (n <= 0) { if (errno != EAGAIN) { close(evfds[map[k]]); evfds[map[k]] = -1; } continue; }
        for (int j = 0; j < n / (int)sizeof(ev[0]); j++) {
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
                if (testing_pad) return pad_event(map[k], &ev[j]);
                continue;
            }
            if (testing_pad) return pad_event(map[k], &ev[j]);
            if (launcher_mode && ev[j].type == EV_KEY &&
                (ev[j].code == KEY_VOLUMEUP || ev[j].code == KEY_VOLUMEDOWN))
                return launcher_volume_event(map[k], &ev[j]);
            if (ev[j].type == EV_KEY && (launcher_mode ? menu_accept_key(map[k], &ev[j]) : ev[j].value >= 1)) {
                switch (ev[j].code) {
                case 103: return EV_UP;
                case 108: return EV_DOWN;
                case 105: return EV_LEFT;
                case 106: return EV_RIGHT;
                case 158: case 28: case 315: return EV_A; /* A (Bottom), Enter, or START */
                case 352: case 1:   return EV_B;          /* B (Right) or Esc */
                case 139: case KEY_X: return EV_X;
                case 412: case 312: return EV_TAB_PREV;   /* L1 / L2 */
                case 407: case 313: return EV_TAB_NEXT;   /* R1 / R2 */
                case 115: set_volume(vol_cur + 4); return EV_NONE;
                case 114: set_volume(vol_cur - 4); return EV_NONE;
                case 174: return EV_EXIT;
                }
            } else if (ev[j].type == EV_ABS) {
                if (ev[j].code == 0) {
                    if (base_x < 0) base_x = ev[j].value;
                    int d = ev[j].value - base_x;
                    int s = d < -300 ? -1 : d > 300 ? 1 : 0;
                    if (s != stick_x) { stick_x = s; if (s < 0) return EV_LEFT; if (s > 0) return EV_RIGHT; }
                } else if (ev[j].code == 1) {
                    if (base_y < 0) base_y = ev[j].value;
                    int d = ev[j].value - base_y;
                    int s = d < -300 ? -1 : d > 300 ? 1 : 0;
                    if (s != stick_y) { stick_y = s; if (s < 0) return EV_UP; if (s > 0) return EV_DOWN; }
                }
            }
        }
    }
    if (pwr_down_ms > 0 && !pwr_hold_fired && (monotonic_ms() - pwr_down_ms) >= POWER_HOLD_MS) {
        pwr_hold_fired = 1;
        return EV_POWER_HOLD;
    }
    return EV_NONE;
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

static unsigned menu_char(unsigned char c)
{
    return (c >= 32 && c <= 126 ? c : '?') - 32;
}

static uint16_t mix565(uint16_t base, uint16_t light, int a);

struct face {
    const struct menu_glyph *glyphs;
    const unsigned char *pixels;
    float density;
};

static const struct face *menu_face(float scale, int title)
{
    static const struct face faces[][2] = {
        {{body_glyphs,body_pixels,1}, {title_glyphs,title_pixels,1}},
        {{body_hd_glyphs,body_hd_pixels,2.25f}, {title_hd_glyphs,title_hd_pixels,2.25f}},
        {{body_fhd_glyphs,body_fhd_pixels,3.375f}, {title_fhd_glyphs,title_fhd_pixels,3.375f}}
    };
    return &faces[scale<=1 ? 0 : scale<=2.25f ? 1 : 2][title!=0];
}

static int glyph_advance(const struct face *f, char ch, float scale)
{
    return (int)(f->glyphs[menu_char(ch)].advance*scale/f->density+.5f);
}

static int label_width(const char *s, float scale)
{
    const struct face *face=menu_face(scale,0);
    int width=0;
    for (; *s; s++) width+=glyph_advance(face,*s,scale);
    return width;
}

static int coverage(const unsigned char *mask, int i)
{
    return (i&1) ? mask[i/2]&15 : mask[i/2]>>4;
}

/* When baking a menu row, retain coverage and which of its two inks it uses. */
static uint8_t *row_ink;
static inline void paint_mask(int x,int y,int alpha,uint16_t color)
{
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

static void menu_label_clipped(int x,int y,const char *s,uint16_t color,float scale,int title,int top,int end)
{
    const struct face *f=menu_face(scale,title);
    float ratio=scale/f->density;
    for (;*s;s++) {
        const struct menu_glyph *g=&f->glyphs[menu_char(*s)];
        draw_mask(f->pixels+g->offset,g->w,g->h,x+(int)roundf(g->x*ratio),y+(int)roundf(g->y*ratio),
                  (int)(g->w*ratio+.5f),(int)(g->h*ratio+.5f),color,top,end);
        x+=glyph_advance(f,*s,scale);
    }
}

static void menu_label(int x,int y,const char *s,uint16_t color,float scale,int title)
{
    menu_label_clipped(x,y,s,color,scale,title,0,H);
}

struct boot_target { const char *name, *detail; int code; const char *description; };
#include "launcher-board.h"
#include "glass-backdrop.h"

#define NTARGETS ((int)(sizeof(targets) / sizeof(targets[0])))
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

struct list_layout { float scale; int pad, top, row, rows, end, foot; };

static struct list_layout list_layout(int count)
{
    struct list_layout l;
    l.scale = fminf(W/480.f,H/320.f);
    l.pad = smaller(W,H)/16;
    l.foot = H-l.pad-16*l.scale;
    l.top = 2*l.pad + (H >= 200*l.scale ? 32 : 16)*l.scale;
    int space = l.foot-l.pad-l.top;
    int desired = (H < 200*l.scale ? 23 : 38)*l.scale;
    l.rows = smaller(count, smaller(6,space/desired));
    if (l.rows < 1) l.rows = 1;
    l.row = smaller(46*l.scale,space/l.rows);
    l.end = l.top + l.rows*l.row;
    return l;
}

static uint16_t dither565(int r, int g, int b, int x, int y)
{
    static const uint8_t bayer[64] = {
         0,48,12,60, 3,51,15,63, 32,16,44,28,35,19,47,31,
         8,56, 4,52,11,59, 7,55, 40,24,36,20,43,27,39,23,
         2,50,14,62, 1,49,13,61, 34,18,46,30,33,17,45,29,
        10,58, 6,54, 9,57, 5,53, 42,26,38,22,41,25,37,21
    };
    int bias = 4*bayer[(y&7)*8+(x&7)]+2;
    return ((r*31+bias)/255<<11) | ((g*63+bias)/255<<5) | (b*31+bias)/255;
}

/* Cache both the illuminated glass and its backdrop; dither after compositing. */
static void draw_wall(const struct list_layout *l)
{
    if (!wall || canvas->cached_end!=l->end || canvas->cached_row!=l->row || canvas->cached_theme!=theme) {
        if (!wall) wall = malloc((size_t)W*H*sizeof(*wall));
        if (!wall) { perror("allocate launcher backdrop"); exit(1); }
        canvas->cached_end=l->end; canvas->cached_row=l->row; canvas->cached_theme=theme;
        int step = smaller((GLASS_W-1)*1024/W,(GLASS_H-1)*1024/H);
        int start_x = ((GLASS_W-1)*1024-step*W)/2;
        int start_y = ((GLASS_H-1)*1024-step*H)/2;
        int x0=l->pad, x1=W-x0-1, y0=l->top-l->pad/3, y1=l->end+l->pad/3-1;
        int radius = smaller(24*l->scale,l->row/2);
        for (int y=0; y<H; y++) {
            int dy=smaller(y-y0,y1-y);
            for (int x=0; x<W; x++) {
                int dx=smaller(x-x0,x1-x), edge=smaller(dx,dy);
                float dist=edge+.5f;
                if(dx<radius && dy<radius)
                    dist=radius-sqrtf((radius-dx-.5f)*(radius-dx-.5f)+(radius-dy-.5f)*(radius-dy-.5f));
                edge=(int)floorf(dist);
                int bend=edge>=0 && edge<radius ? (radius-edge)*(radius-edge)/radius : 0;
                /* Refraction follows the inward normal of the rounded rim. */
                int nx=dx<radius ? radius-dx : 0, ny=dy<radius ? radius-dy : 0;
                int total=nx+ny;
                int bx=total ? (bend*nx+total/2)/total : 0;
                int by=total ? (bend*ny+total/2)/total : 0;
                int u=start_x+step*clamp_coord(x+(x-x0<x1-x ? bx : -bx),W);
                int v=start_y+step*clamp_coord(y+(y-y0<y1-y ? by : -by),H);
                int fx=(u>>2)&255, fy=(v>>2)&255;
                const uint8_t *p=glass_rgb+3*((v>>10)*GLASS_W+(u>>10));
                int rgb[3];
                static const int tint[][3]={{18,36,64},{65,32,74},{8,61,58}};
                const int shine[3]={218,242,255};
                for (int k=0;k<3;k++) {
                    static const int channels[][3]={{0,1,2},{2,0,1},{0,2,1}};
                    int ch=channels[theme][k];
                    int hi=p[ch]*(256-fx)+p[3+ch]*fx;
                    int lo=p[3*GLASS_W+ch]*(256-fx)+p[3*GLASS_W+3+ch]*fx;
                    int c=(hi*(256-fy)+lo*fy+32768)>>16;
                    if (dist>-.5f) {
                        int original=c;
                        c=(c*21+tint[theme][k]*11)/32;
                        int light=12*((x1-x)*(y1-y)+(x-x0)*(y-y0))/((x1-x0)*(y1-y0));
                        int glow=(int)((7+light*.55f)/(1.f+fabsf(dist-1.f)*.60f));
                        int stripe=abs(3*(x-x0)+(y-y0)-(x1-x0));
                        if (stripe<(x1-x0)/2) glow+=3-6*stripe/(x1-x0);
                        c=(c*(32-glow)+shine[k]*glow)/32;
                        if(dist<.5f) c=original+(int)((c-original)*(dist+.5f));
                    }
                    rgb[k]=c;
                }
                wall[y*W+x]=dither565(rgb[0],rgb[1],rgb[2],x,y);
            }
        }
    }
    copy565(back,wall,(size_t)W*H);
}

static const struct boot_target tools[] = {
    {"Settings", "Display, performance, time", -3, "Adjust display and performance, set the date and time, run benchmarks, inspect the system and test the controls."},
};
#define MENU_COUNT (NTARGETS+(int)(sizeof(tools)/sizeof(tools[0])))

static const struct boot_target *target_at(int index)
{
    return index < NTARGETS ? &targets[index] : &tools[index-NTARGETS];
}

/* A moving inner lens leaves a margin between focus and the rim of the main pane. */
static void draw_focus_lens(int x, int y, int w, int h, int r)
{
    const uint16_t tint=RGB(207,243,255);
    for (int j=0;j<h;j++) {
        int dy=smaller(j,h-1-j);
        int middle=w/2;
        int inset=smaller(middle,dy>r?dy:r);
        uint16_t *dst=back+(y+j)*W+x;
        const uint16_t *src=wall+(y+j)*W+x;
        int base=5+3*(h-j)/h;
        int weight=base+(int)(4/(1+fabsf(dy-1.5f)));
        int i=inset;
#ifdef __ARM_NEON
        for(;i+8<=w-inset;i+=8)
            vst1q_u16(dst+i,lerp565x8(vld1q_u16(src+i),vdupq_n_u16(tint),weight));
#endif
        for(;i<w-inset;i++) dst[i]=mix565(src[i],tint,weight);
        for(i=0;i<inset;i++) {
            float edge=smaller(dy,i)+.5f;
            if(i<r && dy<r) edge=r-sqrtf((r-i-.5f)*(r-i-.5f)+(r-dy-.5f)*(r-dy-.5f));
            if(edge<=-.5f) continue;
            int a=base+(int)(4/(1+fabsf(edge-2)));
            if(edge<.5f) a=(int)(a*(edge+.5f));
            dst[i]=mix565(src[i],tint,a);
            dst[w-1-i]=mix565(src[w-1-i],tint,a);
        }
    }
}

#include "menu-pages.h"
static void draw_list_row(int n,int baseline,struct list_layout l,int top,int end)
{
    float s=l.scale;
    int left=l.pad+18*s,right=W-left-8*s;
    uint16_t white=RGB(250,252,255),ice=RGB(198,228,245);
    char detail[8];
    const struct boot_target *t=target_at(n);
    snprintf(detail,sizeof(detail),"%02d",n+1);
    menu_label_clipped(left,baseline,detail,ice,s,0,top,end);
    icon(t->code+3,left+24*s,baseline-2*s,s,ice,top,end);
    menu_label_clipped(left+51*s,baseline,t->name,white,s,0,top,end);
    int desc_x=right-label_width(t->detail,s);
    if (desc_x>=left+label_width(t->name,s)+62*s)
        menu_label_clipped(desc_x,baseline,t->detail,ice,s,0,top,end);
}

static void draw_list_footer(struct list_layout l,int visual)
{
    const int count=MENU_COUNT;
    float s=l.scale;
    uint16_t white=RGB(250,252,255),ice=RGB(198,228,245);
    char detail[24];
    snprintf(detail,sizeof(detail),"%d / %d",(visual+128)/256+1,count);
    menu_label((W-label_width(detail,s))/2,l.foot,detail,ice,s,0);
    const char *action=target_at((visual+128)/256)->code<0 ? "A   Open" : "A   Start";
    menu_label(W-l.pad-label_width(action,s),l.foot,action,white,s,0);
}

static const int lcd_test_controls[]={LCD_SATURATION,LCD_LIFT,LCD_BRIGHTNESS,LCD_CONTRAST,LCD_GAMMA,LCD_LIGHT};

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
    menu_label(x,l.pad,"LCD test pattern",white,s,1);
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
    int row=lcd_test_controls[lcd_test_row];
    char value[32], label[100];
    setting_value(row,value,sizeof(value));
    snprintf(label,sizeof(label),"%s   < %s >",settings[row].name,value);
    menu_label(x,detail_y+ramp+l.pad/2,label,white,s,0);
    menu_label(x,l.foot,notice[0]?notice:"Up/Down   Setting   Left/Right   Adjust   B   Back",white,s,0);
}

/* Offset is in 1/256 rows, relative to the selected item. */
static void draw_launcher(int index, int opened, const char *key, int diagnostic, int seconds, int offset)
{
    int count = MENU_COUNT;
    struct list_layout l = list_layout(count);
    if(opened==SETTINGS && lcd_test) {
        draw_lcd_test(l);
        return;
    }
    float s=l.scale;
    uint16_t white=RGB(250,252,255), ice=RGB(198,228,245);
    char detail[100], footer[96];
    draw_wall(&l);
    static const uint16_t enamel[]={RGB(245,253,255),RGB(123,213,225),RGB(190,251,238)};
    int mark=(int)(40*s+.5f);
    for(int face=0;face<3;face++)
        draw_mask(logo_faces[face],80,80,l.pad,l.pad-7*s,mark,mark,enamel[face],0,H);
    const char *heading=launcher_title;
    if(opened==SYSTEM) heading=settings[SYSTEM_INFO].name;
    else if(opened==CONTROLS) heading=setting_groups[GROUP_CONTROLS].name;
    else if(opened==SETTINGS) heading=settings_group<0 ? target_at(index)->name : setting_groups[settings_group].name;
    menu_label(l.pad+45*s,l.pad,heading,white,s,H>=200*s && W>=350*s);
    snprintf(detail,sizeof(detail),"%s   %s",battery_label,clock_label);
    int status_x=W-l.pad-label_width(detail,s);
    int battery_x=status_x-23*s, battery_y=l.pad+2*s;
    icon(13,battery_x,battery_y,s,ice,0,H);
    if(battery_level>0) fill_rect(battery_x+4*s,battery_y+8*s,
                                  (10*s*battery_level+99)/100,5*s,white);
    menu_label(status_x,l.pad+4*s,detail,white,s,0);
    int visual=clamp_coord(index*256-offset,(count-1)*256+1);
    if (!opened) {
        int camera=smaller(visual,(count-l.rows)*256);
        int focus_y=l.top+(visual-camera)*l.row/256;
        draw_focus_lens(l.pad+5*s,focus_y+2*s,W-2*l.pad-16*s,l.row-4*s,
                        smaller(11*s,(l.row-4*s)/2));
        for (int n=camera/256; n<count; n++) {
            int y=l.top+n*l.row-camera*l.row/256;
            if (y>=l.end) break;
            draw_list_row(n,y+(l.row-16*s)/2,l,l.top,l.end);
        }
        if (count>l.rows) {
            int track=l.end-l.top-8*s, thumb=track*l.rows/count;
            int x=W-l.pad-6*s, y=l.top+4*s;
            fill_rect(x,y,2*s,track,RGB(64,101,135));
            fill_rect(x,y+(int)((int64_t)camera*(track-thumb)/((count-l.rows)*256)),
                      2*s,thumb,ice);
        }
    } else {
        draw_page(opened,index,l);
    }
    if (pending_launch) snprintf(footer,sizeof(footer),"Opening after storage is ready    B   Cancel");
    else if (seconds>=0) snprintf(footer,sizeof(footer),"Boot in %d s",seconds);
    else snprintf(footer,sizeof(footer),"%s",opened==SETTINGS ?
                  (notice[0]?notice:settings_group==GROUP_BINDINGS?
                   "Left/Right   Change    A   Save    X   Reset    B   Back":
                   settings_group<0 || setting_groups[settings_group].rows[subrow]==SYSTEM_INFO?
                   "A   Open    B   Back":settings_group==GROUP_BENCHMARKS?"A   Run    B   Back":
                   "Left/Right   Change    B   Back") :
                  opened==SYSTEM?"Up/Down   Scroll    B   Back":opened==CONTROLS?"ESC   Back":opened?"B   Back":"X   Info");
    menu_label(l.pad,l.foot,footer,white,s,0);
    if (!opened) {
        draw_list_footer(l,visual);
    }
}

static int64_t monotonic_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC,&ts);
    return (int64_t)ts.tv_sec*1000 + ts.tv_nsec/1000000;
}

#include "menu-scroll.h"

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

static void close_hdmi(void)
{
    if (!hdmi_scanout) return;
    munmap(hdmi_scanout,hdmi_map_bytes);
    hdmi_scanout=NULL;
    free_scroll(hdmi.scroll);
    free(hdmi.target);
    free(hdmi.previous);
    free(hdmi.backdrop);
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
    if (hdmi_scanout) return 0;
    int fd=open("/dev/fb1",O_RDWR|O_CLOEXEC);
    if (fd<0) return 0;
    struct fb_var_screeninfo v;
    struct fb_fix_screeninfo f;
    if (ioctl(fd,FBIOGET_FSCREENINFO,&f) || strncmp(f.id,"OpenATM HDMI",sizeof(f.id))
        || ioctl(fd,FBIOGET_VSCREENINFO,&v) || v.xoffset || v.yoffset || v.bits_per_pixel!=16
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

static void render_output(struct menu_surface *output,int index,int opened,const char *key,
                          int diagnostic,int seconds,int offset,int transition,int fade)
{
    canvas=output;
    size_t bytes=(size_t)W*H*sizeof(*back);
    struct list_layout l=list_layout(MENU_COUNT);
    int visual=clamp_coord(index*256-offset,(MENU_COUNT-1)*256+1);
    if (!opened && !output->scroll) output->scroll=prepare_scroll(l);
    struct scroll_layer *c=output->scroll;
    int fast=!opened && !transition && fade==32 && c && c->visual>=0 &&
             c->last_theme==theme && c->seconds==seconds &&
             !strcmp(c->battery,battery_label) && !strcmp(c->clock,clock_label);
    int has_frame=output->cached_row!=0;
    int prepared=transition && output->prepared_page==opened+1 && output->prepared_item==index &&
        c && c->last_theme==theme && !strcmp(c->battery,battery_label) && !strcmp(c->clock,clock_label);
    output->prepared_page=0;
    if (fade<32 && !output->target) output->target=malloc(bytes);
    int sparse_fade=has_frame && c && output->target && output->previous &&
        (fade<32 || (output->fading && !transition && output->target_revision==menu_revision));
    if (fast) {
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
            draw_launcher(index,opened,key,diagnostic,seconds,offset);
            /* A newly plugged output already shows the destination of the fade. */
            if (fade<32 && output->previous) copy565(output->previous,back,bytes/2);
        }
        if(c) {
            c->lens_top=-1;
            c->seconds=seconds;
            c->last_theme=theme;
            strcpy(c->battery,battery_label);
            strcpy(c->clock,clock_label);
        }
    }
    output->fading=sparse_fade && fade<32;
    if(c) c->visual=!opened && fade==32?visual:-1;
    if (fast) present_scroll(c,l,output==&lcd?fb_mem:hdmi_scanout,
                             output==&lcd?fb_stride16:hdmi_stride,output==&lcd && rotate_panel);
    else if (sparse_fade) {
        if(fade || !transition)
            present_dirty(c,0,H,output==&lcd?fb_mem:hdmi_scanout,
                          output==&lcd?fb_stride16:hdmi_stride,output==&lcd && rotate_panel);
    }
    else if (output==&lcd) present();
    else if (hdmi_stride==W) copy565(hdmi_scanout,back,bytes/2);
    else for(int y=0;y<H;y++) copy565(hdmi_scanout+y*hdmi_stride,back+y*W,W);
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

static int run_launcher(int diagnostic)
{
    const char *keys[] = {"","Up","Down","Left","Right","A","B","X"};
    int index = 0, opened = 0, key = EV_NONE, redraw = 1, shown = -2;
    int count = MENU_COUNT;
    load_ddr_rates();
    sample_ddr_receipt();
    load_settings();
    load_bindings();
    load_bench_results();
    notice[0]=0;
    header_status();
    int64_t refresh=monotonic_ms()+1000;
    int64_t deadline = diagnostic ? 0 : monotonic_ms()+5000;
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
        int launch_now=0;
        if (boot_phase==INITRAMFS_MENU && access("/newroot/tmp/openatm-menu-root",F_OK)==0) {
            if (chroot("/newroot") || chdir("/")) return 1;
            int ack=open("/tmp/openatm-menu-adopted",O_CREAT|O_WRONLY|O_EXCL,0600);
            if (ack<0) return 1;
            close(ack);
            boot_phase=WAITING_FOR_SYSTEM;
        }
        if (boot_phase==WAITING_FOR_SYSTEM && access("/tmp/openatm-system-ready",F_OK)==0) {
            boot_phase=SYSTEM_MENU;
            setenv("OPENATM_USERDATA","1",1);
            load_settings();
            load_bindings();
            load_bench_results();
            header_status();
            launch_now=pending_launch;
            pending_launch=0;
            notice[0]=0;
            redraw=1;
        }
        int64_t now=monotonic_ms();
        int ms=deadline ? (int)(deadline-now) : 0;
        if (deadline && ms<=0) break;
        int seconds=deadline ? (ms+999)/1000 : -1;
        int tick=now>=refresh;
        int status_changed=0;
        if(tick) {
            char battery[sizeof battery_label], clock[sizeof clock_label];
            strcpy(battery,battery_label);
            strcpy(clock,clock_label);
            header_status();
            status_changed=refresh_hdmi() || strcmp(battery,battery_label) ||
                           strcmp(clock,clock_label) || opened==SYSTEM || opened==SETTINGS;
            refresh=now+1000;
        }
        if (redraw || status_changed || (test_dirty && now>=pad_frame) || seconds!=shown || (started && now>=next_frame)) {
            if (redraw || status_changed || test_dirty) menu_revision++;
            if (opened!=last_opened) {
                fading=1;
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
            if (hdmi_scanout) {
                render_output(&hdmi,index,opened,keys[key],diagnostic,seconds,offset,opened!=last_opened,fading?weight:32);
            }
            test_dirty=0; pad_frame=now+32;
            if (weight==32) { started=0; fading=0; }
            else next_frame=started+((now-started)/FRAME_MS+1)*FRAME_MS;
            if (diagnostic && redraw) {
                printf("key=%s item=%d open=%d group=%d row=%d\n",keys[key],index,opened,settings_group,subrow);
                fflush(stdout);
            }
            shown=seconds; last_opened=opened; redraw=0;
        }
        int timeout=deadline ? smaller(ms,100) : 500;
        if(test_dirty) timeout=smaller(timeout,clamp_coord((int)(pad_frame-now),33));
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
        if (pending_launch && ev!=EV_B && ev!=EV_POWER_HOLD) continue;
        if (ev==EV_B || ev==EV_POWER_HOLD) pending_launch=0;
        if (ev == EV_POWER_SHORT) {
            for (int i=0; i<NTARGETS; i++) {
                if (targets[i].code != 6) continue;
                index=i; opened=LIST; redraw=1; deadline=0; started=0;
                break;
            }
            continue;
        }
        if (ev == EV_POWER_HOLD) {
            printf("power=hold_poweroff\n");
            fflush(stdout);
            wait_power_release();
            close_inputs();
            close_hdmi();
            if (diagnostic) {
                system("/bin/sh /bin/openatm-start 6");
                fb_reinit();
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
        key=ev;
        deadline=0;
        if(opened!=LAUNCH_ERROR || ev==EV_B) notice[0]=0;
        const struct boot_target *t=target_at(index);
        if (ev==EV_B) {
            if(lcd_test) lcd_test=0;
            else if(opened==SYSTEM) { opened=SETTINGS; subrow=0; }
            else if(opened==CONTROLS) { opened=SETTINGS; testing_pad=0; subrow=GROUP_CONTROLS; }
            else if(opened==SETTINGS && settings_group>=0) {
                subrow=settings_group;
                settings_group=-1;
            } else { opened=LIST; testing_pad=0; subrow=0; }
        }
        else if(ev==EV_X && !opened) opened=DETAILS;
        else if(ev==EV_A && (!opened || opened==DETAILS)) {
            subrow=0;
            if(t->code<0) {
                opened=SETTINGS;
                settings_group=-1;
                if(request_menu_storage()<0) snprintf(notice,sizeof(notice),"Internal storage unavailable");
            } else if(boot_phase && t->code!=6 && t->code!=3) {
                if(request_menu_storage()==0) pending_launch=1;
                else {
                    snprintf(notice,sizeof(notice),"Internal storage unavailable");
                    opened=LAUNCH_ERROR;
                }
                redraw=1;
                continue;
            } else if(!diagnostic) break;
            else {
                char command[96];
                snprintf(command,sizeof(command),"/bin/sh /bin/openatm-start %d",t->code);
                close_inputs();
                close_hdmi();
                int status=system(command);
                refresh_hdmi();
                fb_reinit();
                load_settings();
                lcd.prepared_page=0;
                if (lcd.scroll) lcd.scroll->visual=-1;
                open_inputs(1);
                if(status!=0) {
                    read_line("/tmp/openatm-launch-error",notice,sizeof(notice));
                    if(!notice[0]) strcpy(notice,"This target needs the full multiboot image.");
                    opened=LAUNCH_ERROR;
                } else opened=LIST;
            }
        } else if(opened==SETTINGS) {
            if(lcd_test) {
                if(ev==EV_UP || ev==EV_DOWN)
                    lcd_test_row=clamp_coord(lcd_test_row+(ev==EV_DOWN?1:-1),sizeof(lcd_test_controls)/sizeof(lcd_test_controls[0]));
                if(ev==EV_LEFT || ev==EV_RIGHT) {
                    int rc=boot_phase ? -1 : change_setting(lcd_test_controls[lcd_test_row],ev==EV_RIGHT?1:-1);
                    if(rc==-2) strcpy(notice,"Could not save to storage");
                    else if(rc) strcpy(notice,"Limit reached or driver unavailable");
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
                        settings_group=subrow;
                        subrow=0;
                        if(settings_group==GROUP_BINDINGS) read_bindings();
                    }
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
                int row=setting_groups[settings_group].rows[subrow];
                if(row==SYSTEM_INFO && (ev==EV_A || ev==EV_RIGHT)) {
                    opened=SYSTEM;
                    subrow=0;
                }
                if(ev==EV_A && row==LCD_TEST) {
                    lcd_test=1;
                    lcd_test_row=0;
                }
                if(ev==EV_A && row>=BENCH_CPU && row<=BENCH_SD) {
                    if(boot_phase) strcpy(notice,"Loading storage");
                    else start_bench(row);
                }
                if(row!=SYSTEM_INFO && (ev==EV_LEFT || ev==EV_RIGHT)) {
                    if(boot_phase) strcpy(notice,"Loading saved settings");
                    else if(row!=MEMORY && row!=LAST_DDR && !(row==DDR_CLOCK && !ddr_count) &&
                            (row<BENCH_CPU || row>=IDLE_DIM)) {
                        int rc=change_setting(row,ev==EV_RIGHT?1:-1);
                        if(rc==-2) strcpy(notice,"Could not save to storage");
                        else if(rc) strcpy(notice,"Limit reached or driver unavailable");
                        else {
                            strcpy(notice,getenv("OPENATM_USERDATA")?"Saved":"Saved for this session");
                            header_status();
                        }
                    }
                }
            }
        } else if(opened==SYSTEM && (ev==EV_UP || ev==EV_DOWN)) {
            int pages=13-page_rows(list_layout(count))+1;
            subrow=clamp_coord(subrow+(ev==EV_DOWN?1:-1),pages>0?pages:1);
        }
        else if (!opened) {
            if(ev<EV_UP || ev>EV_RIGHT) continue;
            int step= ev==EV_UP || ev==EV_LEFT ? -1 : 1;
            int next=clamp_coord(index+step,count);
            if (index==next) continue;
            index=next;
            from=offset+step*256;
            started=monotonic_ms(); fading=0;
        }
        redraw=1;
    }
    close_inputs();
    close_hdmi();
    free_scroll(lcd.scroll);
    free(lcd.target);
    free(lcd.previous);
    return targets[index].code;
}

int main(int argc, char **argv)
{
    if(argc==2 && !strcmp(argv[1],"--apply-boot-lcd")) {
        early_lcd_dir="/mnt/userdata/config/";
        return load_lcd_settings(1) ? 1 : 0;
    }
    if(argc==3 && !strcmp(argv[1],"--bench")) {
        for(int i=BENCH_CPU;i<=BENCH_SD;i++) {
            if(strcmp(argv[2],settings[i].name)) continue;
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
    launcher_mode = diagnostic || (argc > 1 && !strcmp(argv[1], "--bootmenu"));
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
    rotate_panel = fb_yres > fb_xres;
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
    if (launcher_mode) return run_launcher(diagnostic);
    run_shell_ui();
    return 0;
}
