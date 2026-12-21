#ifndef OPENATM_KMS_EGL_H
#define OPENATM_KMS_EGL_H

#include <EGL/egl.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <poll.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

enum {
    OPENATM_GBM_FORMAT_RGB565 = 0x36314752u,   /* 'R','G','1','6' */
    OPENATM_GBM_FORMAT_XRGB8888 = 0x34325258u, /* 'X','R','2','4' */
    OPENATM_GBM_BO_USE_RENDERING = 1u << 2,
    OPENATM_GBM_BO_USE_LINEAR = 1u << 4,
    OPENATM_EGL_PLATFORM_GBM_KHR = 0x31D7,
    OPENATM_DRM_MODE_CONNECTED = 1,
    OPENATM_DRM_MODE_TYPE_PREFERRED = 1u << 3,
    OPENATM_DRM_MODE_PAGE_FLIP_EVENT = 1u,
    OPENATM_KMS_DISPLAY_MODE_LEN = 32,
    OPENATM_KMS_MAX_FBS = 8,
};

struct gbm_device;
struct gbm_surface;
struct gbm_bo;

struct openatm_drm_mode_info {
    uint32_t clock;
    uint16_t hdisplay, hsync_start, hsync_end, htotal, hskew;
    uint16_t vdisplay, vsync_start, vsync_end, vtotal, vscan;
    uint32_t vrefresh;
    uint32_t flags;
    uint32_t type;
    char name[OPENATM_KMS_DISPLAY_MODE_LEN];
};

struct openatm_drm_mode_res {
    int count_fbs;
    uint32_t *fbs;
    int count_crtcs;
    uint32_t *crtcs;
    int count_connectors;
    uint32_t *connectors;
    int count_encoders;
    uint32_t *encoders;
    uint32_t min_width, max_width;
    uint32_t min_height, max_height;
};

struct openatm_drm_mode_connector {
    uint32_t connector_id;
    uint32_t encoder_id;
    uint32_t connector_type;
    uint32_t connector_type_id;
    int connection;
    uint32_t mmWidth, mmHeight;
    int subpixel;
    int count_modes;
    struct openatm_drm_mode_info *modes;
    int count_props;
    uint32_t *props;
    uint64_t *prop_values;
    int count_encoders;
    uint32_t *encoders;
};

struct openatm_drm_event_context {
    int version;
    void (*vblank_handler)(int fd, unsigned int seq, unsigned int sec, unsigned int usec, void *data);
    void (*page_flip_handler)(int fd, unsigned int seq, unsigned int sec, unsigned int usec, void *data);
    void (*page_flip_handler2)(int fd, unsigned int seq, unsigned int sec, unsigned int usec, unsigned int crtc_id, void *data);
    void (*sequence_handler)(int fd, uint64_t seq, uint64_t ns, uint64_t data);
};

struct openatm_kms_fb_slot {
    struct gbm_bo *bo;
    uint32_t fb_id;
    uint32_t handle;
};

struct openatm_kms_egl {
    int kms_fd;
    int gpu_fd;
    uint32_t crtc_id;
    uint32_t connector_id;
    unsigned width;
    unsigned height;
    uint32_t gbm_format;
    struct openatm_drm_mode_info mode;
    void *drm_lib;
    void *gbm_lib;
    struct gbm_device *gbm;
    struct gbm_surface *gbm_surface;
    struct gbm_bo *shown;
    struct gbm_bo *flip_prev;
    struct gbm_bo *queued;
    int flip_pending;
    bool vsync;
    struct openatm_kms_fb_slot fbs[OPENATM_KMS_MAX_FBS];

    struct openatm_drm_mode_res *(*drmModeGetResources)(int fd);
    void (*drmModeFreeResources)(struct openatm_drm_mode_res *ptr);
    struct openatm_drm_mode_connector *(*drmModeGetConnector)(int fd, uint32_t id);
    void (*drmModeFreeConnector)(struct openatm_drm_mode_connector *ptr);
    int (*drmPrimeFDToHandle)(int fd, int prime_fd, uint32_t *handle);
    int (*drmCloseBufferHandle)(int fd, uint32_t handle);
    int (*drmModeAddFB2)(int fd, uint32_t width, uint32_t height, uint32_t pixel_format,
                         const uint32_t bo_handles[4], const uint32_t pitches[4],
                         const uint32_t offsets[4], uint32_t *buf_id, uint32_t flags);
    int (*drmModeRmFB)(int fd, uint32_t buf_id);
    int (*drmModeSetCrtc)(int fd, uint32_t crtc_id, uint32_t fb_id, uint32_t x, uint32_t y,
                          uint32_t *connectors, int count, struct openatm_drm_mode_info *mode);
    int (*drmModePageFlip)(int fd, uint32_t crtc_id, uint32_t fb_id, uint32_t flags, void *user_data);
    int (*drmHandleEvent)(int fd, struct openatm_drm_event_context *evctx);

