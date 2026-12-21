/* Hardware values are sampled from the running kernel. */
#define CPUF "/sys/devices/system/cpu/cpu0/cpufreq/"
#define BL "/sys/class/backlight/owl_backlight/"
#define BAT "/sys/class/power_supply/battery/"
#define GPU_MHZ "/sys/module/pvrsrvkm_sgx540_130/parameters/gpu_mhz"
#define SWAP_PREF "/proc/sys/vm/swappiness"
#include "../include/openatm-lcd.h"
#include "idle-settings.h"
#include "xgb35-backlight.h"
enum { THEME, LCD_LIGHT, LCD_GAMMA, LCD_CONTRAST, LCD_BRIGHTNESS, LCD_LIFT, LCD_SATURATION,
       LCD_TEST, HDMI_MODE, CPU_MIN, CPU_MAX, CPU_GOV, CPU_TARGET, CPU_CORES, GPU_CLOCK,
       DDR_CLOCK, MEMORY, SWAP, LAST_DDR, TIME_ZONE, TIME_FORMAT, TIME_YEAR, TIME_MONTH,
       TIME_DAY, TIME_HOUR, TIME_MINUTE, BENCH_CPU, BENCH_RAM, BENCH_2D, BENCH_GPU,
       BENCH_NAND, BENCH_SD, SYSTEM_INFO, IDLE_DIM, IDLE_BLANK, IDLE_OFF, IDLE_LEVEL, IDLE_LED, NSET };
