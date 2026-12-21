#ifndef OPENATM_APPEARANCE_H
#define OPENATM_APPEARANCE_H

#include "openatm-theme.h"
#include <math.h>
#ifdef __ARM_NEON
#include <arm_neon.h>
#endif

struct openatm_glass_surface {
    uint16_t *pixels;
    int width,height;
    float scale,x,y;
    const struct openatm_palette *palette;
};

static inline uint16_t openatm_glass_dither(int r,int g,int b,int x,int y)
{
    static const uint8_t bayer[]={
         0,48,12,60, 3,51,15,63, 32,16,44,28,35,19,47,31,
         8,56, 4,52,11,59, 7,55, 40,24,36,20,43,27,39,23,
         2,50,14,62, 1,49,13,61, 34,18,46,30,33,17,45,29,
        10,58, 6,54, 9,57, 5,53, 42,26,38,22,41,25,37,21
    };
    int bias=4*bayer[(y&7)*8+(x&7)]+2;
    return ((r*31+bias)/255<<11) | ((g*63+bias)/255<<5) | (b*31+bias)/255;
}

static inline uint16_t openatm_glass_mix(uint16_t base,uint16_t light,unsigned a)
{
    unsigned b=(base|((unsigned)base<<16))&0x07e0f81f;
    unsigned l=(light|((unsigned)light<<16))&0x07e0f81f;
    unsigned v=(b+(((l-b)*a)>>5))&0x07e0f81f;
    return (uint16_t)(v|(v>>16));
}

static inline struct openatm_glass_surface openatm_glass_view(uint16_t *pixels,int w,int h,
                                                               const struct openatm_palette *palette)
{
    float scale=fminf(w/800.f,h/480.f);
    return (struct openatm_glass_surface){pixels,w,h,scale,(w-800*scale)*.5f,(h-480*scale)*.5f,palette};
}

/* The CPU backdrop and the moving GLES mesh share the same Bezier paths. */
static inline float openatm_wave_y(float x,int band)
{
    float t=x;
    for(int k=0;k<3;k++) {
        float u=1-t;
        t-=(3*t*u*(.36f*u+.73f*t)+t*t*t-x)/(3*(.36f*u*u+.74f*u*t+.27f*t*t));
    }
    float u=1-t;
    return u*u*u*(285+70*band)+3*t*u*u*(475+60*band)+3*t*t*u*(55+90*band)+t*t*t*(155+72*band);
}

static inline void openatm_glass_background_pixels(struct openatm_glass_surface s,uint8_t *rgb)
{
    const struct openatm_style *p=openatm_style(s.palette);
    const int light=openatm_palette_is_light(s.palette);
    uint32_t ramp[256][4];
    for(int i=0;i<256;i++) {
        int half=i>=128;
        uint32_t c=openatm_color_mix(p->bg[half],p->bg[1+half],(i-half*128)*255/127);
        ramp[i][0]=c;
        for(int k=0;k<3;k++) {
            uint32_t tint=openatm_color_mix(p->wave[k],p->wave[(k+1)%3],i);
            c=openatm_color_mix(c,tint,light?52+i*4/255:136-i*24/255);
            ramp[i][k+1]=c;
        }
    }
    int w=s.width,h=s.height;
    int16_t bands[w][3];
    for(int x=0;x<w;x++) for(int k=0;k<3;k++)
        bands[x][k]=(int)(openatm_wave_y((x+.5f)/w,k)*h/480.f);
    unsigned step=((uint64_t)255<<16)*w/(w*w+h*h);
    for(int y=0;y<h;y++) {
        unsigned u=(uint64_t)y*h*(255u<<16)/(w*w+h*h);
        for(int x=0;x<w;x++,u+=step) {
            int k=(y>=bands[x][0])+(y>=bands[x][1])+(y>=bands[x][2]);
            uint32_t c=ramp[u>>16][k];
            if(k && y==bands[x][k-1]) c=openatm_color_mix(c,0xffffff,56);
            if(rgb) { *rgb++=c>>16; *rgb++=c>>8; *rgb++=c; }
            else s.pixels[y*w+x]=openatm_glass_dither(c>>16,c>>8&255,c&255,x,y);
        }
    }
}

