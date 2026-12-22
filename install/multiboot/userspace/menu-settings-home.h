#include "../include/openatm-appearance.h"

struct settings_home_layout { float scale; int x, y; };

static int home_px(float scale, int value)
{
    return (int)(scale*value+.5f);
}

static struct openatm_glass_surface home_surface(void)
{
    const struct openatm_palette *palette=menu_palette.id[0]?&menu_palette:&openatm_default_palettes[0];
    return openatm_glass_view(back,W,H,palette);
}

static void home_box(struct settings_home_layout l,int x,int y,int w,int h,int radius,uint16_t color)
{
    uint32_t rgb=((color>>11)*255/31)<<16 | (((color>>5)&63)*255/63)<<8 | ((color&31)*255/31);
    (void)l;
    openatm_glass_shape(home_surface(),x,y,w,h,radius,rgb,rgb,255);
}

static int home_text_width(const char *text,float scale,int bold)
{
    const struct face *face=menu_face(scale,bold);
    int width=0;
    while(*text) width+=glyph_advance(face,next_menu_char(&text),scale);
    return width;
}

static void home_text(struct settings_home_layout l,int x,int y,int available,
                      const char *label,float size,int bold,uint16_t ink,int align_right)
{
    const char *text=menu_text(label);
    float scale=l.scale*size;
    int limit=home_px(l.scale,available), width=home_text_width(text,scale,bold);
    while(width>limit) {
        scale*=.94f;
        width=home_text_width(text,scale,bold);
    }
    menu_label_raw(l.x+home_px(l.scale,x)-(align_right?width:0),l.y+home_px(l.scale,y),
                   text,ink,scale,bold,0,H);
}

static void home_icon(struct settings_home_layout l,int id,int x,int y,int size,uint16_t color)
{
    icon_mask(id,size,l.x+home_px(l.scale,x),l.y+home_px(l.scale,y),l.scale,color,0,H);
}

#define home_white (menu_palette.id[0]?menu_ink():RGB(250,246,255))
#define home_dim (menu_palette.id[0]?menu_muted():RGB(203,197,220))
#define home_accent (menu_palette.id[0]?color565(menu_palette.accent):RGB(218,198,251))
#define home_rule (menu_palette.id[0]?color565(openatm_color_mix(menu_palette.bg,menu_palette.muted,76)):RGB(57,61,83))
#define home_tile (menu_palette.id[0]?color565(menu_palette.tile):RGB(41,35,63))

static void home_glass(struct settings_home_layout l,int x,int y,int w,int h,int radius,int focus)
{
    (void)l;
    openatm_glass_panel(home_surface(),x,y,w,h,radius,focus);
}

static void home_preview_row(struct settings_home_layout l,int y,const char *label,const char *value,int bold)
{
    home_text(l,414,y,180,label,.89f,1,home_white,0);
    home_text(l,748,y,153,value,bold?.89f:1.15f,bold,bold?home_accent:home_dim,1);
}

static void home_preview(struct settings_home_layout l,int group)
{
    const struct openatm_glass_surface s=home_surface();
    int x=fmaxf(0,floorf(s.x+390*s.scale-1)),y=fmaxf(0,floorf(s.y+105*s.scale-1));
    int w=fminf(s.width,ceilf(s.x+772*s.scale+1))-x;
    int h=fminf(s.height,ceilf(s.y+401*s.scale+1))-y;
    struct menu_surface *output=canvas;
    if(!output->settings_preview || output->settings_preview_theme!=menu_theme_key() ||
       output->settings_preview_width!=w || output->settings_preview_height!=h) {
        home_glass(l,390,105,382,296,19,0);
        uint16_t *next=realloc(output->settings_preview,(size_t)w*h*sizeof(*next));
        if(next) {
            output->settings_preview=next;
            output->settings_preview_theme=menu_theme_key();
            output->settings_preview_width=w;
            output->settings_preview_height=h;
            for(int j=0;j<h;j++) copy565(next+j*w,back+(y+j)*W+x,w);
        }
    } else for(int j=0;j<h;j++) copy565(back+(y+j)*W+x,output->settings_preview+j*w,w);
    home_box(l,414,130,14,3,1,home_accent);
    home_text(l,438,121,310,"Current settings",.68f,1,home_dim,0);
    home_box(l,414,153,334,1,0,home_rule);

    char value[80];
    if(group==GROUP_DISPLAY) {
        int brightness;
        setting_value(LCD_LIGHT,value,sizeof(value));
        if(sscanf(value,"%d",&brightness)==1) {
            int position=clamp_coord(brightness,101);
            home_box(l,414,204,334,7,3,home_rule);
            home_box(l,414,204,334*position/100,7,3,home_accent);
            home_box(l,414+320*position/100,200,14,14,7,home_accent);
        }
        home_preview_row(l,166,"LCD brightness",value,1);
        int connected=read_int_file("/sys/class/graphics/fb1/device/connected",0)==1;
        home_box(l,414,240,334,1,0,home_rule);
        home_preview_row(l,263,"HDMI",connected?"Connected":"Not connected",0);
        home_box(l,414,309,334,1,0,home_rule);
        const char *name=menu_palette.id[0]?menu_palette.name:themes[theme];
        home_preview_row(l,333,"Theme",name,1);
        const uint16_t swatches[]={RGB(131,194,249),RGB(178,149,239),RGB(118,217,193)};
        int title_width=home_text_width(menu_text(name),l.scale*.89f,1);
        int dot=748-smaller(153,(int)(title_width/l.scale))-28;
        home_box(l,dot,338,17,17,8,menu_palette.id[0]?home_accent:swatches[theme]);
        return;
    }

    static const int rows[][3]={
        [GROUP_PERFORMANCE]={CPU_MAX,GPU_CLOCK,DDR_CLOCK},
        [GROUP_TIME]={-1,TIME_ZONE,TIME_FORMAT},
        [GROUP_BENCHMARKS]={BENCH_CPU,BENCH_RAM,BENCH_SD},
        [GROUP_SYSTEM]={-1,MEMORY,SWAP},
    };
    if(group>GROUP_SYSTEM) {
        wrapped(setting_groups[group].help,l.x+home_px(l.scale,414),l.y+home_px(l.scale,173),
                home_px(l.scale,334),l.scale*1.18f,l.y+home_px(l.scale,169),l.y+home_px(l.scale,377));
        return;
    }
    for(int i=0;i<3;i++) {
        int row=rows[group][i], y=181+76*i;
        if(i) home_box(l,414,y-18,334,1,0,home_rule);
        if(row>=0) {
            setting_value(row,value,sizeof(value));
            home_preview_row(l,y,settings[row].name,value,0);
        } else if(group==GROUP_TIME) home_preview_row(l,y,"Local time",clock_label,1);
        else home_preview_row(l,y,"Device",device_name,1);
    }
}