static const struct { const char *name, *help; } settings[NSET]={
    [THEME]={"Theme","Choose a color palette for the OpenATM menu. The preview changes as you choose."},
    [LCD_LIGHT]={"LCD backlight","Adjust the built-in screen's backlight. A lower setting uses less battery power."},
    [LCD_GAMMA]={"LCD gamma","Adjust the midtones. Use the test pattern to check dark details."},
    [LCD_CONTRAST]={"LCD contrast","Adjust the separation of light and dark shades across the entire LCD."},
    [LCD_BRIGHTNESS]={"LCD brightness","Raise or lower the whole picture signal. Use the gray scale to check clipping."},
    [LCD_LIFT]={"LCD lift","Adjust black and the darker shades while keeping the white level."},
    [LCD_SATURATION]={"LCD saturation","Adjust color intensity. Zero gives grayscale."},
    [LCD_TEST]={"LCD test pattern","Check color bars, low and high shades, and fine detail. Adjust the LCD while the pattern is visible."},
    [HDMI_MODE]={"Desktop HDMI","Choose 720p or 1080p for the next launch of Linux Desktop on your TV."},
    [CPU_MIN]={"CPU floor","Set the lowest CPU clock. Set the floor and ceiling to the same speed for a fixed clock."},
    [CPU_MAX]={"CPU ceiling","Set the highest clock speed Linux can use. The CPU can still slow down under light load."},
    [CPU_GOV]={"CPU governor","Choose how Linux adjusts CPU speed. The performance policy favors the highest allowed speed."},
    [CPU_TARGET]={"CPU target","In userspace mode, select a fixed frequency within the CPU floor and ceiling."},
    [CPU_CORES]={"CPU cores","Bring one core online or offline. A range of 0-3 means four cores can run tasks."},
    [GPU_CLOCK]={"GPU clock","Choose the clock for the next PowerVR driver load. If SGX is running, its active clock is shown first."},
    [MEMORY]={"Linux memory","Total RAM available to Linux after hardware reservations. This read-only value is set at boot."},
    [SWAP]={"Swappiness","When RAM is tight, higher values favor swapping out idle app memory. Lower values favor dropping cached files."},
    [LAST_DDR]={"DDR loader","Entry path and memory clock reported to this Linux boot after OpenATM trained DDR."},
    [BENCH_CPU]={"CPU integer","A runs a single-core xorshift32 workload. Result in millions of verified iterations per second."},
    [BENCH_RAM]={"RAM copy","A copies two 8 MiB working buffers and checks the result. Speed counts payload bytes."},
    [BENCH_2D]={"LCD rotation","A times the launcher's RGB565 rotation on a 480 x 320 buffer in RAM. Result in megapixels per second."},
    [BENCH_GPU]={"GPU triangle","A measures a 256 x 256 offscreen GLES2 draw and finish on SGX540. Requires the PowerVR runtime."},
    [BENCH_NAND]={"User NAND read","A repeatedly reads a 4 MiB window with direct I/O through the OpenATM block driver."},
    [BENCH_SD]={"MicroSD read","A repeatedly reads a 4 MiB window with direct I/O. The card can stay mounted."},
    [DDR_CLOCK]={"DDR clock","The bootloader sets DDR before Linux starts. A RAM test can offer additional board-verified profiles."},
    [TIME_ZONE]={"Time zone","Set the local offset from UTC in 15-minute steps. Adjust this when daylight saving time changes."},
    [TIME_FORMAT]={"Clock format","Use a 24-hour clock or a 12-hour clock with AM and PM."},
    [TIME_YEAR]={"Year","Adjust the local date. The setting is retained across reboots."},
    [TIME_MONTH]={"Month","Adjust the local date. The setting is retained across reboots."},
    [TIME_DAY]={"Day","Adjust the local date. The setting is retained across reboots."},
    [TIME_HOUR]={"Hour","Adjust the local time. The setting is retained across reboots."},
    [TIME_MINUTE]={"Minute","Adjust the local time. The setting is retained across reboots."},
    [SYSTEM_INFO]={"System info","Inspect the kernel, CPU, memory, display, battery and storage. Scroll for more readings."},
    [IDLE_DIM]={"Dim LCD after","Lower the LCD backlight after this much time without input. Press a button or move a stick to restore it."},
    [IDLE_BLANK]={"Turn LCD off after","Switch off the built-in LCD backlight after this much time without input. The console can still run."},
    [IDLE_OFF]={"Power off after","Shut down the console cleanly after this much time without input."},
    [IDLE_LEVEL]={"Dim backlight","Set the maximum backlight level while the LCD is dimmed."},
    [IDLE_LED]={"Status LED","Choose Default, Off, On or Blink for the board's status indicator."},
};
enum { GROUP_DISPLAY, GROUP_PERFORMANCE, GROUP_TIME, GROUP_BENCHMARKS, GROUP_SYSTEM, GROUP_CONTROLS, GROUP_POWER, GROUP_BINDINGS };
static const struct {
    const char *name, *summary, *help;
    int icon, count, rows[9];
} setting_groups[]={
    [GROUP_DISPLAY]={"Display","LCD, HDMI, theme","Adjust the internal screen, the desktop's HDMI mode and the menu colors.",10,9,
        {LCD_LIGHT,LCD_GAMMA,LCD_CONTRAST,LCD_TEST,HDMI_MODE,THEME,LCD_BRIGHTNESS,LCD_LIFT,LCD_SATURATION}},
    [GROUP_PERFORMANCE]={"Performance","CPU, GPU, DDR","Tune CPU, GPU and memory clocks using the profiles supplied by this device.",2,7,
        {CPU_MIN,CPU_MAX,CPU_GOV,CPU_TARGET,CPU_CORES,GPU_CLOCK,DDR_CLOCK}},
    [GROUP_TIME]={"Date & time","Clock, zone, format","Set the console's local time and the format used in the menu.",14,7,
        {TIME_ZONE,TIME_FORMAT,TIME_YEAR,TIME_MONTH,TIME_DAY,TIME_HOUR,TIME_MINUTE}},
    [GROUP_BENCHMARKS]={"Benchmarks","CPU, GPU, storage","Each test measures six seconds of work. Results are saved after the test.",15,6,
        {BENCH_CPU,BENCH_RAM,BENCH_2D,BENCH_GPU,BENCH_NAND,BENCH_SD}},
    [GROUP_SYSTEM]={"System","Info, memory, swap","Inspect the system, see the DDR boot mode and tune Linux swap behavior.",0,4,
        {SYSTEM_INFO,MEMORY,SWAP,LAST_DDR}},
    [GROUP_CONTROLS]={"Controls","Gamepad tester","Press buttons or move either stick. Previously tested buttons stay tinted. Press ESC to return.",1,0,{0}},
    [GROUP_POWER]={"Power","Idle timers, LED","Set idle dimming, screen blanking, automatic shutdown and the status LED.",13,5,
        {IDLE_DIM,IDLE_LEVEL,IDLE_BLANK,IDLE_OFF,IDLE_LED}},
    [GROUP_BINDINGS]={"Button bindings","Built-in gamepad","Change what each physical button sends to games and apps. X restores defaults before saving.",1,0,{0}},
};
#define SETTINGS_GROUPS (sizeof(setting_groups)/sizeof(setting_groups[0]))
static const char *const themes[]={"Glacier","Orchid","Lagoon"};
static int theme, subrow, settings_group=-1, battery_level=-1;
static char notice[100], clock_label[32], battery_label[32];
static int ddr_active, ddr_rates[16], ddr_count;
static int time_zone, clock_12h;
static struct openatm_lcd_calibration lcd_color={
    .gamma=100,.contrast=100,.saturation=OPENATM_LCD_SATURATION_NEUTRAL,
};
static int lcd_test, lcd_test_row;
#include "menu-bench.h"

static void load_ddr_rates(void)
{
    FILE *f=fopen("/tmp/openatm-ddr-rates","r");
    ddr_count=0;
    if(!f) return;
    int n, found=0;
    if(fscanf(f,"%d",&ddr_active)==1) {
        while(fscanf(f,"%d",&n)==1) {
            if(n<=0 || ddr_count==16 || (ddr_count && n<=ddr_rates[ddr_count-1])) {
                found=0; break;
            }
            ddr_rates[ddr_count++]=n;
            if(n==ddr_active) found=1;
        }
    }
    if(!found || !feof(f)) ddr_count=0;
    fclose(f);
}

static int ddr_index(void)
{
    int pending=read_int_file("/tmp/openatm-ddr-next",ddr_active), active=0;
    for(int i=0;i<ddr_count;i++) {
        if(ddr_rates[i]==pending) return i;
        if(ddr_rates[i]==ddr_active) active=i;
    }
    return active;
}