    struct gbm_device *(*gbm_create_device)(int fd);
    void (*gbm_device_destroy)(struct gbm_device *gbm);
    struct gbm_surface *(*gbm_surface_create)(struct gbm_device *gbm, uint32_t width, uint32_t height,
                                              uint32_t format, uint32_t flags);
    void (*gbm_surface_destroy)(struct gbm_surface *surface);
    struct gbm_bo *(*gbm_surface_lock_front_buffer)(struct gbm_surface *surface);
    void (*gbm_surface_release_buffer)(struct gbm_surface *surface, struct gbm_bo *bo);
    int (*gbm_surface_has_free_buffers)(struct gbm_surface *surface);
    int (*gbm_bo_get_fd)(struct gbm_bo *bo);
    uint32_t (*gbm_bo_get_stride)(struct gbm_bo *bo);
    uint32_t (*gbm_bo_get_offset)(struct gbm_bo *bo, int plane);
};

static inline bool openatm_kms_available(void)
{
    const char *backend = getenv("OPENATM_EGL_BACKEND");
    if (backend) {
        if (strcmp(backend, "fbdev") == 0)
            return false;
        if (strcmp(backend, "kms") == 0)
            return true;
    }
    if (access("/dev/dri/renderD128", R_OK | W_OK) != 0)
        return false;
    for (int i = 0; i < 4; ++i) {
        char path[32];
        snprintf(path, sizeof(path), "/dev/dri/card%d", i);
        if (access(path, R_OK | W_OK) == 0)
            return true;
    }
    return false;
}

static inline bool openatm_kms_sym(void *lib, const char *name, void *dst_ptr)
{
    void *sym = dlsym(lib, name);
    if (!sym)
        return false;
    memcpy(dst_ptr, &sym, sizeof(sym));
    return true;
}

static inline bool openatm_kms_wait_flip(struct openatm_kms_egl *k);

static inline void openatm_kms_close(struct openatm_kms_egl *k)
{
    if (!k)
        return;
    openatm_kms_wait_flip(k);
    if (k->gbm_surface && k->queued && k->gbm_surface_release_buffer) {
        k->gbm_surface_release_buffer(k->gbm_surface, k->queued);
        k->queued = NULL;
    }
    if (k->gbm_surface && k->flip_prev && k->gbm_surface_release_buffer) {
        k->gbm_surface_release_buffer(k->gbm_surface, k->flip_prev);
        k->flip_prev = NULL;
    }
    if (k->gbm_surface && k->shown && k->gbm_surface_release_buffer) {
        k->gbm_surface_release_buffer(k->gbm_surface, k->shown);
        k->shown = NULL;
    }
    if (k->kms_fd >= 0) {
        for (int i = 0; i < OPENATM_KMS_MAX_FBS; ++i) {
            if (k->fbs[i].fb_id && k->drmModeRmFB)
                k->drmModeRmFB(k->kms_fd, k->fbs[i].fb_id);
            if (k->fbs[i].handle && k->drmCloseBufferHandle)
                k->drmCloseBufferHandle(k->kms_fd, k->fbs[i].handle);
            k->fbs[i].bo = NULL;
            k->fbs[i].fb_id = 0;
            k->fbs[i].handle = 0;
        }
    }
    if (k->gbm_surface && k->gbm_surface_destroy) {
        k->gbm_surface_destroy(k->gbm_surface);
        k->gbm_surface = NULL;
    }
    if (k->gbm && k->gbm_device_destroy) {
        k->gbm_device_destroy(k->gbm);
        k->gbm = NULL;
    }
    if (k->gpu_fd >= 0) {
        close(k->gpu_fd);
        k->gpu_fd = -1;
    }
    if (k->kms_fd >= 0) {
        close(k->kms_fd);
        k->kms_fd = -1;
    }
    if (k->gbm_lib) {
        dlclose(k->gbm_lib);
        k->gbm_lib = NULL;
    }
    if (k->drm_lib) {
        dlclose(k->drm_lib);
        k->drm_lib = NULL;
    }
}

