/* Project X Kit, 480 logical lines. Shared with the rotated and external outputs. */
static float rail_phase;
static int rail_direction;
static int64_t rail_time;
static float kit_scale(void) { return H/480.f; }
static int px(float x) { return (int)(x*kit_scale()+.5f); }
static int kit_width(void) { return (int)(W/kit_scale()+.5f); }
static const struct openatm_style *kit_style(void) { return openatm_style(&menu_palette); }
static int kit_ru(void) { return strcmp(menu_text("Settings"),"Settings")!=0; }
static uint16_t selected_ink(void) { return color565(menu_palette.action_ink); }
static void kit_box(float x,float y,float w,float h,float r,uint32_t color)
{
    struct openatm_glass_surface s=menu_glass(back);
    s.scale=kit_scale();
    openatm_glass_shape(s,x,y,w,h,r,color,color,255);
}

static void kit_panel(int x,int y,int w,int h,int radius,int focus)
{
    struct openatm_glass_surface s=menu_glass(back);
    s.scale=kit_scale();
    openatm_kit_panel(s,x,y,w,h,radius,focus);
    if(focus && w>60) kit_box(x+6,y+(h-24)/2,5,24,2,kit_style()->key);
}

static void kit_type(int x,int y,int width,const char *label,int size,uint16_t ink,int align,int role)
{
    if(width<4 || !label) return;
    const char *text=menu_text(label);
    int title=role==FACE_TITLE;
    float scale=kit_scale()*size/(title?25:14);
    int span=home_text_width(text,scale,role);
    for(int i=0;span>px(width) && i<24;i++) {
        scale*=.94f;
        span=home_text_width(text,scale,role);
    }
    int left=px(x)-(align==1?span:align==2?span/2:0);
    menu_label_raw(left,px(y)-roundf((title?16:8)*scale),text,ink,scale,role,0,H);
}

static void kit_text(int x,int y,int width,const char *label,int size,uint16_t ink,int align)
{
    kit_type(x,y,width,label,size,ink,align,size>=28 ? FACE_TITLE : FACE_REGULAR);
}

static void kit_header(const char *title,int multiboot)
{
    int width=kit_width();
    kit_box(21,14,40,40,12,menu_palette.accent);
    for(int i=0;i<3;i++) draw_mask(logo_faces[i],80,80,px(25),px(18),px(32),px(32),selected_ink(),0,H);
    kit_text(74,34,width-283,title,32,menu_ink(),0);
    if(multiboot && width>=700) kit_text(244,34,170,"MultiBoot",20,menu_muted(),0);
    if(width>=700) {
        char percent[20];
        if(battery_level>=0) snprintf(percent,sizeof(percent),"%d%%",battery_level);
        else strcpy(percent,"--");
        kit_text(width-152,34,90,percent,19,menu_muted(),1);
    }
    kit_box(width-141,26,30,16,4,menu_palette.ink);
    kit_box(width-139,28,26,12,2,kit_style()->bg[2]);
    if(battery_level>0) kit_box(width-137,30,22*battery_level/100.f,8,2,menu_palette.ink);
    kit_box(width-109,31,3,6,1,menu_palette.ink);
    /* Match the 22px medium atlas exactly on the 480-line LCD. */
    kit_type(width-21,34,83,clock_label,22,menu_ink(),1,FACE_MEDIUM);
}

static void kit_key(int i,int n,const char *key,const char *caption)
{
    int step=(kit_width()-28)/n,x=18+i*step,w=strlen(key)>1?56:31;
    kit_box(x,436,w,30,15,!strcmp(key,"A")?kit_style()->key:OPENATM_HINT_KEY);
    kit_type(x+w/2,451,w-3,key,18,color565(OPENATM_HINT_INK),2, FACE_MEDIUM);
    kit_text(x+w+8,451,step-w-13,caption,19,color565(OPENATM_HINT_CAPTION),0);
}