static void read_line(const char *path, char *out, size_t size)
{
    FILE *f=fopen(path,"r");
    out[0]=0;
    if (f) { if (fgets(out,size,f)) out[strcspn(out,"\r\n")]=0; fclose(f); }
}

static int write_value(const char *path,const char *value)
{
    int fd=open(path,O_WRONLY|O_CLOEXEC|O_NOFOLLOW);
    if (fd<0) return -1;
    ssize_t n=write(fd,value,strlen(value));
    int rc=close(fd);
    return n==(ssize_t)strlen(value) && !rc ? 0 : -1;
}

static const char *theme_file(void)
{
    return getenv("OPENATM_USERDATA") ? "/data/config/theme" : "/tmp/openatm-theme";
}

static const char *hdmi_file(void)
{
    return getenv("OPENATM_USERDATA") ? "/data/config/hdmi" : "/tmp/openatm-hdmi";
}

static int session_value(const char *path,const char *value)
{
    char tmp[96];
    if (snprintf(tmp,sizeof(tmp),"%s.XXXXXX",path) >= (int)sizeof(tmp)) return -1;
    int fd=mkstemp(tmp);
    if (fd<0) return -1;
    ssize_t n=write(fd,value,strlen(value));
    int saved=n==(ssize_t)strlen(value) && !fsync(fd);
    int rc=close(fd);
    if (saved && !rc && !rename(tmp,path)) {
        *strrchr(tmp,'/')=0;
        fd=open(tmp,O_RDONLY|O_DIRECTORY);
        if (fd<0) return -1;
        rc=fsync(fd);
        close(fd);
        return rc;
    }
    unlink(tmp); return -1;
}

#include "menu-bindings.h"

static int settings_count(void)
{
    if(settings_group==GROUP_BINDINGS) return binding_count ? binding_count : 1;
    return settings_group<0 ? SETTINGS_GROUPS : setting_groups[settings_group].count;
}

static int set_number(const char *path,int n)
{
    char buf[32]; snprintf(buf,sizeof(buf),"%d\n",n);
    return write_value(path,buf) || read_int_file(path,-1)!=n ? -1 : 0;
}

static const char *const keys_for_setting[NSET]={
    [LCD_LIGHT]="brightness", [LCD_GAMMA]="lcd-gamma", [LCD_CONTRAST]="lcd-contrast",
    [LCD_BRIGHTNESS]="lcd-brightness", [LCD_LIFT]="lcd-lift", [LCD_SATURATION]="lcd-saturation",
    [IDLE_DIM]=IDLE_DIM_KEY, [IDLE_BLANK]=IDLE_BLANK_KEY, [IDLE_OFF]=IDLE_OFF_KEY,
    [IDLE_LEVEL]=IDLE_LEVEL_KEY, [IDLE_LED]=IDLE_LED_KEY,
    [CPU_MIN]="cpu-min", [CPU_MAX]="cpu-max",
    [CPU_GOV]="cpu-governor", [CPU_TARGET]="cpu-target", [CPU_CORES]="cpu-cores", [GPU_CLOCK]="gpu",
    [SWAP]="swappiness", [DDR_CLOCK]="ddr-next", [TIME_ZONE]="time-zone",
    [TIME_FORMAT]="clock-format", [TIME_YEAR]="clock-adjust",
    [BENCH_CPU]="bench-cpu", [BENCH_RAM]="bench-ram", [BENCH_2D]="bench-lcd",
    [BENCH_GPU]="bench-gpu", [BENCH_NAND]="bench-nand", [BENCH_SD]="bench-sd",
};

static const char *early_lcd_dir;

static void pref_path(int row,char path[80])
{
    const char *prefix=early_lcd_dir ? early_lcd_dir :
        getenv("OPENATM_USERDATA") ? "/data/config/" : "/tmp/openatm-";
    snprintf(path,80,"%s%s",prefix,keys_for_setting[row]);
}

static long long read_ll(const char *path,long long fallback)
{
    char buf[40],*end;
    read_line(path,buf,sizeof(buf));
    errno=0;
    long long n=strtoll(buf,&end,10);
    return errno || end==buf || *end ? fallback : n;
}

static long long pref_number(int row,long long fallback)
{
    char path[80];
    pref_path(row,path);
    return read_ll(path,fallback);
}

static int save_number(int row,long long n)
{
    char path[80],value[32];
    pref_path(row,path);
    snprintf(value,sizeof(value),"%lld\n",n);
    return session_value(path,value);
}

static int update_number(int row,const char *path,int old,int next)
{
    if(old==next) return -1;
    if(set_number(path,next)) {
        set_number(path,old);
        return -1;
    }
    if(!save_number(row,next)) return 0;
    set_number(path,old);
    return -2;
}

static int listed_value(const char *path,const char *wanted)
{
    char list[256],*save=NULL;
    read_line(path,list,sizeof(list));
    for(char *s=strtok_r(list," \t",&save);s;s=strtok_r(NULL," \t",&save))
        if(!strcmp(s,wanted)) return 1;
    return 0;
}

static int cpu_frequency(long long khz)
{
    char wanted[32];
    snprintf(wanted,sizeof(wanted),"%lld",khz);
    return khz>0 && khz<=INT32_MAX && listed_value(CPUF "scaling_available_frequencies",wanted);
}