static inline void openatm_glass_background(struct openatm_glass_surface s)
{
    openatm_glass_background_pixels(s,NULL);
}

/* Integrate the horizontal span at four heights inside a corner pixel.
 * Only fractional edges need sampling. The middle stays a solid NEON run. */
struct openatm_span {
    float left,right,inset[4],height;
    int first,full,until,last;
};

static inline struct openatm_span openatm_round_span(float l,float t,float w,float h,float r,int row)
{
    float y0=fmaxf(row,t),y1=fminf(row+1,t+h);
    struct openatm_span s={.left=l,.right=l+w,.height=y1-y0};
    if(y1<=y0 || w<=0) return s;
    float lo=0,hi=0;
    if(r>0 && (y0<t+r || y1>t+h-r)) {
        lo=r;
        for(int i=0;i<4;i++) {
            float y=y0+(i+.5f)*.25f*s.height;
            float d=fmaxf(0,r-fminf(y-t,t+h-y));
            float edge=r-sqrtf(fmaxf(0,r*r-d*d));
            s.inset[i]=edge;
            lo=fminf(lo,edge); hi=fmaxf(hi,edge);
        }
    }
    s.first=(int)floorf(l+lo); s.last=(int)ceilf(l+w-lo);
    s.full=(int)ceilf(l+hi); s.until=(int)floorf(l+w-hi);
    return s;
}

static inline float openatm_span_area(const struct openatm_span *s,int col)
{
    if(col<s->first || col>=s->last) return 0;
    if(col>=s->full && col<s->until) return s->height;
    float total=0;
    for(int i=0;i<4;i++) {
        float l=fmaxf(col,s->left+s->inset[i]);
        float r=fminf(col+1,s->right-s->inset[i]);
        total+=fmaxf(0,r-l);
    }
    return total*.25f*s->height;
}