static inline bool openatm_kms_open(struct openatm_kms_egl *k,
                                    EGLDisplay *out_dpy, EGLConfig *out_cfg,
                                    EGLSurface *out_surf,
                                    unsigned *out_w, unsigned *out_h,
                                    int depth_bits)
{
    memset(k, 0, sizeof(*k));
    k->kms_fd = -1;
    k->gpu_fd = -1;

    k->drm_lib = dlopen("libdrm.so.2", RTLD_NOW | RTLD_LOCAL);
    k->gbm_lib = dlopen("libgbm.so.1", RTLD_NOW | RTLD_LOCAL);
    if (!k->drm_lib || !k->gbm_lib) {
        fprintf(stderr, "openatm-kms: dlopen libdrm/libgbm failed\n");
        goto fail;
    }

    if (!openatm_kms_sym(k->drm_lib, "drmModeGetResources", &k->drmModeGetResources) ||
        !openatm_kms_sym(k->drm_lib, "drmModeFreeResources", &k->drmModeFreeResources) ||
        !openatm_kms_sym(k->drm_lib, "drmModeGetConnector", &k->drmModeGetConnector) ||
        !openatm_kms_sym(k->drm_lib, "drmModeFreeConnector", &k->drmModeFreeConnector) ||
        !openatm_kms_sym(k->drm_lib, "drmPrimeFDToHandle", &k->drmPrimeFDToHandle) ||
        !openatm_kms_sym(k->drm_lib, "drmCloseBufferHandle", &k->drmCloseBufferHandle) ||
        !openatm_kms_sym(k->drm_lib, "drmModeAddFB2", &k->drmModeAddFB2) ||
        !openatm_kms_sym(k->drm_lib, "drmModeRmFB", &k->drmModeRmFB) ||
        !openatm_kms_sym(k->drm_lib, "drmModeSetCrtc", &k->drmModeSetCrtc) ||
        !openatm_kms_sym(k->drm_lib, "drmModePageFlip", &k->drmModePageFlip) ||
        !openatm_kms_sym(k->drm_lib, "drmHandleEvent", &k->drmHandleEvent) ||
        !openatm_kms_sym(k->gbm_lib, "gbm_create_device", &k->gbm_create_device) ||
        !openatm_kms_sym(k->gbm_lib, "gbm_device_destroy", &k->gbm_device_destroy) ||
        !openatm_kms_sym(k->gbm_lib, "gbm_surface_create", &k->gbm_surface_create) ||
        !openatm_kms_sym(k->gbm_lib, "gbm_surface_destroy", &k->gbm_surface_destroy) ||
        !openatm_kms_sym(k->gbm_lib, "gbm_surface_lock_front_buffer", &k->gbm_surface_lock_front_buffer) ||
        !openatm_kms_sym(k->gbm_lib, "gbm_surface_release_buffer", &k->gbm_surface_release_buffer) ||
        !openatm_kms_sym(k->gbm_lib, "gbm_bo_get_fd", &k->gbm_bo_get_fd) ||
        !openatm_kms_sym(k->gbm_lib, "gbm_bo_get_stride", &k->gbm_bo_get_stride) ||
        !openatm_kms_sym(k->gbm_lib, "gbm_bo_get_offset", &k->gbm_bo_get_offset)) {
        fprintf(stderr, "openatm-kms: missing required libdrm/libgbm symbols\n");
        goto fail;
    }
    openatm_kms_sym(k->gbm_lib, "gbm_surface_has_free_buffers", &k->gbm_surface_has_free_buffers);
    {
        const char *vs = getenv("OPENATM_VSYNC");
        k->vsync = !(vs && strcmp(vs, "0") == 0);
    }

    for (int card = 0; card < 4 && !k->connector_id; ++card) {
        char path[32];
        snprintf(path, sizeof(path), "/dev/dri/card%d", card);
        int fd = open(path, O_RDWR | O_CLOEXEC);
        if (fd < 0)
            continue;
        struct openatm_drm_mode_res *res = k->drmModeGetResources(fd);
        if (res && res->count_crtcs > 0) {
            for (int c = 0; c < res->count_connectors && !k->connector_id; ++c) {
                struct openatm_drm_mode_connector *conn = k->drmModeGetConnector(fd, res->connectors[c]);
                if (!conn)
                    continue;
                if (conn->connection == OPENATM_DRM_MODE_CONNECTED && conn->count_modes > 0) {
                    int chosen = 0;
                    for (int m = 0; m < conn->count_modes; ++m) {
                        if (conn->modes[m].type & OPENATM_DRM_MODE_TYPE_PREFERRED) {
                            chosen = m;
                            break;
                        }
                    }
                    k->kms_fd = fd;
                    k->crtc_id = res->crtcs[0];
                    k->connector_id = conn->connector_id;
                    k->mode = conn->modes[chosen];
                    k->width = k->mode.hdisplay;
                    k->height = k->mode.vdisplay;
                }
                k->drmModeFreeConnector(conn);
            }
        }
        if (res)
            k->drmModeFreeResources(res);
        if (k->kms_fd != fd)
            close(fd);
    }

    if (!k->connector_id || !k->width || !k->height) {
        fprintf(stderr, "openatm-kms: no connected KMS display found\n");
        goto fail;
    }

    k->gpu_fd = open("/dev/dri/renderD128", O_RDWR | O_CLOEXEC);
    if (k->gpu_fd < 0) {
        fprintf(stderr, "openatm-kms: failed to open /dev/dri/renderD128\n");
        goto fail;
    }

    k->gbm = k->gbm_create_device(k->gpu_fd);
    if (!k->gbm) {
        fprintf(stderr, "openatm-kms: gbm_create_device failed\n");
        goto fail;
    }

    typedef EGLDisplay (*pfn_get_platform_display_t)(EGLenum, void *, const EGLint *);
    pfn_get_platform_display_t get_plat = NULL;
    void (*proc)(void) = eglGetProcAddress("eglGetPlatformDisplayEXT");
    if (proc) {
        memcpy(&get_plat, &proc, sizeof(get_plat));
    } else {
        openatm_kms_sym(RTLD_DEFAULT, "eglGetPlatformDisplay", &get_plat);
    }
    EGLDisplay dpy = get_plat
        ? get_plat(OPENATM_EGL_PLATFORM_GBM_KHR, k->gbm, NULL)
        : eglGetDisplay((EGLNativeDisplayType)k->gbm);
    if (dpy == EGL_NO_DISPLAY || !eglInitialize(dpy, NULL, NULL) || !eglBindAPI(EGL_OPENGL_ES_API)) {
        fprintf(stderr, "openatm-kms: EGL display init failed (0x%04x)\n", (unsigned)eglGetError());
        goto fail;
    }

    const char *kms_fmt_env = getenv("OPENATM_KMS_XRGB8888");
    const uint32_t try_fmts[2] = {
        (kms_fmt_env && strcmp(kms_fmt_env, "1") == 0) ? OPENATM_GBM_FORMAT_XRGB8888 : OPENATM_GBM_FORMAT_RGB565,
        OPENATM_GBM_FORMAT_XRGB8888,
    };
    EGLConfig cfg = NULL;
    EGLSurface surf = EGL_NO_SURFACE;
    for (int fi = 0; fi < 2 && surf == EGL_NO_SURFACE; ++fi) {
        uint32_t want_fmt = try_fmts[fi];
        if (fi == 1 && want_fmt == try_fmts[0])
            break;
        bool is_565 = (want_fmt == OPENATM_GBM_FORMAT_RGB565);
        EGLint attribs[16];
        int n = 0;
        attribs[n++] = EGL_SURFACE_TYPE;    attribs[n++] = EGL_WINDOW_BIT;
        attribs[n++] = EGL_RENDERABLE_TYPE; attribs[n++] = EGL_OPENGL_ES2_BIT;
        attribs[n++] = EGL_RED_SIZE;        attribs[n++] = is_565 ? 5 : 8;
        attribs[n++] = EGL_GREEN_SIZE;      attribs[n++] = is_565 ? 6 : 8;
        attribs[n++] = EGL_BLUE_SIZE;       attribs[n++] = is_565 ? 5 : 8;
        if (is_565) {
            attribs[n++] = EGL_ALPHA_SIZE;  attribs[n++] = 0;
            attribs[n++] = EGL_BUFFER_SIZE; attribs[n++] = 16;
        }
        if (depth_bits > 0) {
            attribs[n++] = EGL_DEPTH_SIZE;  attribs[n++] = depth_bits;
        }
        attribs[n++] = EGL_NONE;

        EGLConfig configs[128];
        EGLint count = 0;
        if (!eglChooseConfig(dpy, attribs, configs, 128, &count) || !count)
            continue;
        EGLConfig matched = NULL;
        for (EGLint i = 0; i < count; ++i) {
            EGLint fmt = 0;
            if (eglGetConfigAttrib(dpy, configs[i], EGL_NATIVE_VISUAL_ID, &fmt) &&
                (uint32_t)fmt == want_fmt) {
                matched = configs[i];
                break;
            }
        }
        if (!matched)
            continue;
        struct gbm_surface *gs = k->gbm_surface_create(k->gbm, k->width, k->height,
                                                       want_fmt,
                                                       OPENATM_GBM_BO_USE_RENDERING |
                                                       OPENATM_GBM_BO_USE_LINEAR);
        if (!gs)
            continue;
        EGLSurface es = eglCreateWindowSurface(dpy, matched, (EGLNativeWindowType)gs, NULL);
        if (es == EGL_NO_SURFACE) {
            k->gbm_surface_destroy(gs);
            continue;
        }
        k->gbm_surface = gs;
        k->gbm_format = want_fmt;
        cfg = matched;
        surf = es;
    }
    if (surf == EGL_NO_SURFACE) {
        fprintf(stderr, "openatm-kms: eglCreateWindowSurface failed (0x%04x)\n", (unsigned)eglGetError());
        eglTerminate(dpy);
        goto fail;
    }
    fprintf(stderr, "openatm-kms: surface %ux%u fmt=0x%08x\n", k->width, k->height, k->gbm_format);

    *out_dpy = dpy;
    *out_cfg = cfg;
    *out_surf = surf;
    if (out_w) *out_w = k->width;
    if (out_h) *out_h = k->height;
    return true;

fail:
    openatm_kms_close(k);
    return false;
}