static int set_governor(const char *wanted)
{
    char actual[64];
    if(write_value(CPUF "scaling_governor",wanted)) return -1;
    read_line(CPUF "scaling_governor",actual,sizeof(actual));
    return strcmp(actual,wanted) ? -1 : 0;
}

static int userspace_governor(void)
{
    char governor[64];
    read_line(CPUF "scaling_governor",governor,sizeof(governor));
    return !strcmp(governor,"userspace");
}

static void restore_cpu_target(void)
{
    long long target=pref_number(CPU_TARGET,0);
    if(userspace_governor() && cpu_frequency(target) &&
       target>=read_int_file(CPUF "scaling_min_freq",0) &&
       target<=read_int_file(CPUF "scaling_max_freq",0))
        set_number(CPUF "scaling_setspeed",target);
}

static int apply_cores(int count)
{
    int present[32], old[32], n=1;
    char path[80];
    for(int cpu=1;cpu<32;cpu++) {
        snprintf(path,sizeof(path),"/sys/devices/system/cpu/cpu%d/online",cpu);
        int online=read_int_file(path,-1);
        if(online<0) continue;
        present[n]=cpu; old[n++]=online;
    }
    if(count<1 || count>n) return -1;
    for(int i=1;i<n;i++) {
        snprintf(path,sizeof(path),"/sys/devices/system/cpu/cpu%d/online",present[i]);
        if(old[i]==(i<count) || !set_number(path,i<count)) continue;
        while(--i>0) {
            snprintf(path,sizeof(path),"/sys/devices/system/cpu/cpu%d/online",present[i]);
            set_number(path,old[i]);
        }
        return -1;
    }
    return 0;
}

static int core_count(void)
{
    char path[80];
    int n=1;
    for(int i=1;i<32;i++) {
        snprintf(path,sizeof(path),"/sys/devices/system/cpu/cpu%d/online",i);
        n+=read_int_file(path,-1)==1;
    }
    return n;
}

static const int gpu_rates[]={0,120,360,436};

static int apply_gpu(int mhz)
{
    if(mhz==0) return !unlink("/tmp/openatm-gpu") || errno==ENOENT ? 0 : -1;
    char buf[16];
    snprintf(buf,sizeof(buf),"%d\n",mhz);
    return session_value("/tmp/openatm-gpu",buf);
}

#define RTC_EPOCH "/sys/class/rtc/rtc0/since_epoch"

static int local_clock(struct tm *tm)
{
    time_t local=time(NULL)+(time_t)time_zone*60;
    return gmtime_r(&local,tm)!=NULL;
}

static void use_time_zone(void)
{
    char zone[24];
    snprintf(zone,sizeof(zone),"UTC%c%d:%02d",time_zone>0?'-':'+',abs(time_zone)/60,abs(time_zone)%60);
    setenv("TZ",zone,1);
}

static int set_clock(time_t t)
{
    struct timespec ts={.tv_sec=t};
    return clock_settime(CLOCK_REALTIME,&ts);
}

/* The PMIC driver only reads RTC. The stored correction keeps the hardware
 * clock ticking across power cycles without writing its registers. */
static int change_clock(int row,int dir)
{
    struct tm tm;
    long long rtc=read_ll(RTC_EPOCH,-1);
    if(rtc<0 || !local_clock(&tm)) return -1;
    time_t old=time(NULL);
    switch(row) {
    case TIME_YEAR: tm.tm_year+=dir; break;
    case TIME_MONTH: {
        int month=tm.tm_mon+dir;
        tm.tm_year+=(month+12)/12-1;
        tm.tm_mon=(month+12)%12;
        break;
    }
    case TIME_DAY: tm.tm_mday+=dir; break;
    case TIME_HOUR: tm.tm_hour+=dir; break;
    case TIME_MINUTE: tm.tm_min+=dir; tm.tm_sec=0; break;
    }
    if(row==TIME_YEAR || row==TIME_MONTH) {
        struct tm next_month=tm;
        next_month.tm_mon++; next_month.tm_mday=0;
        timegm(&next_month);
        if(tm.tm_mday>next_month.tm_mday) tm.tm_mday=next_month.tm_mday;
    }
    time_t target=timegm(&tm)-(time_t)time_zone*60;
    if(target<0 || target>INT32_MAX || set_clock(target)) return -1;
    if(!save_number(TIME_YEAR,(long long)target-rtc)) return 0;
    set_clock(old);
    return -2;
}

static int pwm_duty(int want);

static int set_lcd_color(struct openatm_lcd_calibration c)
{
    int fd=open("/dev/fb0",O_RDWR|O_CLOEXEC);
    if(fd<0) return -1;
    int rc=ioctl(fd,OPENATM_LCD_CALIBRATE,&c);
    if(rc && errno==ENOTTY && !c.brightness && !c.lift && c.saturation==OPENATM_LCD_SATURATION_NEUTRAL) {
        const struct openatm_lcd_colors legacy={c.gamma,c.contrast};
        rc=ioctl(fd,OPENATM_LCD_COLORS,&legacy);
    }
    close(fd);
    if(!rc) lcd_color=c;
    return rc;
}