static inline void openatm_glass_shape(struct openatm_glass_surface s,float x,float y,float w,float h,
                                       float radius,uint32_t upper,uint32_t lower,unsigned opacity)
{
    if(w<=0 || h<=0) return;
    float left=s.x+x*s.scale,top=s.y+y*s.scale,width=w*s.scale,height=h*s.scale,bottom=top+height;
    float r=fmaxf(0,fminf(radius*s.scale,.5f*fminf(width,height)));
    int first=fmaxf(0,floorf(top)),last=fminf(s.height,ceilf(bottom));
    for(int row=first;row<last;row++) {
        float y0=fmaxf(top,row),y1=fminf(bottom,row+1),middle=(y0+y1)*.5f;
        struct openatm_span span=openatm_round_span(left,top,width,height,r,row);
        uint32_t rgb=openatm_color_mix(upper,lower,255*(middle-top)/height);
        int x0=span.first<0?0:span.first,x1=span.last>s.width?s.width:span.last;
        int full=span.full,until=span.until;
        float weight=32.f*opacity/255.f;
        unsigned alpha=(unsigned)(span.height*weight+.5f);
        int col=x0;
#ifdef __ARM_NEON
        for(;col<full && col<x1;col++) {
            uint16_t *d=s.pixels+row*s.width+col;
            uint16_t c=openatm_glass_dither(rgb>>16,(rgb>>8)&255,rgb&255,col,row);
            *d=openatm_glass_mix(*d,c,(unsigned)(weight*openatm_span_area(&span,col)+.5f));
        }
        if(col+8<=until && col+8<=x1) {
            uint16_t tile[8];
            for(int i=0;i<8;i++) tile[i]=openatm_glass_dither(rgb>>16,(rgb>>8)&255,rgb&255,col+i,row);
            uint16x8_t color=vld1q_u16(tile);
            int stop=until<x1?until:x1;
            uint16x8_t mask=vdupq_n_u16(31);
            uint16x8_t cr=vmulq_n_u16(vshrq_n_u16(color,11),alpha);
            uint16x8_t cg=vmulq_n_u16(vandq_u16(color,vdupq_n_u16(2016)),alpha);
            uint16x8_t cb=vmulq_n_u16(vandq_u16(color,mask),alpha);
            for(;col+8<=stop;col+=8) {
                uint16_t *d=s.pixels+row*s.width+col;
                if(alpha==32) { vst1q_u16(d,color); continue; }
                uint16x8_t v=vld1q_u16(d);
                uint16x8_t red=vmlaq_n_u16(cr,vshrq_n_u16(v,11),32-alpha);
                uint16x8_t green=vmlaq_n_u16(cg,vandq_u16(v,vdupq_n_u16(2016)),32-alpha);
                uint16x8_t blue=vmlaq_n_u16(cb,vandq_u16(v,mask),32-alpha);
                vst1q_u16(d,vorrq_u16(vshlq_n_u16(vshrq_n_u16(red,5),11),
                    vorrq_u16(vandq_u16(vshrq_n_u16(green,5),vdupq_n_u16(2016)),vshrq_n_u16(blue,5))));
            }
        }
#endif
        for(;col<x1;col++) {
            unsigned a=alpha;
            if(col<full || col>=until) a=(unsigned)(weight*openatm_span_area(&span,col)+.5f);
            uint16_t *pixel=s.pixels+row*s.width+col;
            uint16_t color=openatm_glass_dither(rgb>>16,(rgb>>8)&255,rgb&255,col,row);
            *pixel=a==32?color:openatm_glass_mix(*pixel,color,a);
        }
    }
}

/* Opaque focus fill with the diagonal palette ramp. Precompute the
 * horizontal component once, including the antialiased rounded corners. */
static inline void openatm_kit_panel(struct openatm_glass_surface s,float x,float y,float w,float h,float r,int active)
{
    const struct openatm_palette *p=s.palette;
    const struct openatm_style *k=openatm_style(p);
    if(w<6 || h<6) return;
    if(!active) {
        openatm_glass_shape(s,x,y+3,w,h,r,0x172243,0x172243,24);
        openatm_glass_shape(s,x,y,w,h,r,k->panel>>8,k->glass>>8,((k->panel&255)+(k->glass&255))/2);
    } else {
        int left=roundf(s.x+x*s.scale),top=roundf(s.y+y*s.scale);
        int width=roundf(w*s.scale),height=roundf(h*s.scale);
        float radius=fminf(r*s.scale,fminf(width,height)*.5f);
        uint16_t colors[256];
        for(int i=0;i<256;i++) {
            unsigned c=openatm_color_mix(p->accent,p->focus,i);
            colors[i]=openatm_glass_dither(c>>16,c>>8&255,c&255,3,3);
        }
        unsigned step=((uint64_t)255<<16)*width/(width*width+height*height);
        for(int j=0;j<height;j++) {
            int row=top+j;
            if(row<0 || row>=s.height) continue;
            struct openatm_span span=openatm_round_span(left,top,width,height,radius,row);
            uint16_t *dst=s.pixels+row*s.width;
            int first=span.first<0?0:span.first,last=span.last>s.width?s.width:span.last;
            unsigned u=(uint64_t)j*height*(255u<<16)/(width*width+height*height)+step*(first-left);
            for(int col=first;col<last;col++,u+=step) {
                uint16_t c=colors[u>>16];
                if(col>=span.full && col<span.until) dst[col]=c;
                else dst[col]=openatm_glass_mix(dst[col],c,(unsigned)(32*openatm_span_area(&span,col)+.5f));
            }
        }
    }
    // Outer rim and inner highlight without repainting the panel interior.
    for(int pass=0;pass<2;pass++) {
        float m=pass?2.5f:0;
        float radius=fminf(r,fminf(w,h)*.5f)-m;
        if(radius<1) continue;
        float l=s.x+x*s.scale,t=s.y+y*s.scale,width=w*s.scale,height=h*s.scale;
        if(active) {
            l=roundf(l); t=roundf(t); width=roundf(width); height=roundf(height);
        }
        m*=s.scale;
        l+=m; t+=m; width-=2*m; height-=2*m;
        radius=fminf(radius*s.scale,.5f*fminf(width,height));
        float stroke=fmaxf(1,(active && !pass?2.f:1.f)*s.scale);
        unsigned a=pass?7:active?32:(k->edge&255)*32/255;
        for(int row=(int)floorf(t);row<t+height;row++) {
            if((unsigned)row>=(unsigned)s.height) continue;
            struct openatm_span outer=openatm_round_span(l,t,width,height,radius,row);
            struct openatm_span inner=openatm_round_span(l+stroke,t+stroke,width-2*stroke,
                                                         height-2*stroke,fmaxf(0,radius-stroke),row);
            int last=outer.last>s.width?s.width:outer.last;
            for(int col=outer.first<0?0:outer.first;col<last;col++) {
                if(inner.height==1 && col>=inner.full && col<inner.until) {
                    col=inner.until-1;
                    continue;
                }
                float band=openatm_span_area(&outer,col)-openatm_span_area(&inner,col);
                int weight=(int)(a*band+.5f);
                if(weight>0) {
                    uint16_t *dst=s.pixels+row*s.width+col;
                    *dst=openatm_glass_mix(*dst,0xffff,weight);
                }
            }
        }
    }
}