static inline uint32_t openatm_kms_fb_for(struct openatm_kms_egl *k, struct gbm_bo *bo)
{
    for (int i = 0; i < OPENATM_KMS_MAX_FBS; ++i) {
        if (k->fbs[i].bo == bo && k->fbs[i].fb_id)
            return k->fbs[i].fb_id;
    }
    int slot = -1;
    for (int i = 0; i < OPENATM_KMS_MAX_FBS; ++i) {
        if (!k->fbs[i].bo) {
            slot = i;
            break;
        }
    }
    if (slot < 0) {
        for (int i = 0; i < OPENATM_KMS_MAX_FBS; ++i) {
            if (k->fbs[i].bo != k->shown && k->fbs[i].bo != k->flip_prev && k->fbs[i].bo != k->queued) {
                k->drmModeRmFB(k->kms_fd, k->fbs[i].fb_id);
                k->drmCloseBufferHandle(k->kms_fd, k->fbs[i].handle);
                memset(&k->fbs[i], 0, sizeof(k->fbs[i]));
                slot = i;
                break;
            }
        }
    }
    if (slot < 0)
        return 0;

    int prime = k->gbm_bo_get_fd(bo);
    if (prime < 0)
        return 0;
    uint32_t handle = 0;
    int rc = k->drmPrimeFDToHandle(k->kms_fd, prime, &handle);
    close(prime);
    if (rc != 0)
        return 0;

    uint32_t handles[4] = { handle, 0, 0, 0 };
    uint32_t strides[4] = { k->gbm_bo_get_stride(bo), 0, 0, 0 };
    uint32_t offsets[4] = { k->gbm_bo_get_offset(bo, 0), 0, 0, 0 };
    uint32_t fb_id = 0;
    if (k->drmModeAddFB2(k->kms_fd, k->width, k->height,
                         k->gbm_format ? k->gbm_format : OPENATM_GBM_FORMAT_XRGB8888,
                         handles, strides, offsets, &fb_id, 0) != 0) {
        k->drmCloseBufferHandle(k->kms_fd, handle);
        return 0;
    }
    k->fbs[slot].bo = bo;
    k->fbs[slot].fb_id = fb_id;
    k->fbs[slot].handle = handle;
    return fb_id;
}