static int lcd_pref(int row,int min,int max,int fallback)
{
    long long n=pref_number(row,fallback);
    return n>=min && n<=max ? n : fallback;
}

static __s32 *lcd_level(struct openatm_lcd_calibration *c,int row)
{
    switch(row) {
    case LCD_GAMMA: return &c->gamma;
    case LCD_CONTRAST: return &c->contrast;
    case LCD_BRIGHTNESS: return &c->brightness;
    case LCD_LIFT: return &c->lift;
    default: return &c->saturation;
    }
}

static int load_lcd_settings(int persisted)
{
    int rc=0;
    struct openatm_lcd_calibration color={
        .gamma=lcd_pref(LCD_GAMMA,50,150,100),
        .contrast=lcd_pref(LCD_CONTRAST,50,150,100),
        .brightness=lcd_pref(LCD_BRIGHTNESS,-OPENATM_LCD_TONE_LIMIT,OPENATM_LCD_TONE_LIMIT,0),
        .lift=lcd_pref(LCD_LIFT,-OPENATM_LCD_TONE_LIMIT,OPENATM_LCD_TONE_LIMIT,0),
        .saturation=lcd_pref(LCD_SATURATION,0,OPENATM_LCD_SATURATION_MAX,OPENATM_LCD_SATURATION_NEUTRAL),
    };
    if(memcmp(&color,&lcd_color,sizeof(color)) && set_lcd_color(color)) {
        rc=-1;
        color.brightness=color.lift=0;
        color.saturation=OPENATM_LCD_SATURATION_NEUTRAL;
        if(memcmp(&color,&lcd_color,sizeof(color))) set_lcd_color(color);
    }
    if(persisted) {
        int max=read_int_file(BL "max_brightness",0);
        long long level=pref_number(LCD_LIGHT,-1);
        if(max>0 && level>0 && level<=max && set_number(BL "brightness",level)) rc=-1;
        if(max<=0) {
            const char *path=early_lcd_dir ? "/mnt/userdata/config/backlight-duty" :
                "/data/config/backlight-duty";
            long long duty=read_ll(path,-1);
            if(duty>=4 && duty<=63 && pwm_duty(duty)!=duty) rc=-1;
        }
    }
    return rc;
}

static void load_settings(void)
{
    theme=clamp_coord(read_int_file(theme_file(),0),3);
    long long zone=pref_number(TIME_ZONE,0);
    time_zone=zone>=-720 && zone<=840 && zone%15==0 ? zone : 0;
    use_time_zone();
    clock_12h=pref_number(TIME_FORMAT,0)==1;
    load_lcd_settings(getenv("OPENATM_USERDATA")!=NULL);
    if(!getenv("OPENATM_USERDATA")) return;
    long long rtc=read_ll(RTC_EPOCH,-1), correction=pref_number(TIME_YEAR,INT64_MIN);
    if(rtc>=0 && rtc<=INT32_MAX && correction>=-INT32_MAX && correction<=INT32_MAX &&
       rtc+correction>=0 && rtc+correction<=INT32_MAX)
        set_clock(rtc+correction);
    long long swap=pref_number(SWAP,-1);
    if(swap>=0 && swap<=100) set_number(SWAP_PREF,swap);
    int cores=pref_number(CPU_CORES,0);
    if(cores>=1 && cores<=32) apply_cores(cores);
    int min=pref_number(CPU_MIN,0), max=pref_number(CPU_MAX,0);
    if(cpu_frequency(min) && min>read_int_file(CPUF "scaling_max_freq",0))
        set_number(CPUF "scaling_max_freq",min);
    if(cpu_frequency(max) && max<read_int_file(CPUF "scaling_min_freq",0))
        set_number(CPUF "scaling_min_freq",max);
    if(cpu_frequency(max)) set_number(CPUF "scaling_max_freq",max);
    if(cpu_frequency(min)) set_number(CPUF "scaling_min_freq",min);
    char path[80], governor[64];
    pref_path(CPU_GOV,path);
    read_line(path,governor,sizeof(governor));
    if(listed_value(CPUF "scaling_available_governors",governor)) set_governor(governor);
    restore_cpu_target();
    long long gpu=pref_number(GPU_CLOCK,-1);
    for(unsigned i=0;i<sizeof(gpu_rates)/sizeof(gpu_rates[0]);i++)
        if(gpu==gpu_rates[i]) apply_gpu(gpu);
    long long ddr=pref_number(DDR_CLOCK,0);
    for(int i=0;i<ddr_count;i++)
        if(ddr==ddr_rates[i]) {
            char rate[16];
            snprintf(rate,sizeof(rate),"%d",ddr_rates[i]);
            session_value("/tmp/openatm-ddr-next",rate);
        }
}

static void load_bench_results(void)
{
    if(!getenv("OPENATM_USERDATA")) return;
    for(int row=BENCH_CPU;row<=BENCH_SD;row++) {
        char path[80];
        pref_path(row,path);
        read_line(path,bench_result[row-BENCH_CPU],sizeof(bench_result[0]));
    }
}

static void check_benchmark(void)
{
    int row=bench_poll();
    if(row<0 || !getenv("OPENATM_USERDATA")) return;
    char path[80];
    pref_path(row,path);
    if(session_value(path,bench_value(row))) strcpy(notice,"Could not save benchmark");
}

