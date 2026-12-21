/* Host regression for the RAM shell's input timing and RGB565 layout. */
#define main xgbshell_entry
#include "../../userspace/xgbshell.c"
#undef main
#include <assert.h>

static int key_at(unsigned code, int value, unsigned ms)
{
    struct input_event ev = { .type = EV_KEY, .code = code, .value = value };
    ev.input_event_sec = ms / 1000;
    ev.input_event_usec = ms % 1000 * 1000;
    return menu_accept_key(0, &ev);
}

int main(void)
{
    assert(voltage_percent(0)<0 && voltage_percent(3300)==0 && voltage_percent(3856)==50 && voltage_percent(4250)==99);
    struct input_event pad={.type=EV_KEY,.code=158,.value=1};
    assert(pad_event(0,&pad)==EV_TEST && held[0][158]);
    pad.code=352; assert(pad_event(0,&pad)==EV_TEST && held[0][158] && held[0][352]);
    pad.value=0; assert(pad_event(0,&pad)==EV_TEST && !held[0][352] && tested[352]);
    assert(fade_weight(0) == 0 && fade_weight(FADE_MS/2) == 16 && fade_weight(FADE_MS) == 32);
    for (int t = 1; t <= FADE_MS; ++t) assert(fade_weight(t) >= fade_weight(t-1));
    assert(label_width("iii", 1) < label_width("WWW", 1));
    back = calloc(W * H, sizeof(*back));
    assert(back);
    menu_label(0, 0, launcher_title, 0xffff, 1, 1);
    int shades = 0;
    for (int i = 0; i < W * H; i++) shades += back[i] != 0 && back[i] != 0xffff;
    assert(shades > 0);
    free(back);
    repeat[0].delay = 500;
    repeat[0].period = 66;
    assert(key_at(KEY_DOWN, 1, 0));
    assert(!key_at(KEY_DOWN, 2, 250));
    assert(!key_at(KEY_DOWN, 2, 499));
    assert(key_at(KEY_DOWN, 2, 500));
    assert(!key_at(KEY_DOWN, 2, 533));
    assert(key_at(KEY_DOWN, 2, 566));
    assert(!key_at(KEY_DOWN, 0, 570));
    assert(key_at(KEY_DOWN, 1, 575));
    assert(key_at(KEY_ENTER, 1, 600));
    assert(!key_at(KEY_ENTER, 2, 1200));
    const int sizes[][2] = {{240,144}, {320,240}, {480,320}, {640,480}, {1280,720}};
    for (unsigned i = 0; i < sizeof(sizes)/sizeof(sizes[0]); ++i) {
        W = sizes[i][0]; H = sizes[i][1];
        back = calloc(W * H, sizeof(*back));
        assert(back);
        for (int item = 0; item < MENU_COUNT; item++) {
            for (int opened = 0; opened <= (item>=NTARGETS?SETTINGS:DETAILS); opened++) {
                draw_launcher(item, opened, "Right", 1, -1, 0);
                for (rotate_panel = 0; rotate_panel <= 1; rotate_panel++) {
                    fb_xres = rotate_panel ? H : W;
                    fb_yres = rotate_panel ? W : H;
                    fb_stride16 = fb_xres + 4;
                    fb_mem = calloc(fb_stride16 * fb_yres, sizeof(*fb_mem));
                    assert(fb_mem);
                    present();
                    for (int y = 0; y < H; y++)
                        for (int x = 0; x < W; x++) {
                            int src = y*W+x;
                            int dst = rotate_panel ? x*fb_stride16+H-1-y : y*fb_stride16+x;
                            assert(back[src] && fb_mem[dst] == back[src]);
                        }
                    for (int y = 0; y < fb_yres; y++) assert(!fb_mem[y*fb_stride16+fb_xres]);
                    free(fb_mem);
                }
            }
        }
        /* Starting a scroll reproduces the previous frame. At the end, focus
         * moves over the last full page instead of wrapping or leaving blank rows. */
        size_t bytes=(size_t)W*H*sizeof(*back);
        uint16_t *first=malloc(bytes);
        assert(first);
        draw_launcher(0,0,"",1,-1,0);
        memcpy(first,back,bytes);
        draw_launcher(1,0,"",1,-1,256);
        assert(!memcmp(first,back,bytes));
        draw_launcher(1,0,"",1,-1,128);
        assert(memcmp(first,back,bytes));
        draw_launcher(NTARGETS,0,"",1,-1,0);
        memcpy(first,back,bytes);
        draw_launcher(NTARGETS+1,0,"",1,-1,256);
        assert(!memcmp(first,back,bytes));
        free(first);
        free(back);
        printf("PASS %dx%d landscape and rotated RGB565\n", W, H);
    }
    W = 480; H = 320; rotate_panel = 0; fb_stride16 = W;
    back = calloc(W*H,sizeof(*back)); fb_mem = calloc(W*H,sizeof(*fb_mem));
    assert(back && fb_mem);
    /* Exercise the boot selector and the existing init's return-code contract. */
    const int codes[] = {5,8,4,7,0,1,2,3,6};
    assert(sizeof(codes)/sizeof(codes[0]) == NTARGETS);
    for (int i = 0; i < NTARGETS; ++i) {
        int fds[2];
        assert(pipe(fds) == 0);
        evfds[0] = fds[0];
        struct input_event ev = {.type=EV_KEY,.code=KEY_DOWN,.value=1};
        if (i==0) ev.code=KEY_UP;
        int presses=i==0 ? 1 : i;
        for (int n = 0; n < presses; ++n) assert(write(fds[1], &ev, sizeof(ev)) == sizeof(ev));
        ev.code = KEY_ENTER;
        assert(write(fds[1], &ev, sizeof(ev)) == sizeof(ev));
        assert(run_launcher(0) == codes[i]);
        close(fds[1]);
    }
    assert(run_launcher(0) == codes[0]);
    puts("PASS XGB35: nine boot selections and default autoboot");
    free(back); free(fb_mem); free(wall);
}