static inline void openatm_kms_flip_done(int fd, unsigned int seq, unsigned int sec,
                                         unsigned int usec, void *pending)
{
    (void)fd;
    (void)seq;
    (void)sec;
    (void)usec;
    *(int *)pending = 0;
}

static inline bool openatm_kms_wait_flip(struct openatm_kms_egl *k)
{
    if (!k->flip_pending)
        return true;
    struct pollfd pfd = { .fd = k->kms_fd, .events = POLLIN };
    struct openatm_drm_event_context ctx = {
        .version = 2,
        .page_flip_handler = openatm_kms_flip_done,
    };
    while (k->flip_pending) {
        if (poll(&pfd, 1, 2000) != 1 || !(pfd.revents & POLLIN) ||
            k->drmHandleEvent(k->kms_fd, &ctx) != 0) {
            k->flip_pending = 0;
            return false;
        }
    }
    if (k->flip_prev && k->gbm_surface && k->gbm_surface_release_buffer) {
        k->gbm_surface_release_buffer(k->gbm_surface, k->flip_prev);
        k->flip_prev = NULL;
    }
    return true;
}

static inline void openatm_kms_poll_flip(struct openatm_kms_egl *k)
{
    if (!k->flip_pending)
        return;
    struct pollfd pfd = { .fd = k->kms_fd, .events = POLLIN };
    struct openatm_drm_event_context ctx = {
        .version = 2,
        .page_flip_handler = openatm_kms_flip_done,
    };
    while (k->flip_pending && poll(&pfd, 1, 0) == 1 && (pfd.revents & POLLIN)) {
        if (k->drmHandleEvent(k->kms_fd, &ctx) != 0) {
            k->flip_pending = 0;
            break;
        }
    }
    if (!k->flip_pending && k->flip_prev && k->gbm_surface && k->gbm_surface_release_buffer) {
        k->gbm_surface_release_buffer(k->gbm_surface, k->flip_prev);
        k->flip_prev = NULL;
    }
}