/* The RAM simplefb image inherits an enabled 64-step PWM0 from the loader.
 * Change only its duty field, and only on that board and that image. */
static int pwm_duty(int want)
{
    if (strcmp(device_name,"XGB35") || access("/run-id",R_OK)) return -1;
    char fb[32]; read_line("/sys/class/graphics/fb0/name",fb,sizeof(fb));
    if (strcmp(fb,"simple")) return -1;
    return xgb35_pwm_duty(want);
}

static int voltage_percent(int mv)
{
    if(!ocv_count || mv<=0) return -1;
    for(int i=1;i<ocv_count;i++) {
        int v0=ocv_points[i-1][1], v1=ocv_points[i][1];
        if(mv<=v0) return ocv_points[i-1][0];
        if(mv<=v1) return ocv_points[i-1][0]+((ocv_points[i][0]-ocv_points[i-1][0])*(mv-v0)+(v1-v0)/2)/(v1-v0);
    }
    return ocv_points[ocv_count-1][0];
}

static void header_status(void)
{
    /* BATV is terminal voltage. Average load and charger ripple before
     * applying the nonlinear board OCV table (header is polled at 1 Hz). */
    static int filtered_uv;
    static int64_t last_sample = -1000;
    int cap=read_int_file(BAT "capacity",-1), uv=read_int_file(BAT "voltage_now",-1);
    char status[32], usb[32];
    read_line(BAT "status",status,sizeof(status));
    read_line("/sys/class/android_usb/android0/state",usb,sizeof(usb));
    int measured=cap>=0 && cap<=100;
    int full=!strcmp(status,"Full");
    int64_t now=monotonic_ms();
    if (uv>0 && now-last_sample>=900) {
        filtered_uv=filtered_uv ? filtered_uv+(uv-filtered_uv)/32 : uv;
        last_sample=now;
    }
    battery_level=full ? 100 : measured ? cap : voltage_percent(filtered_uv/1000);
    const char *supply=(!strcmp(usb,"CONFIGURED") || !strcmp(usb,"CONNECTED")) ? "USB " : "";
    if(battery_level>=0)
        snprintf(battery_label,sizeof(battery_label),"%s%s%d%%",supply,
                 full || measured ? "" : "~",battery_level);
    else if(uv>0) snprintf(battery_label,sizeof(battery_label),"%s%.2f V",supply,uv/1000000.);
    else snprintf(battery_label,sizeof(battery_label),"%s--",supply);
    time_t t;
    struct tm tm; struct timespec up;
    FILE *anchor=fopen("/tmp/openatm-clock","r");
    long long base=0; int zone=0;
    if(anchor) { if(fscanf(anchor,"%lld %d",&base,&zone)!=2) base=0; fclose(anchor); }
    if(base>0 && zone>=-86400 && zone<=86400 && !clock_gettime(CLOCK_MONOTONIC,&up)) {
        t=base+up.tv_sec+zone;
        if(gmtime_r(&t,&tm)) strftime(clock_label,sizeof(clock_label),"%H:%M",&tm);
    } else if (local_clock(&tm) && tm.tm_year>=120)
        strftime(clock_label,sizeof(clock_label),clock_12h?"%I:%M %p":"%H:%M",&tm);
    else strcpy(clock_label,"--:--");
}

static int gpu_mhz(void) { return read_int_file(GPU_MHZ,-1); }

static const int dim_seconds[]={0,60,180,300,600};
static const int power_seconds[]={0,180,300,600,1800};
static const char *const led_modes[]={"Default","Off","On","Blink"};

static int idle_default(int row)
{
    return row==IDLE_DIM ? IDLE_DIM_DEFAULT : row==IDLE_BLANK ? IDLE_BLANK_DEFAULT : IDLE_OFF_DEFAULT;
}

