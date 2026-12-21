/* One bit per 16-pixel strip. Both inks retain their original antialias coverage. */
struct scroll_layer {
    uint8_t *ink;
    uint32_t *occupied, *damage;
    uint16_t *lens;
    int words, row, visual, lens_top, last_theme, footer_dirty;
    char battery[sizeof battery_label], clock[sizeof clock_label];
    int seconds;
};

static void free_scroll(struct scroll_layer *c)
{
    if (!c) return;
    free(c->ink); free(c->occupied); free(c->damage); free(c->lens); free(c);
}

static struct scroll_layer *prepare_scroll(struct list_layout l)
{
    struct scroll_layer *c=calloc(1,sizeof(*c));
    if (!c) return NULL;
    int lines=l.row*MENU_COUNT;
    c->words=(W+511)/512;
    c->row=l.row;
    c->visual=c->lens_top=-1;
    c->ink=calloc(lines,W);
    c->lens=malloc((size_t)W*l.row*sizeof(*c->lens));
    c->occupied=calloc((size_t)lines*c->words,sizeof(*c->occupied));
    c->damage=calloc((size_t)H*c->words,sizeof(*c->damage));
    if (!c->ink || !c->lens || !c->occupied || !c->damage) { free_scroll(c); return NULL; }
    for(int n=0;n<MENU_COUNT;n++) {
        row_ink=c->ink+(size_t)n*l.row*W;
        draw_list_row(n,(l.row-16*l.scale)/2,l,0,l.row);
    }
    row_ink=NULL;
    for(int y=0;y<lines;y++) for(int x=0;x<W;x++)
        if(c->ink[y*W+x]) c->occupied[y*c->words+x/512]|=1u<<((x/16)%32);
    return c;
}

static void compose_strip(uint16_t *dst,const uint16_t *base,const uint8_t *ink,int n,int selected)
{
    const uint16_t white=selected?selected_ink():menu_ink(),ice=selected?selected_ink():menu_muted();
    int i=0;
#ifdef __ARM_NEON
    for(;i+8<=n;i+=8) {
        uint8x8_t m=vld1_u8(ink+i);
        uint16x8_t src=vld1q_u16(base+i);
        if (vget_lane_u64(vreinterpret_u64_u8(m),0)) {
            uint8x8_t weight=vand_u8(m,vdup_n_u8(63));
            uint16x8_t color=vbslq_u16(vcgeq_u16(vmovl_u8(m),vdupq_n_u16(64)),vdupq_n_u16(white),vdupq_n_u16(ice));
            src=lerp565_weights(src,color,vmovl_u8(weight));
        }
        vst1q_u16(dst+i,src);
    }
#endif
    for(;i<n;i++) {
        int a=ink[i]&63;
        dst[i]=a?mix565(base[i],ink[i]&64?white:ice,a):base[i];
    }
}

/* Visit horizontal runs of damage in RAM, then the same runs in scanout. */
static int next_run(uint32_t *bits,int *first)
{
    if (!*bits) return 0;
    *first=__builtin_ctz(*bits);
    uint32_t remaining=~(*bits>>*first);
    int count=remaining?__builtin_ctz(remaining):32;
    int end=*first+count;
    *bits=end==32?0:*bits&(~0u<<end);
    return count*16;
}

static void scroll_frame(struct scroll_layer *c,struct list_layout l,int visual)
{
    float s=l.scale;
    int cap=(MENU_COUNT-l.rows)*256;
    int camera=clamp_coord(visual-3*256,cap+1), previous=clamp_coord(c->visual-3*256,cap+1);
    int source=camera*l.row/256, old_source=previous*l.row/256;
    int lens_y=l.top+(visual-camera)*l.row/256+px(2);
    int old_y=l.top+(c->visual-previous)*l.row/256+px(2);
    int h=l.row-2*px(2);
    if(c->lens_top!=lens_y) {
        copy565(back+lens_y*W,wall+lens_y*W,(size_t)h*W);
        draw_focus_lens(l.pad+5*s,lens_y,W-2*l.pad-16*s,h,smaller(11*s,h/2));
        copy565(c->lens,back+lens_y*W,(size_t)h*W);
        c->lens_top=lens_y;
        /* Staging the lens in back also removed text across these rows. */
    }
    int scrollbar=W-px(28),bar_width=px(4);
    for(int y=l.top;y<l.end;y++) {
        int line=y-l.top+source, old_line=y-l.top+old_source;
        int in_lens=y>=lens_y && y<lens_y+h;
        int moved=lens_y!=old_y && (in_lens || (y>=old_y && y<old_y+h));
        if(source==old_source && lens_y!=old_y && !moved) {
            memset(c->damage+y*c->words,0,c->words*sizeof(*c->damage));
            continue;
        }
        const uint16_t *base=in_lens?c->lens+(y-lens_y)*W:wall+y*W;
        for(int word=0;word<c->words;word++) {
            uint32_t bits=moved?~0u:c->occupied[line*c->words+word]|c->occupied[old_line*c->words+word];
            if (cap && word==scrollbar/512) bits|=1u<<((scrollbar/16)%32);
            if (cap && word==(scrollbar+bar_width-1)/512) bits|=1u<<(((scrollbar+bar_width-1)/16)%32);
            c->damage[y*c->words+word]=bits;
            int first,len;
            while((len=next_run(&bits,&first))) {
                int x=word*512+first*16;
                if(x>=W) break;
                compose_strip(back+y*W+x,base+x,c->ink+line*W+x,smaller(len,W-x),in_lens);
            }
        }
    }
    if(cap) {
        int track=l.row*l.rows,thumb=track*l.rows/MENU_COUNT;
        int y=l.top+(int)((int64_t)camera*(track-thumb)/cap);
        fill_rect(scrollbar,y,bar_width,thumb,color565(menu_palette.accent));
    }
    c->footer_dirty=(visual+128)/256!=(c->visual+128)/256;
    if(c->footer_dirty) {
        for(int y=l.foot;y<H;y++) copy565(back+y*W+W/3,wall+y*W+W/3,W-W/3);
        draw_list_footer(l,visual);
    }
}

static void present_dirty(const struct scroll_layer *c,int top,int end,uint16_t *dst,int stride,int rotate)
{
    int step=rotate?8:1;
    for(int y=top;y<end;y+=step) for(int word=0;word<c->words;word++) {
        int bottom=smaller(y+step,end);
        uint32_t bits=c->damage[y*c->words+word];
        for(int yy=y+1;yy<bottom;yy++) bits|=c->damage[yy*c->words+word];
        int first,len;
        while((len=next_run(&bits,&first))) {
            int x=word*512+first*16;
            if(x>=W) break;
            len=smaller(len,W-x);
            if(rotate) rotate565(dst,stride,back,W,H,y,bottom,x,x+len);
            else copy565(dst+y*stride+x,back+y*W+x,len);
        }
    }
}

static void present_scroll(struct scroll_layer *c,struct list_layout l,uint16_t *dst,int stride,int rotate)
{
    present_dirty(c,l.top,l.end,dst,stride,rotate);
    if(c->footer_dirty) {
        if(rotate) rotate565(dst,stride,back,W,H,l.foot,H,W/3,W);
        else for(int y=l.foot;y<H;y++) copy565(dst+y*stride+W/3,back+y*W+W/3,W-W/3);
    }
}