static inline bool openatm_kms_submit_flip(struct openatm_kms_egl *k, struct gbm_bo *bo)
{
    uint32_t fb = openatm_kms_fb_for(k, bo);
    if (!fb) {
        k->gbm_surface_release_buffer(k->gbm_surface, bo);
        return false;
    }
    k->flip_pending = 1;
    if (k->drmModePageFlip(k->kms_fd, k->crtc_id, fb, OPENATM_DRM_MODE_PAGE_FLIP_EVENT, &k->flip_pending) != 0) {
        k->flip_pending = 0;
        k->gbm_surface_release_buffer(k->gbm_surface, bo);
        return false;
    }
    k->flip_prev = k->shown;
    k->shown = bo;
    return true;
}

static inline bool openatm_kms_present(struct openatm_kms_egl *k, EGLDisplay dpy, EGLSurface surf)
{
    if (!eglSwapBuffers(dpy, surf))
        return false;
    struct gbm_bo *bo = k->gbm_surface_lock_front_buffer(k->gbm_surface);
    if (!bo)
        return false;
    if (!k->shown) {
        uint32_t fb = openatm_kms_fb_for(k, bo);
        if (!fb || k->drmModeSetCrtc(k->kms_fd, k->crtc_id, fb, 0, 0, &k->connector_id, 1, &k->mode) != 0) {
            k->gbm_surface_release_buffer(k->gbm_surface, bo);
            return false;
        }
        k->shown = bo;
        return true;
    }
    openatm_kms_poll_flip(k);
    if (!k->flip_pending) {
        if (k->queued) {
            k->gbm_surface_release_buffer(k->gbm_surface, k->queued);
            k->queued = NULL;
        }
        return openatm_kms_submit_flip(k, bo);
    }
    if (!k->vsync) {
        /* Mailbox mode: supersede any pending queued frame and return without blocking on VBlank. */
        if (k->queued)
            k->gbm_surface_release_buffer(k->gbm_surface, k->queued);
        k->queued = bo;
        if (!k->gbm_surface_has_free_buffers || k->gbm_surface_has_free_buffers(k->gbm_surface))
            return true;
        if (!openatm_kms_wait_flip(k)) {
            k->gbm_surface_release_buffer(k->gbm_surface, k->queued);
            k->queued = NULL;
            return false;
        }
        struct gbm_bo *next = k->queued;
        k->queued = NULL;
        return openatm_kms_submit_flip(k, next);
    }
    if (!openatm_kms_wait_flip(k)) {
        k->gbm_surface_release_buffer(k->gbm_surface, bo);
        return false;
    }
    return openatm_kms_submit_flip(k, bo);
}

#endif