static void setting_value(int row,char *buf,size_t sz)
{
    int v=-1;
    snprintf(buf,sz,"Unavailable");
    switch(row) {
    case IDLE_DIM ... IDLE_OFF:
        v=lcd_pref(row,0,3600,idle_default(row));
        if(!v) snprintf(buf,sz,"Off");
        else if(v%60) snprintf(buf,sz,"%d s",v);
        else snprintf(buf,sz,"%d min",v/60);
        break;
    case IDLE_LEVEL:
        snprintf(buf,sz,"%d%%",lcd_pref(row,5,50,IDLE_LEVEL_DEFAULT));
        break;
    case IDLE_LED:
        snprintf(buf,sz,"%s",led_modes[lcd_pref(row,0,LED_MODES-1,LED_AUTO)]);
        break;
    case THEME: snprintf(buf,sz,"%s",menu_palette.id[0]?menu_palette.name:themes[theme]); break;
    case LCD_GAMMA ... LCD_SATURATION:
        v=*lcd_level(&lcd_color,row);
        if(row==LCD_SATURATION) v=(100*v+3)/OPENATM_LCD_SATURATION_NEUTRAL;
        snprintf(buf,sz,row==LCD_LIFT || row==LCD_BRIGHTNESS ? "%+d%%" : "%d%%",v);
        break;
    case LCD_TEST: snprintf(buf,sz,"A   Open"); break;
    case LCD_LIGHT: {
        int max=read_int_file(BL "max_brightness",0), b=read_int_file(BL "brightness",-1);
        int duty=max<=0 ? pwm_duty(-1) : -1;
        v=max>0 && b>=0 ? b*100/max : duty>=0 ? (duty+1)*100/64 : -1;
        if (v>=0) snprintf(buf,sz,"%d%%",v);
        break;
    }
    case HDMI_MODE: {
        char mode[32]; read_line(hdmi_file(),mode,sizeof(mode));
        snprintf(buf,sz,"%s on launch",!strcmp(mode,"1080p")?"1080p":"720p"); break;
    }
    case CPU_TARGET:
        if(!userspace_governor()) { snprintf(buf,sz,"Userspace mode"); break; }
        /* fall through */
    case CPU_MIN: case CPU_MAX:
        v=read_int_file(row==CPU_MIN?CPUF "scaling_min_freq":row==CPU_MAX?CPUF "scaling_max_freq":
                        CPUF "scaling_setspeed",-1);
        if(v>0) snprintf(buf,sz,"%d MHz",v/1000);
        break;
    case CPU_GOV: read_line(CPUF "scaling_governor",buf,sz); break;
    case CPU_CORES: snprintf(buf,sz,"%d online",core_count()); break;
    case GPU_CLOCK: {
        int active=gpu_mhz(), next=read_int_file("/tmp/openatm-gpu",0);
        if(active>0 && next>0 && active!=next) snprintf(buf,sz,"%d > %d MHz",active,next);
        else if(next>0) snprintf(buf,sz,"%d MHz%s",next,active==next?"":" on load");
        else if(active>0) snprintf(buf,sz,"%d MHz / Auto",active);
        else snprintf(buf,sz,"Driver default");
        break;
    }
    case MEMORY: snprintf(buf,sz,"%d MiB usable",total_ram_mb()); break;
    case LAST_DDR: snprintf(buf,sz,"%s",last_ddr); break;
    case BENCH_CPU ... BENCH_SD: snprintf(buf,sz,"%s",bench_value(row)); break;
    case SWAP: v=read_int_file(SWAP_PREF,-1); if(v>=0) snprintf(buf,sz,"%d",v); break;
    case DDR_CLOCK: if(ddr_count) {
        int next=ddr_rates[ddr_index()];
        if(next==ddr_active) snprintf(buf,sz,"%d MHz",next);
        else snprintf(buf,sz,"%d > %d MHz",ddr_active,next);
    } else snprintf(buf,sz,"%s",last_ddr);
    break;
    case TIME_ZONE:
        snprintf(buf,sz,"UTC%c%02d:%02d",time_zone<0?'-':'+',abs(time_zone)/60,abs(time_zone)%60);
        break;
    case TIME_FORMAT: snprintf(buf,sz,"%s",clock_12h?"12-hour":"24-hour"); break;
    case TIME_YEAR ... TIME_MINUTE: {
        static const char *const formats[]={"%Y","%b","%d","%H","%M"};
        struct tm tm;
        if(local_clock(&tm)) strftime(buf,sz,formats[row-TIME_YEAR],&tm);
        break;
    }
    }
    if (!buf[0]) snprintf(buf,sz,"Unavailable");
}