struct openatm_glass_material {
    uint32_t top,bottom,rim,shadow;
    unsigned opacity;
};

static inline struct openatm_glass_material openatm_glass_tint(const struct openatm_palette *p,int focus)
{
    int light=openatm_palette_is_light(p);
    uint32_t bottom=focus?p->focus:p->tile;
    if(light) return (struct openatm_glass_material){
        openatm_color_mix(bottom,0xffffff,120),bottom,0xffffff,
        openatm_color_mix(p->focus,p->accent,72),focus?72:120};
    uint32_t top=openatm_color_mix(bottom,p->accent,focus?116:86);
    uint32_t rim=openatm_color_mix(p->accent,0xffffff,focus?156:196);
    return (struct openatm_glass_material){top,bottom,rim,openatm_color_mix(p->bg,0x0b1120,95),
                                          focus?58:21};
}

static inline float openatm_glass_unit(float value)
{
    return fmaxf(0,fminf(1,value));
}

static inline float openatm_glass_bevel(float w,float h,float radius)
{
    return fminf(.30f*fminf(w,h),fmaxf(2.5f,.78f*radius));
}

static inline uint16_t openatm_glass_sample(const uint16_t *src,int width,int height,float x,float y)
{
    x=fmaxf(0,fminf(width-1,x));
    y=fmaxf(0,fminf(height-1,y));
    int x0=(int)x,y0=(int)y,x1=x0<width-1?x0+1:x0,y1=y0<height-1?y0+1:y0;
    unsigned u=(x-x0)*32+.5f,v=(y-y0)*32+.5f;
    uint16_t a=openatm_glass_mix(src[y0*width+x0],src[y0*width+x1],u);
    uint16_t b=openatm_glass_mix(src[y1*width+x0],src[y1*width+x1],u);
    return openatm_glass_mix(a,b,v);
}

struct openatm_glass_ray {
    float bend;
    unsigned shade,shine,coverage;
};