static struct settings_home_layout home_layout(void)
{
    float scale=fminf(W/800.f,H/480.f);
    return (struct settings_home_layout){scale,(W-home_px(scale,800))/2,(H-home_px(scale,480))/2};
}

static void draw_home_header(struct settings_home_layout l,const char *title)
{
    float scale=l.scale;
    home_box(l,28,25,47,47,13,home_tile);
    const uint16_t logo[]={home_white,home_dim,home_accent};
    int side=home_px(scale,35);
    for(int face=0;face<3;face++)
        draw_mask(logo_faces[face],80,80,l.x+home_px(scale,35),l.y+home_px(scale,32),side,side,logo[face],0,H);
    home_text(l,89,27,440,title,1.4f,1,home_white,0);
    int time_width=home_text_width(clock_label,scale*.86f,1), time_x=772;
    int pill_end=time_x-(int)(time_width/scale)-14;
    int battery_width=home_text_width(battery_label,scale*.98f,0);
    int pill_start=pill_end-(int)(battery_width/scale)-51;
    home_icon(l,13,pill_start+9,37,23,home_accent);
    if(battery_level>0) home_box(l,pill_start+13,45,11*battery_level/100,5,1,home_accent);
    home_text(l,pill_end-12,38,120,battery_label,.98f,0,home_white,1);
    home_text(l,time_x,35,142,clock_label,.86f,1,home_white,1);
    home_box(l,28,89,744,1,0,home_rule);
    home_box(l,28,417,744,1,0,home_rule);
}

static void draw_settings_home(void)
{
    struct settings_home_layout l=home_layout();
    float scale=l.scale;
    draw_home_header(l,"Settings");
    int first=clamp_coord(subrow-4,SETTINGS_GROUPS-4);
    for(int i=0;i<5;i++) {
        int group=first+i, y=104+i*60, selected=group==subrow;
        if(selected) {
            home_glass(l,28,y,340,59,14,1);
            home_box(l,28,y+15,4,29,2,home_accent);
            for(int step=0;step<6;step++) {
                home_box(l,340+step,y+23+step,2,2,1,home_accent);
                home_box(l,340+step,y+34-step,2,2,1,home_accent);
            }
        }
        home_icon(l,setting_groups[group].icon,49,y+14,29,selected?home_accent:home_dim);
        home_text(l,97,y+(selected?13:15),237,setting_groups[group].name,
                  selected?.99f:1.36f,selected,selected?home_white:home_dim,0);
    }
    if(SETTINGS_GROUPS>5) {
        home_box(l,374,112,2,282,1,home_rule);
        home_box(l,374,112+(282-156)*first/(SETTINGS_GROUPS-5),2,156,1,home_accent);
    }
    home_preview(l,subrow);
    home_box(l,28,432,30,30,8,home_accent);
    home_text(l,36,434,18,"A",.75f,1,menu_palette.id[0]?color565(menu_palette.action_ink):RGB(45,28,68),0);
    home_text(l,67,436,103,"Open",1.12f,0,home_dim,0);
    home_box(l,176,432,30,30,8,home_tile);
    home_text(l,184,434,18,"B",.75f,1,home_white,0);
    home_text(l,215,436,110,"Back",1.12f,0,home_dim,0);
    home_text(l,771,436,125,"Select item",1.12f,0,home_dim,1);
    int cue=771-(int)(home_text_width(menu_text("Select item"),scale*1.12f,0)/scale)-17;
    home_box(l,cue-5,445,13,3,1,home_dim);
    home_box(l,cue,440,3,13,1,home_dim);
    if(notice[0]) home_text(l,320,436,305,notice,.94f,0,home_dim,0);
}

#undef home_white
#undef home_dim
#undef home_accent
#undef home_rule
#undef home_tile