static void kit_footer(int page,int position)
{
    int ru=kit_ru();
    kit_box(0,421,kit_width(),59,0,kit_style()->bar);
    if(page==LIST) {
        char count[32];
        snprintf(count,sizeof(count),"%d / %d",position+1,menu_count);
        kit_key(0,3,"X",ru?"Сведения":"Info");
        kit_key(1,3,"↑↓",count);
        kit_key(2,3,"A",target_at(position)->code<0?(ru?"Открыть":"Open"):(ru?"Запустить":"Start"));
    } else if(page==SETTINGS && notice[0]) {
        kit_text(18,451,kit_width()-190,notice,19,color565(OPENATM_HINT_CAPTION),0);
        kit_key(3,4,"B",ru?"Назад":"Back");
    } else if(page==SETTINGS && (settings_group<0 || rail_phase<.5f)) {
        kit_key(0,3,"A",ru?"Открыть":"Open");
        kit_key(1,3,"B",ru?"Назад":"Back");
        kit_key(2,3,"↑↓",ru?"Выбор":"Select");
    } else if(page==SETTINGS && settings_group==GROUP_BINDINGS) {
        kit_key(0,3,"A",ru?"Сохранить":"Save");
        kit_key(1,3,"X",ru?"Сброс":"Reset");
        kit_key(2,3,"B",ru?"Назад":"Back");
    } else {
        if(page==SYSTEM) kit_key(0,2,"↑↓",ru?"Прокрутка":"Scroll");
        if(page==CONTROLS) {
            kit_box(18,438,134,26,10,OPENATM_HINT_KEY);
            kit_type(85,451,125,"Select + Start",17,color565(OPENATM_HINT_INK),2,FACE_MEDIUM);
            kit_text(161,451,149,ru?"Сброс":"Reset",18,color565(OPENATM_HINT_CAPTION),0);
            kit_key(1,2,"B",ru?"Удерживать для выхода":"Hold to go back");
            return;
        }
        if(page==SETTINGS) {
            int row=setting_row(subrow);
            if(row==RESET_GROUP) kit_key(0,2,"A",ru?"Сброс":"Reset");
            else if(settings_group==GROUP_BENCHMARKS) kit_key(0,2,"A",ru?"Запустить":"Run");
            else if(row==SYSTEM_INFO || row==LCD_TEST || row==LCD_ADVANCED)
                kit_key(0,2,"A",ru?"Открыть":"Open");
            else kit_key(0,2,"↔",ru?"Изменить":"Change");
        }
        kit_key(1,2,"B",ru?"Назад":"Back");
    }
}

static int kit_first(int n,int pos,int visible)
{
    return n<=visible?0:clamp_coord(pos-visible+2,n-visible+1);
}

static void kit_scrollbar(int x,int h,int count,int first,int visible)
{
    if(count<=visible) return;
    int track=h-24,size=track*visible/count;
    kit_box(x-8,84+first*(track-size)/(count-visible),4,size,2,menu_palette.accent);
}

static void kit_category(int group,int edge,float phase)
{
    int first=kit_first(SETTINGS_GROUPS,group,5);
    int narrow=kit_width()<700;
    kit_panel(19,72,edge-19,336,22,0);
    for(int n=0;n<5 && n+first<SETTINGS_GROUPS;n++) {
        int i=n+first,y=82+n*63,selected=i==group;
        if(selected) kit_panel(28,y+2,edge-40,59,14,1);
        uint16_t c=selected?selected_ink():menu_ink();
        if(!narrow || phase>.2f)
            icon_mask(setting_groups[i].icon,25,px(47-phase*5),px(y+19),kit_scale(),c,0,H);
        if(phase<.385f) {
            int x=narrow?46:85;
            int opacity=(int)(32*(1-phase/.385f));
            uint16_t color=mix565(color565(selected?menu_palette.accent:menu_palette.tile),c,opacity);
            kit_clip_left=px(23); kit_clip_right=px(edge-7);
            kit_type(x-phase*85,y+32,kit_width()*.508f-x-42,setting_groups[i].name,22,color,0, selected ? FACE_MEDIUM : FACE_REGULAR);
            if(selected) kit_text(edge-27,y+32,19,">",23,color,1);
            kit_clip_right=0;
        }
    }
    if(phase<.38f) kit_scrollbar(edge,336,SETTINGS_GROUPS,first,5);
}