static inline struct openatm_glass_ray openatm_glass_ray(float inside,float nx,float ny,float bevel)
{
    float edge=openatm_glass_unit(1-inside/bevel);
    // Snell's law for air to glass along the circular bevel.
    const float eta=.667f;
    float face=sqrtf(fmaxf(0,1-edge*edge));
    float k=eta*face-sqrtf(1-eta*eta*edge*edge);
    float light=nx*-.57f+ny*-.82f;
    float upper=fmaxf(0,light),lower=fmaxf(0,-light),reflection=1-face;
    float spec=(.06f+.69f*upper*upper*upper+.48f*lower*lower*lower*lower)*
               fmaxf(.7f*reflection*reflection*reflection*reflection,
                     openatm_glass_unit(1-fabsf(inside-1.1f)/1.65f));
    float recess=.22f*lower*openatm_glass_unit(inside/2)*edge*edge;
    return (struct openatm_glass_ray){-k*edge*bevel*1.65f/fmaxf(.55f,eta-k*face),
        recess*32+.5f,spec*32+.5f,openatm_glass_unit(inside+.5f)*32+.5f};
}

static inline uint16_t openatm_glass_finish(uint16_t base,uint16_t sample,uint16_t fill,unsigned tint,
                                        uint16_t shade,uint16_t rim,struct openatm_glass_ray ray)
{
    uint16_t color=openatm_glass_mix(sample,fill,tint);
    color=openatm_glass_mix(color,shade,ray.shade);
    color=openatm_glass_mix(color,rim,ray.shine);
    return ray.coverage==32?color:openatm_glass_mix(base,color,ray.coverage);
}

static inline void openatm_glass_panel(struct openatm_glass_surface s,float x,float y,float w,float h,float radius,int focus)
{
    float width=w*s.scale,height=h*s.scale;
    if(width<=0 || height<=0) return;
    float left=s.x+x*s.scale,top=s.y+y*s.scale,cx=left+width*.5f,cy=top+height*.5f;
    float r=fminf(radius*s.scale,.5f*fminf(width,height));
    float bevel=openatm_glass_bevel(width,height,r);
    int x0=fmaxf(0,floorf(left-1)),y0=fmaxf(0,floorf(top-1));
    int x1=fminf(s.width,ceilf(left+width+1)),y1=fminf(s.height,ceilf(top+height+1));
    if(x1<=x0 || y1<=y0) return;
    int pitch=x1-x0,rows=y1-y0;
    /* Sample the undistorted layer so adjacent pixels cannot feed back into the lens. */
    uint16_t *behind=malloc((size_t)pitch*rows*sizeof(*behind));
    if(behind) for(int j=0;j<rows;j++)
        memcpy(behind+j*pitch,s.pixels+(y0+j)*s.width+x0,pitch*sizeof(*behind));
    struct openatm_glass_material m=openatm_glass_tint(s.palette,focus);
    unsigned tint=(m.opacity*32+127)/255;
    const float shoulder=fmaxf(r,bevel);
    const int run_start=fmaxf(x0,fminf(x1,ceilf(left+shoulder-.5f)));
    const int run_end=fmaxf(run_start,fminf(x1,floorf(left+width-shoulder-.5f)+1));
    for(int row=y0;row<y1;row++) {
        float py=row+.5f-cy,dy=fabsf(py)-(height*.5f-r);
        float straight=r-dy;
        if(straight<=-.5f) continue;
        unsigned v=255*openatm_glass_unit((row+.5f-top)/height);
        uint32_t body=openatm_color_mix(m.top,m.bottom,v);
        uint16_t fill[8],rim[8],shade[8];
        for(int i=0;i<8;i++) {
            fill[i]=openatm_glass_dither(body>>16,(body>>8)&255,body&255,i,row);
            rim[i]=openatm_glass_dither(m.rim>>16,(m.rim>>8)&255,m.rim&255,i,row);
            shade[i]=openatm_glass_dither(m.shadow>>16,(m.shadow>>8)&255,m.shadow&255,i,row);
        }
        uint16_t *dst=s.pixels+row*s.width;
        for(int col=x0;col<x1;col++) {
            if(col==run_start && run_start<run_end) {
                // A straight bevel bends all pixels on this scanline by the same amount.
                if(straight>=bevel) {
                    for(;col<run_end;col++) dst[col]=openatm_glass_mix(dst[col],fill[col&7],tint);
                } else {
                    float ny=copysignf(1,py);
                    struct openatm_glass_ray ray=openatm_glass_ray(straight,0,ny,bevel);
                    float sy=fmaxf(0,fminf(rows-1,row-y0-ny*ray.bend));
                    int y0s=(int)sy,y1s=y0s<rows-1?y0s+1:y0s;
                    unsigned weight=(sy-y0s)*32+.5f;
                    for(;col<run_end;col++) {
                        int i=col&7,x=col-x0;
                        uint16_t sample=behind?openatm_glass_mix(behind[y0s*pitch+x],
                            behind[y1s*pitch+x],weight):dst[col];
                        dst[col]=openatm_glass_finish(dst[col],sample,fill[i],tint,shade[i],rim[i],ray);
                    }
                }
                col--;
                continue;
            }
            float px=col+.5f-cx,dx=fabsf(px)-(width*.5f-r);
            float inside=0,nx=0,ny=0;
            if(dx>0 && dy>0) {
                float len=sqrtf(dx*dx+dy*dy);
                inside=r-len;
                nx=dx/len; ny=dy/len;
            } else if(dx>dy) { inside=r-dx; nx=1; }
            else { inside=r-dy; ny=1; }
            if(inside<=-.5f) continue;
            int i=col&7;
            if(inside>=bevel) {
                dst[col]=openatm_glass_mix(dst[col],fill[i],tint);
                continue;
            }
            nx=copysignf(nx,px); ny=copysignf(ny,py);
            struct openatm_glass_ray ray=openatm_glass_ray(inside,nx,ny,bevel);
            uint16_t sample=behind?openatm_glass_sample(behind,pitch,rows,
                col-x0-nx*ray.bend,row-y0-ny*ray.bend):dst[col];
            dst[col]=openatm_glass_finish(dst[col],sample,fill[i],tint,shade[i],rim[i],ray);
        }
    }
    free(behind);
}

