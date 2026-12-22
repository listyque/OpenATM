#ifndef XGB35_BACKLIGHT_H
#define XGB35_BACKLIGHT_H

#include <fcntl.h>
#include <stdint.h>
#include <sys/mman.h>
#include <unistd.h>

/* Caller must identify the XGB35 LCD before using the board's PWM0. */
static int xgb35_pwm_duty(int want)
{
    int fd=open("/dev/mem",(want>=0?O_RDWR:O_RDONLY)|O_SYNC|O_CLOEXEC);
    if(fd<0) return -1;
    void *base=mmap(NULL,4096,PROT_READ|(want>=0?PROT_WRITE:0),MAP_SHARED,fd,0xb01c0000ULL);
    close(fd);
    if(base==MAP_FAILED) return -1;
    volatile uint32_t *p=(volatile uint32_t *)base+0x50/4;
    uint32_t old=*p;
    int duty=(old>>19)&1023, result=-1;
    if((old&0x7ffff)==0x8100 && duty<=63 && want<=63) {
        if(want>=0) {
            duty=want;
            *p=(old&~(1023u<<19))|((unsigned)duty<<19);
        }
        if(((*p>>19)&1023)==(unsigned)duty) result=duty;
    }
    munmap(base,4096);
    return result;
}

#endif