static void kit_preview(int group,int x,int width)
{
    char value[96]="";
    const char *name=setting_groups[group].name;
    int id=setting_groups[group].rows[0];
    if(group==GROUP_SYSTEM) id=MEMORY;
    if(group==GROUP_CONTROLS || group==GROUP_BINDINGS) snprintf(value,sizeof(value),"%s",menu_text("Built-in gamepad"));
    else if(group==GROUP_BENCHMARKS) snprintf(value,sizeof(value),"%d %s",setting_groups[group].count,kit_ru()?"тестов":"tests");
    else setting_value(id,value,sizeof(value));
    if(group==GROUP_DISPLAY) name=settings[LCD_LIGHT].name;
    int right=x+width-23;
    x+=23; width-=46;
    kit_text(x,108,width,"Current settings",20,menu_muted(),0);
    kit_text(x,164,width,name,23,menu_ink(),0);
    kit_text(x,217,width,value,34,menu_ink(),0);
    if(group==GROUP_DISPLAY) {
        int pct=clamp_coord(atoi(value),101);
        kit_box(x,252,width,11,6,openatm_color_mix(menu_palette.tile,menu_palette.muted,68));
        kit_box(x,252,width*pct/100.f,11,6,menu_palette.accent);
        kit_text(x,313,66,"HDMI",21,menu_ink(),0);
        int connected=read_int_file("/sys/class/graphics/fb1/device/connected",0)==1;
        kit_text(right,313,width-75,connected?"Connected":"Not connected",19,menu_muted(),1);
        kit_text(x,372,89,"Theme",21,menu_ink(),0);
        kit_text(right,372,width-89,menu_palette.name,22,menu_ink(),1);
    }
}

static void kit_editor(int x,int edge)
{
    int count=settings_count(),first=kit_first(count,subrow,5);
    int w=edge-x;
    for(int n=0;n<5 && n+first<count;n++) {
        int i=n+first,y=82+n*48,chosen=i==subrow;
        if(chosen) kit_panel(x+9,y+2,w-21,44,14,1);
        char value[96]="";
        const char *name;
        int row=setting_row(i);
        if(row<0) {
            name="Built-in gamepad";
            if(binding_count) {
                unsigned k=binding_rows[i];
                name=binding_name(binding_from[k]);
                snprintf(value,sizeof(value),"%s%s",binding_name(binding_to[k]),binding_to[k]!=binding_saved[k]?" *":"");
            } else strcpy(value,"Unavailable");
        } else {
            name=settings[row].name;
            long long card;
            if(row==SYSTEM_INFO) strcpy(value,">");
            else if(!card_boot_override(row,&card)) setting_value(row,value,sizeof(value));
            else if(row==BOOT_AUTOSTART) strcpy(value,card==1?"On (5 s)":"Off");
            else if(row==BOOT_DEFAULT) {
                int k=target_index(card);
                snprintf(value,sizeof(value),"%s",k>=0 && firmware_target(target_at(k)->code)?target_at(k)->name:"Automatic");
            }
        }
        int final_width=kit_width()-124;
        int val=smaller(final_width*39/100,10+label_width(value,kit_scale()*1.5f)/kit_scale());
        kit_type(131,y+24,final_width-val-68,name,22,chosen?selected_ink():menu_ink(),0, chosen ? FACE_MEDIUM : FACE_REGULAR);
        kit_type(edge-29,y+24,val,value,21,chosen?selected_ink():menu_muted(),1, chosen ? FACE_MEDIUM : FACE_REGULAR);
    }
    kit_scrollbar(edge,260,count,first,5);
    int row=setting_row(subrow);
    const char *help=row==RESET_GROUP?settings[RESET_GROUP].help:
        settings_group==GROUP_BINDINGS?setting_groups[GROUP_BINDINGS].help:setting_help(row);
    kit_box(x+24,330,w-52,1,0,openatm_color_mix(menu_palette.tile,menu_palette.muted,85));
    wrapped(help,px(129),px(345),px(kit_width()-182),kit_scale()*19/14,px(342),px(401));
}

static void kit_settings(void)
{
    int group=settings_group<0?subrow:settings_group;
    float p=rail_phase*rail_phase*(3-2*rail_phase);
    int w=kit_width(),edge=roundf(.508f*w*(1-p)+90*p),x=edge+14;
    kit_header(p<.5f?"Settings":setting_groups[group].name,0);
    kit_category(group==GROUP_LCD_ADVANCED?GROUP_DISPLAY:group,edge,p);
    kit_panel(x,72,w-20-x,336,22,0);
    // Keep text measured at the endpoint width. Only the clip moves.
    kit_clip_left=px(x+6); kit_clip_right=px(w-25);
    if(p<.45f) {
        kit_alpha=roundf(32*(1-p/.45f));
        kit_preview(group,x,w-34-roundf(w*.508f));
    } else if(p>.46f && settings_group>=0) {
        kit_alpha=roundf(32*(p-.46f)/.54f);
        kit_editor(x,w-20);
    }
    kit_clip_right=0; kit_alpha=32;
    kit_footer(SETTINGS,0);
}

