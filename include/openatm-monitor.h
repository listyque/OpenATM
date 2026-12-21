#ifndef OPENATM_MONITOR_API_H
#define OPENATM_MONITOR_API_H

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef __linux__
#include <dlfcn.h>
#endif

enum { OPENATM_MONITOR_W = 132, OPENATM_MONITOR_H = 34, OPENATM_MONITOR_CORES = 8 };

struct openatm_cpu_ticks { uint64_t total, idle; };

struct openatm_monitor {
    uint64_t fps_since, sample_at;
    unsigned frames, present_us, revision;
    int fps;
    bool enabled, log;
    struct openatm_cpu_ticks cpu[OPENATM_MONITOR_CORES];
    char lines[4][22];
    uint16_t pixels[OPENATM_MONITOR_W * OPENATM_MONITOR_H];
};

static inline int openatm_monitor_cpu(const char *text, struct openatm_cpu_ticks *last)
{
    unsigned long long t[8] = {0};
    struct openatm_cpu_ticks now = {0, 0}, old = *last;
    if (sscanf(text, "%llu %llu %llu %llu %llu %llu %llu %llu",
               &t[0], &t[1], &t[2], &t[3], &t[4], &t[5], &t[6], &t[7]) >= 4) {
        for (unsigned i = 0; i < 8; ++i) now.total += t[i];
        now.idle = t[3] + t[4];
    }
    *last = now;
    if (!old.total || now.total <= old.total || now.idle < old.idle) return -1;
    uint64_t elapsed = now.total - old.total, idle = now.idle - old.idle;
    return idle <= elapsed ? (int)((100 * (elapsed - idle) + elapsed / 2) / elapsed) : -1;
}

static inline int openatm_monitor_read(const char *path, int maximum)
{
    FILE *file = path ? fopen(path, "r") : NULL;
    if (!file) return -1;
    int value;
    int fields = fscanf(file, "%d", &value);
    fclose(file);
    return fields == 1 && value >= 0 && value <= maximum ? value : -1;
}

static inline int openatm_monitor_gpu(uint64_t ms)
{
#ifdef __linux__
    static int (*poll_gpu)(uint64_t);
    static bool resolved;
    if (!resolved) {
        resolved = true;
        const char *enabled = getenv("OPENATM_MONITOR_HWPERF");
        if (!enabled || strcmp(enabled, "0")) {
            void *driver = dlopen("libopenatm-sgx-monitor.so", RTLD_NOW | RTLD_LOCAL);
            if (driver) {
                poll_gpu = (int (*)(uint64_t))dlsym(driver, "openatm_sgx_monitor_poll");
                if (!poll_gpu) dlclose(driver);
            }
        }
    }
    if (poll_gpu) return poll_gpu(ms);
#else
    (void)ms;
#endif
    return -1;
}

static inline const uint8_t *openatm_monitor_glyph(char ch)
{
    static const char keys[] = "0123456789FPSCUGXM.-%";
    static const uint8_t font[][7] = {
        {14,17,19,21,25,17,14}, {4,12,4,4,4,4,14}, {14,17,1,2,4,8,31},
        {30,1,1,14,1,1,30}, {2,6,10,18,31,2,2}, {31,16,16,30,1,1,30},
        {14,16,16,30,17,17,14}, {31,1,2,4,8,8,8}, {14,17,17,14,17,17,14},
        {14,17,17,15,1,1,14}, {31,16,16,30,16,16,16}, {30,17,17,30,16,16,16},
        {15,16,16,14,1,1,30}, {14,17,16,16,16,17,14}, {17,17,17,17,17,17,14},
        {14,17,16,23,17,17,14}, {17,17,10,4,10,17,17}, {17,27,21,21,17,17,17},
        {0,0,0,0,0,0,4}, {0,0,0,31,0,0,0}, {25,26,2,4,8,11,19},
    };
    const char *entry = strchr(keys, ch);
    return entry && *entry ? font[entry - keys] : NULL;
}

static inline void openatm_monitor_init(struct openatm_monitor *m)
{
    memset(m, 0, sizeof(*m));
    const char *enabled = getenv("OPENATM_MONITOR");
    m->enabled = !enabled || strcmp(enabled, "0") != 0;
    m->log = getenv("OPENATM_MONITOR_LOG") != NULL;
    m->fps = -1;
}

/* The render thread can publish a presentation while the game thread samples. */
static inline void openatm_monitor_present(struct openatm_monitor *m, unsigned elapsed_us)
{
    if (!m->enabled) return;
    __atomic_store_n(&m->present_us, elapsed_us, __ATOMIC_RELAXED);
    __atomic_fetch_add(&m->frames, 1, __ATOMIC_RELAXED);
}