static inline unsigned openatm_glass_coverage(const unsigned char *mask,int x,int y)
{
    unsigned value=mask[y*40+x/2];
    return x&1?value&15:value>>4;
}

static inline void openatm_glass_icon(struct openatm_glass_surface s,const unsigned char *mask,
                                     int x,int y,int size,uint32_t ink)
{
    int dim=lroundf(size*s.scale),left=lroundf(s.x+x*s.scale),top=lroundf(s.y+y*s.scale);
    if(dim<1) return;
    uint16_t tint=openatm_glass_dither(ink>>16,(ink>>8)&255,ink&255,0,0);
    for(int i=0;i<dim;i++) for(int j=0;j<dim;j++) {
        float yy=fmaxf(0,(i+.5f)*80.f/dim-.5f),xx=fmaxf(0,(j+.5f)*80.f/dim-.5f);
        int u=(int)xx,v=(int)yy,u1=u<79?u+1:u,v1=v<79?v+1:v;
        float fx=xx-u,fy=yy-v;
        float a=(1-fy)*((1-fx)*openatm_glass_coverage(mask,u,v)+fx*openatm_glass_coverage(mask,u1,v))+
                fy*((1-fx)*openatm_glass_coverage(mask,u,v1)+fx*openatm_glass_coverage(mask,u1,v1));
        if((unsigned)(left+j)>=(unsigned)s.width || (unsigned)(top+i)>=(unsigned)s.height || !a) continue;
        uint16_t *pixel=s.pixels+(top+i)*s.width+left+j;
        *pixel=openatm_glass_mix(*pixel,tint,(unsigned)(a*32/15+.5f));
    }
}

#endif
