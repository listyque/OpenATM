/* RGB565 scanlines for the launcher. Scalar tails also handle odd-sized panels. */
#ifdef __ARM_NEON
#include <arm_neon.h>

static uint16x8_t lerp565_weights(uint16x8_t a,uint16x8_t b,uint16x8_t w)
{
    uint16x8_t inv=vsubq_u16(vdupq_n_u16(32),w);
    uint16x8_t m5=vdupq_n_u16(31), m6=vdupq_n_u16(63);
    uint16x8_t red=vmlaq_u16(vmulq_u16(vshrq_n_u16(a,11),inv),vshrq_n_u16(b,11),w);
    uint16x8_t green=vmlaq_u16(vmulq_u16(vandq_u16(vshrq_n_u16(a,5),m6),inv),vandq_u16(vshrq_n_u16(b,5),m6),w);
    uint16x8_t blue=vmlaq_u16(vmulq_u16(vandq_u16(a,m5),inv),vandq_u16(b,m5),w);
    return vorrq_u16(vshlq_n_u16(vshrq_n_u16(red,5),11),
                     vorrq_u16(vandq_u16(green,vdupq_n_u16(0x7e0)),vshrq_n_u16(blue,5)));
}

static uint16x8_t lerp565x8(uint16x8_t a,uint16x8_t b,uint16_t weight)
{
    return lerp565_weights(a,b,vdupq_n_u16(weight));
}
#endif

static void copy565(uint16_t *dst,const uint16_t *src,size_t count)
{
#ifdef __ARM_NEON
    while(count>=32) {
        uint16x8_t a=vld1q_u16(src), b=vld1q_u16(src+8);
        uint16x8_t c=vld1q_u16(src+16), d=vld1q_u16(src+24);
        vst1q_u16(dst,a); vst1q_u16(dst+8,b);
        vst1q_u16(dst+16,c); vst1q_u16(dst+24,d);
        dst+=32; src+=32; count-=32;
    }
#endif
    memcpy(dst,src,count*sizeof(*dst));
}

/* Four adjacent framebuffer lines receive forward, contiguous writes. */
static void rotate565(uint16_t *dst,int stride,const uint16_t *src,int width,int height,int top,int end,int left,int right)
{
    int x=left;
#ifdef __ARM_NEON
    for(;x+4<=right;x+=4) {
        int y=end;
        for(;y-4>=top;y-=4) {
            const uint16_t *p=src+(y-1)*width+x;
            uint16x4x2_t ab=vtrn_u16(vld1_u16(p),vld1_u16(p-width));
            uint16x4x2_t cd=vtrn_u16(vld1_u16(p-2*width),vld1_u16(p-3*width));
            uint32x2x2_t even=vtrn_u32(vreinterpret_u32_u16(ab.val[0]),vreinterpret_u32_u16(cd.val[0]));
            uint32x2x2_t odd=vtrn_u32(vreinterpret_u32_u16(ab.val[1]),vreinterpret_u32_u16(cd.val[1]));
            uint16_t *q=dst+x*stride+height-y;
            vst1_u16(q,vreinterpret_u16_u32(even.val[0]));
            vst1_u16(q+stride,vreinterpret_u16_u32(odd.val[0]));
            vst1_u16(q+2*stride,vreinterpret_u16_u32(even.val[1]));
            vst1_u16(q+3*stride,vreinterpret_u16_u32(odd.val[1]));
        }
        for(;y>top;y--) for(int i=0;i<4;i++)
            dst[(x+i)*stride+height-y]=src[(y-1)*width+x+i];
    }
#endif
    for(;x<right;x++) for(int y=top;y<end;y++)
        dst[x*stride+height-1-y]=src[y*width+x];
}

static inline void rotate_panel565(uint16_t *dst,int stride,const uint16_t *src,
                                   int width,int height,int top,int end,int left,int right,int rotation)
{
    if (rotation > 0) {
        rotate565(dst,stride,src,width,height,top,end,left,right);
        return;
    }
    /* Reverse both row strides to use the same tiled NEON transpose for
       counter-clockwise panels. Damage bounds are in logical coordinates. */
    rotate565(dst+(width-1)*stride,-stride,src+(height-1)*width,-width,height,
              height-end,height-top,left,right);
}