static void kit_info(void)
{
    int w=kit_width();
    kit_header(settings[SYSTEM_INFO].name,0);
    kit_panel(19,72,w-39,336,22,0);
    for(int n=0;n<8;n++) {
        char value[176]="";
        if(!info_value(subrow+n,value,sizeof(value))) break;
        char *sep=strstr(value,"   ");
        if(sep) {
            *sep=0;
            kit_text(46,102+n*39,(w-100)*.41f,value,21,menu_ink(),0);
            kit_text(w-49,102+n*39,(w-100)*.58f,sep+3,20,menu_muted(),1);
        } else kit_text(46,102+n*39,w-100,value,21,menu_ink(),0);
    }
    kit_scrollbar(w-20,336,13,subrow,8);
    kit_footer(SYSTEM,0);
}

/* The controller is drawn in logical coordinates, including on HDMI. */
static int kit_held(int code)
{
    for(int i=0;i<8;i++) if(held[i][code]) return 1;
    return 0;
}
static void kit_pad_key(int x,int y,int w,int h,int code,const char *label)
{
    int live=kit_held(code);
    int seen=tested[code];
    uint32_t base=openatm_color_mix(menu_palette.tile,menu_palette.ink,11);
    uint32_t tint=openatm_color_mix(base,menu_palette.accent,seen?94:0);
    kit_box(x-w/2,y-h/2,w,h,h/2,live?menu_palette.accent:tint);
    kit_type(x,y,w-5,label,h>=34?19:16,live?selected_ink():menu_ink(),2,FACE_MEDIUM);
}
static void kit_gamepad(void)
{
    int mid=kit_width()/2, span=smaller(mid-92,196);
    uint32_t shell=openatm_color_mix(menu_palette.tile,menu_palette.accent,52);
    uint32_t well=openatm_color_mix(menu_palette.tile,menu_palette.ink,44);
    kit_box(mid-span-84,141,span*2+168,145,72,shell);
    for(int side=-1;side<=1;side+=2) {
        int x=mid+span*side;
        kit_box(x-83,152,166,184,81,shell);
        for(int i=0;i<6;i++) {
            int grip=x+side*(4+i*5);
            kit_box(grip-64+i*3,223+i*9,128-i*6,105-i*3,49-i*2,shell);
        }
        kit_box(x-64,150,128,128,64,openatm_color_mix(shell,menu_palette.tile,110));
        kit_pad_key(x-37*side,117,66,29,side<0?KEY_PREVIOUS:KEY_NEXT,side<0?"L1":"R1");
        kit_pad_key(x+37*side,117,66,29,side<0?BTN_TL2:BTN_TR2,side<0?"L2":"R2");
        int a=side<0?0:2,c=side<0?BTN_THUMBL:BTN_THUMBR;
        int dx=axis_seen[a]?axis_percent(axes[a],pad_min[a],pad_max[a]):0;
        int dy=axis_seen[a+1]?axis_percent(axes[a+1],pad_min[a+1],pad_max[a+1]):0;
        int sx=mid+side*(span-83),sy=298;
        kit_box(sx-44,sy-44,88,88,44,well);
        kit_box(sx-40,sy-40,80,80,40,menu_palette.tile);
        kit_pad_key(sx+dx*16/100,sy+dy*16/100,46,46,c,side<0?"L3":"R3");
        char values[48];
        snprintf(values,sizeof values,"%s    X %+d    Y %+d",side<0?"L":"R",dx,dy);
        kit_type(mid+side*span/2,379,span-8,values,17,menu_muted(),2,FACE_MEDIUM);
    }
    int x=mid-span,y=214;
    kit_pad_key(x,y-38,36,36,KEY_UP,"↑");
    kit_pad_key(x,y+38,36,36,KEY_DOWN,"↓");
    kit_pad_key(x-38,y,36,36,KEY_LEFT,"←");
    kit_pad_key(x+38,y,36,36,KEY_RIGHT,"→");
    x=mid+span;
    kit_pad_key(x,y-39,37,37,BTN_Y,"Y");
    kit_pad_key(x,y+39,37,37,OPENATM_BUTTON_A,"A");
    kit_pad_key(x-39,y,37,37,KEY_MENU,"X");
    kit_pad_key(x+39,y,37,37,OPENATM_BUTTON_B,"B");
    kit_pad_key(mid-27,179,42,27,KEY_VOLUMEDOWN,"-");
    kit_pad_key(mid+27,179,42,27,KEY_VOLUMEUP,"+");
    kit_pad_key(mid-44,222,77,30,BTN_SELECT,"Select");
    kit_pad_key(mid+44,222,77,30,BTN_START,"Start");
}