static inline void openatm_monitor_update(struct openatm_monitor *m, uint64_t ms, bool sgx)
{
    if (!m->enabled) return;
    int gpu_busy = sgx ? openatm_monitor_gpu(ms) : -1;
    if (!m->revision) m->fps_since = ms;
    uint64_t interval = ms - m->fps_since;
    if (m->revision && interval < 1000 && ms - m->sample_at < 500) return;
    m->sample_at = ms;
    if (interval >= 1000) {
        unsigned frames = __atomic_exchange_n(&m->frames, 0, __ATOMIC_RELAXED);
        uint64_t fps = (1000ull * frames + interval / 2) / interval;
        m->fps = fps > 999 ? 999 : (int)fps;
        m->fps_since = ms;
    }

    char lines[4][22] = {{0}};
    char fps[4] = "---", present[8] = "--.-", mhz[5] = "---", busy[4] = "---";
    const char *unit = "MS";
    unsigned us = __atomic_load_n(&m->present_us, __ATOMIC_RELAXED);
    if (m->fps >= 0) snprintf(fps, sizeof(fps), "%3d", m->fps);
    if (us >= 1000000) {
        snprintf(present, sizeof(present), "%u.%u", us / 1000000, us / 100000 % 10);
        unit = "S";
    } else if (us) {
        snprintf(present, sizeof(present), "%2u.%u", us / 1000, us / 100 % 10);
    }
    snprintf(lines[0], sizeof(lines[0]), "FPS %s  P %s%s", fps, present, unit);
    if (sgx) {
        int clock = openatm_monitor_read("/sys/module/pvrsrvkm_sgx540_130/parameters/gpu_mhz", 9999);
        int load = gpu_busy >= 0 ? gpu_busy : openatm_monitor_read(getenv("OPENATM_MONITOR_GPU_BUSY"), 100);
        if (clock >= 0) snprintf(mhz, sizeof(mhz), "%3d", clock);
        if (load >= 0) snprintf(busy, sizeof(busy), "%3d", load);
        snprintf(lines[1], sizeof(lines[1]), "SGX %sM  GPU %s%%", mhz, busy);
    }

    unsigned online = 0;
    int load[OPENATM_MONITOR_CORES];
    for (unsigned i = 0; i < OPENATM_MONITOR_CORES; ++i) load[i] = -1;
    FILE *file = fopen("/proc/stat", "r");
    if (file) {
        char line[256];
        while (fgets(line, sizeof(line), file) && strncmp(line, "cpu", 3) == 0) {
            if (line[3] < '0' || line[3] > '9') continue;
            char *end;
            unsigned long core = strtoul(line + 3, &end, 10);
            if (core >= OPENATM_MONITOR_CORES || (*end != ' ' && *end != '\t')) continue;
            online |= 1u << core;
            load[core] = openatm_monitor_cpu(end, &m->cpu[core]);
        }
        fclose(file);
    }
    for (unsigned i = 0; i < OPENATM_MONITOR_CORES; ++i) {
        if (!(online & (1u << i))) m->cpu[i].total = m->cpu[i].idle = 0;
        unsigned row = 2 + i / 4, column = 4 + 4 * (i % 4);
        if (!(online >> (i & ~3u) & 15u)) continue;
        if (i % 4 == 0) memcpy(lines[row], i ? "    " : "CPU%", 4);
        if (load[i] < 0) memcpy(lines[row] + column, "--- ", 4);
        else snprintf(lines[row] + column, sizeof(lines[row]) - column, "%3d ", load[i]);
    }

    if (m->revision && !memcmp(m->lines, lines, sizeof(lines))) return;
    memcpy(m->lines, lines, sizeof(lines));
    if (m->log) fprintf(stderr, "[monitor] %s | %s | %s%s\n", lines[0], lines[1], lines[2], lines[3]);
    memset(m->pixels, 0, sizeof(m->pixels));
    for (unsigned row = 0; row < 4; ++row) {
        for (unsigned i = 0; lines[row][i] && i < 21; ++i) {
            const uint8_t *bits = openatm_monitor_glyph(lines[row][i]);
            if (!bits) continue;
            for (unsigned y = 0; y < 7; ++y)
                for (unsigned x = 0; x < 5; ++x)
                    if (bits[y] & (16u >> x))
                        m->pixels[(row * 8 + y + 1) * OPENATM_MONITOR_W + i * 6 + x + 3] = 0xffff;
        }
    }
    ++m->revision;
}

#endif