static int change_setting(int row,int dir)
{
    char buf[256], current[64], path[80], *save=NULL;
    switch(row) {
    case IDLE_DIM ... IDLE_OFF: {
        int old=lcd_pref(row,0,3600,idle_default(row));
        const int *seconds=row==IDLE_DIM?dim_seconds:power_seconds;
        int count=row==IDLE_DIM?sizeof(dim_seconds)/sizeof(dim_seconds[0]):sizeof(power_seconds)/sizeof(power_seconds[0]);
        for(int i=dir>0?0:count-1;i>=0 && i<count;i+=dir) {
            if(dir>0 ? seconds[i]>old : seconds[i]<old)
                return save_number(row,seconds[i]) ? -2 : 0;
        }
        return -1;
    }
    case IDLE_LEVEL: case IDLE_LED: {
        int level=row==IDLE_LEVEL;
        int min=level?5:0, max=level?50:LED_MODES-1;
        int old=lcd_pref(row,min,max,level?IDLE_LEVEL_DEFAULT:LED_AUTO);
        int next=min+clamp_coord(old-min+dir*(level?5:1),max-min+1);
        return next==old ? -1 : save_number(row,next) ? -2 : 0;
    }
    case LCD_GAMMA ... LCD_SATURATION: {
        struct openatm_lcd_calibration old=lcd_color, next=old;
        __s32 *value=lcd_level(&next,row);
        int tone=OPENATM_LCD_TONE_LIMIT;
        int min=row<=LCD_CONTRAST ? 50 : row==LCD_SATURATION ? 0 : -tone;
        int max=row<=LCD_CONTRAST ? 150 : row==LCD_SATURATION ? OPENATM_LCD_SATURATION_MAX : tone;
        int step=row<=LCD_CONTRAST ? 5 : 1;
        int adjusted=min+clamp_coord(*value-min+dir*step,max-min+1);
        if(adjusted==*value) return -1;
        *value=adjusted;
        if(set_lcd_color(next)) return -1;
        if(!save_number(row,adjusted)) return 0;
        set_lcd_color(old);
        return -2;
    }
    case THEME: {
        int next=(theme+dir+3)%3;
        snprintf(buf,sizeof(buf),"%d",next);
        if (session_value(theme_file(),buf)) return -2;
        theme=next; return 0;
    }
    case HDMI_MODE:
        read_line(hdmi_file(),buf,sizeof(buf));
        return session_value(hdmi_file(),!strcmp(buf,"1080p")?"720p":"1080p") ? -2 : 0;
    case LCD_LIGHT: {
        int max=read_int_file(BL "max_brightness",0), b=read_int_file(BL "brightness",-1);
        if (max<=0 || b<0) {
            int duty=pwm_duty(-1);
            int next=clamp_coord(duty-4+dir*6,60)+4;
            if(duty<0 || next==duty || pwm_duty(next)!=next) return -1;
            snprintf(buf,sizeof(buf),"%d\n",next);
            if(!getenv("OPENATM_USERDATA") || !session_value("/data/config/backlight-duty",buf)) return 0;
            pwm_duty(duty);
            return -2;
        }
        int n=clamp_coord(b+dir*(max+9)/10,max+1);
        return update_number(row,BL "brightness",b,n?n:1);
    }
    case CPU_MIN: case CPU_MAX: case CPU_TARGET: {
        if(row==CPU_TARGET && !userspace_governor()) return -1;
        const char *limit=row==CPU_MIN?CPUF "scaling_min_freq":row==CPU_MAX?CPUF "scaling_max_freq":
                          CPUF "scaling_setspeed";
        int cur=read_int_file(limit,-1), next=0;
        int min=read_int_file(CPUF "scaling_min_freq",-1), max=read_int_file(CPUF "scaling_max_freq",-1);
        if(cur<=0 || min<=0 || max<=0) return -1;
        read_line(CPUF "scaling_available_frequencies",buf,sizeof(buf));
        for(char *s=strtok_r(buf," ",&save);s;s=strtok_r(NULL," ",&save)) {
            int f=atoi(s);
            if(f<=0 || (row!=CPU_MAX && f>max) || (row!=CPU_MIN && f<min) ||
               (dir>0 ? f<=cur : f>=cur)) continue;
            if(!next || (dir>0 ? f<next : f>next)) next=f;
        }
        return next ? update_number(row,limit,cur,next) : -1;
    }
    case CPU_GOV: {
        read_line(CPUF "scaling_available_governors",buf,sizeof(buf));
        read_line(CPUF "scaling_governor",current,sizeof(current));
        char *choices[24]; int n=0, pos=-1;
        for(char *s=strtok_r(buf," ",&save);s && n<24;s=strtok_r(NULL," ",&save)) {
            if(!strcmp(s,current)) pos=n;
            choices[n++]=s;
        }
        if(pos<0 || n<2) return -1;
        const char *want=choices[(pos+n+dir)%n];
        if(set_governor(want)) return -1;
        pref_path(row,path);
        if(!session_value(path,want)) { restore_cpu_target(); return 0; }
        set_governor(current);
        return -2;
    }
    case CPU_CORES: {
        int old=core_count(), next=old+dir;
        if(apply_cores(next)) return -1;
        if(!save_number(row,next)) return 0;
        apply_cores(old);
        return -2;
    }
    case SWAP: {
        int v=read_int_file(SWAP_PREF,-1);
        return v<0 ? -1 : update_number(row,SWAP_PREF,v,clamp_coord(v+10*dir,101));
    }
    case GPU_CLOCK: {
        int now=read_int_file("/tmp/openatm-gpu",0), i=0;
        int count=sizeof(gpu_rates)/sizeof(gpu_rates[0]);
        for(int j=1;j<count;j++) if(gpu_rates[j]==now) i=j;
        int next=gpu_rates[(i+dir+count)%count];
        if(apply_gpu(next)) return -1;
        if(!getenv("OPENATM_USERDATA") || !save_number(row,next)) return 0;
        apply_gpu(now);
        return -2;
    }
    case DDR_CLOCK: {
        int next=ddr_index()+dir;
        if(next<0 || next>=ddr_count) return -1;
        int old=ddr_rates[ddr_index()];
        snprintf(buf,sizeof(buf),"%d",ddr_rates[next]);
        if(session_value("/tmp/openatm-ddr-next",buf)) return -2;
        if(!getenv("OPENATM_USERDATA") || !save_number(row,ddr_rates[next])) return 0;
        snprintf(buf,sizeof(buf),"%d",old);
        session_value("/tmp/openatm-ddr-next",buf);
        return -2;
    }
    case TIME_ZONE: {
        int next=time_zone+dir*15;
        if(next< -720 || next>840) return -1;
        if(save_number(row,next)) return -2;
        time_zone=next;
        use_time_zone();
        return 0;
    }
    case TIME_FORMAT:
        if(save_number(row,!clock_12h)) return -2;
        clock_12h=!clock_12h;
        return 0;
    case TIME_YEAR ... TIME_MINUTE: return change_clock(row,dir);
    default: return -1;
    }
}
