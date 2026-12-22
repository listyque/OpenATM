#include "menu-icons.h"
enum { LIST, DETAILS, SYSTEM, CONTROLS, SETTINGS, LAUNCH_ERROR };

static struct list_layout page_layout(void)
{
    struct list_layout l=list_layout(menu_count);
    l.end=l.foot-l.pad;
    return l;
}

static void icon_mask(int id,int size,int x,int y,float scale,uint16_t color,int top,int end)
{
    int extent=(int)(size*scale+.5f);
    if(id>=0 && id<(int)(sizeof(icons)/sizeof(icons[0])))
        draw_mask(icons[id],80,80,x,y,extent,extent,color,top,end);
}

static void icon(int id,int x,int y,float scale,uint16_t color,int top,int end)
{
    icon_mask(id,20,x,y,scale,color,top,end);
}

static int info_value(int row,char *buf,size_t sz)
{
    char tmp[80]; struct utsname u;
    int gpu, f, swap; struct statvfs sd;
    switch(row) {
    case 0: snprintf(buf,sz,"%s / %s",device_name,board_soc); break;
    case 1: if(uname(&u)==0) snprintf(buf,sz,"Linux %.45s / %.12s",u.release,u.machine); break;
    case 2: read_line("/sys/devices/system/cpu/online",tmp,sizeof(tmp)); snprintf(buf,sz,"%s   %s",menu_text("Online CPUs"),tmp); break;
    case 3: f=read_int_file(CPUF "scaling_cur_freq",-1);
        if(f>0) snprintf(buf,sz,"CPU   %d MHz",f/1000); else snprintf(buf,sz,"CPU clock unavailable"); break;
    case 4: read_line(CPUF "scaling_governor",tmp,sizeof(tmp)); snprintf(buf,sz,"%s   %s",menu_text("Governor"),tmp); break;
    case 5: snprintf(buf,sz,"%s   %d MiB",menu_text("RAM profile"),board_ram_mb); break;
    case 6: snprintf(buf,sz,"Linux   %d MiB / ~%d MiB %s",total_ram_mb(),free_ram_mb(),menu_text("available")); break;
    case 7: swap=read_int_file("/sys/block/zram0/disksize",0);
        snprintf(buf,sz,"zram   %d MiB",swap/1048576); break;
    case 8: read_line("/sys/class/graphics/fb0/name",tmp,sizeof(tmp));
        snprintf(buf,sz,"%s   %dx%d / RGB565 / %s",menu_text("Display"),lcd.width,lcd.height,tmp); break;
    case 9: gpu=gpu_mhz(); if(gpu>0) snprintf(buf,sz,"SGX540   %d MHz",gpu);
        else snprintf(buf,sz,"GPU clock unavailable"); break;
    case 10: read_line(BAT "status",tmp,sizeof(tmp));
        f=read_int_file(BAT "voltage_now",-1);
        if(f>0) snprintf(buf,sz,"%s   %s   %.2f V   %s",menu_text("Battery"),battery_label,f/1000000.,menu_text(tmp));
        else snprintf(buf,sz,"%s   %s   %s",menu_text("Battery"),battery_label,menu_text(tmp));
        break;
    case 11: {
        FILE *m=fopen("/proc/mounts","r"); int mounted=0;
        if(m) { char line[256]; while(fgets(line,sizeof(line),m)) if(strstr(line," /mnt/microsd ")) mounted=1; fclose(m); }
        if(mounted && !statvfs("/mnt/microsd",&sd))
            snprintf(buf,sz,"MicroSD   %llu MiB %s",(unsigned long long)sd.f_bavail*sd.f_frsize/1048576,menu_text("free"));
        else snprintf(buf,sz,"MicroSD   mount unavailable");
        break;
    }
    case 12: snprintf(buf,sz,"%s   %d %s",menu_text("Uptime"),read_int_file("/proc/uptime",0)/60,menu_text("min")); break;
    default: return 0;
    }
    return 1;
}

static void wrapped(const char *msg,int x,int y,int width,float scale,int top,int end)
{
    msg=menu_text(msg);
    while(*msg && y<end) {
        const char *line_end=msg,*space=NULL;
        int pixels=0;
        while(*line_end) {
            const char *next=line_end;
            unsigned ch=next_menu_char(&next);
            pixels+=glyph_advance(menu_face(scale,0),ch,scale);
            if(line_end>msg && (pixels>width || next-msg>=160)) break;
            if(ch==' ') space=line_end;
            line_end=next;
        }
        if(*line_end && space && space>msg) line_end=space;
        size_t len=line_end-msg;
        char line[160]; memcpy(line,msg,len); line[len]=0;
        menu_label_raw(x,y,line,menu_ink(),scale,0,top,end);
        msg+=len; while(*msg==' ') msg++;
        y+=19*scale;
    }
}

static void draw_pad(struct list_layout l)
{
    static const struct { short code; const char *name; int x,y; } pads[]={
        {312,"L2",3,1},{412,"L1",18,1},{407,"R1",74,1},{313,"R2",89,1},
        {103,"Up",18,26},{105,"Left",4,45},{106,"Right",30,45},{108,"Down",17,65},
        {308,"Y",78,26},{139,"X",65,45},{352,"B",90,45},{158,"A",78,65},
        {314,"Sel",40,62},{315,"Start",51,62},{114,"-",43,20},{115,"+",53,20},
        {BTN_THUMBL,"L3",43,44},{BTN_THUMBR,"R3",53,44}
    };
    int x=l.pad+5*l.scale, w=W-2*x, h=l.end-l.top-16*l.scale;
    for(unsigned i=0;i<sizeof(pads)/sizeof(pads[0]);i++) {
        int code=pads[i].code,down=0;
        for(int d=0;d<8;d++) down|=held[d][code];
        int left=x+w*pads[i].x/100, y=l.top+h*pads[i].y/100;
        menu_label(left,y,pads[i].name,down?0xffff:tested[code]?RGB(123,249,203):RGB(178,205,225),l.scale,0);
    }
    char axis[80]=""; size_t len=0;
    for(int i=0;i<4;i++) {
        const char *prefix=i==0?"L  ":i==2?"     R  ":" / ";
        len+=snprintf(axis+len,sizeof(axis)-len,"%s",prefix);
        if(axis_seen[i]) len+=snprintf(axis+len,sizeof(axis)-len,"%d",axes[i]);
        else len+=snprintf(axis+len,sizeof(axis)-len,"--");
    }
    menu_label(x,l.end-16*l.scale,axis,RGB(207,227,243),l.scale,0);
}

static int page_rows(struct list_layout l)
{
    int rows=(l.end-l.top)/(22*l.scale); return rows>0?rows:1;
}

static int settings_visible_rows(struct list_layout l)
{
    int help_top=l.end-(int)(58*l.scale);
    int rows=(help_top-l.top-4*l.scale)/(24*l.scale);
    return smaller(rows>0?rows:1,settings_count());
}

static void draw_page(int page,int index,struct list_layout l)
{
    const struct boot_target *t=target_at(index);
    float s=l.scale;
    int x=l.pad+14*s,w=W-2*x;
    if(page==CONTROLS) { draw_pad(l); return; }
    if(page==DETAILS || page==LAUNCH_ERROR) {
        icon(t->code+3,x,l.top,s,menu_ink(),l.top,l.end);
        menu_label_raw(x+26*s,l.top+2*s,target_label(t),menu_ink(),s,0,l.top,l.end);
        wrapped(page==DETAILS?t->description:notice,x,l.top+25*s,w,s,l.top,l.end);
        return;
    }
    int rows=page_rows(l), start=subrow;
    if(page==SETTINGS) {
        int height=24;
        int help_top=l.end-(int)(58*s);
        rows=settings_visible_rows(l);
        start=clamp_coord(subrow-rows+1,settings_count()-rows+1);
        const char *help=settings_group<0 ? setting_groups[subrow].help :
            setting_row(subrow)==RESET_GROUP ? settings[RESET_GROUP].help :
            settings_group==GROUP_BINDINGS ? setting_groups[GROUP_BINDINGS].help :
            setting_help(setting_row(subrow));
        wrapped(help,x,help_top,w,s,help_top,l.end);
        for(int n=0;n<rows;n++) {
            int i=start+n,y=l.top+n*height*s;
            if(i==subrow) draw_focus_lens(x-5*s,y,W-2*x+10*s,(height-1)*s,8*s);
            char value[80];
            const char *name;
            int text_x=x;
            if(settings_group<0) {
                name=setting_groups[i].name;
                snprintf(value,sizeof(value),"%s   >",menu_text(setting_groups[i].summary));
                icon(setting_groups[i].icon,x,y+2*s,s,RGB(206,240,246),l.top,help_top);
                text_x+=26*s;
            } else if(setting_row(i)==RESET_GROUP) {
                name=settings[RESET_GROUP].name;
                setting_value(RESET_GROUP,value,sizeof(value));
            } else if(settings_group==GROUP_BINDINGS) {
                if(!binding_count) {
                    name="Built-in gamepad";
                    snprintf(value,sizeof(value),"Unavailable");
                } else {
                    unsigned key=binding_rows[i];
                    name=binding_name(binding_from[key]);
                    snprintf(value,sizeof(value),"%s%s",binding_name(binding_to[key]),
                             binding_to[key]!=binding_saved[key]?"  *":"");
                }
            } else {
                int row=setting_row(i);
                name=settings[row].name;
                if(row==SYSTEM_INFO) snprintf(value,sizeof(value),">");
                else {
                    long long on_card;
                    if(!card_boot_override(row,&on_card)) setting_value(row,value,sizeof(value));
                    else if(row==BOOT_AUTOSTART)
                        snprintf(value,sizeof(value),"%s",on_card==1 ? "On (5 s)" : "Off");
                    else if(row==BOOT_DEFAULT) {
                        int selected=target_index(on_card);
                        snprintf(value,sizeof(value),"%s",selected>=0 && firmware_target(target_at(selected)->code) ?
                                 target_at(selected)->name : "Automatic");
                    } else setting_value(row,value,sizeof(value));
                }
                if(row==MEMORY && W-x-label_width(value,s)<x+label_width(name,s)+4*s)
                    snprintf(value,sizeof(value),"%d MiB",total_ram_mb());
            }
            menu_label(text_x,y+(height-16)*s/2,name,menu_ink(),s,0);
            int value_x=W-x-label_width(value,s);
            if(value_x>=text_x+label_width(name,s)+5*s)
                menu_label(value_x,y+(height-16)*s/2,value,menu_muted(),s,0);
        }
        if(settings_count()>rows) {
            int track=rows*height*s, thumb=track*rows/settings_count();
            int left=W-l.pad-7*s;
            fill_rect(left,l.top,2*s,track,RGB(64,101,135));
            fill_rect(left,l.top+start*(track-thumb)/(settings_count()-rows),
                      2*s,thumb,RGB(206,240,246));
        }
        return;
    }
    for(int n=0;n<rows;n++) {
        char b[160]=""; int i=start+n,y=l.top+n*22*s;
        if(!info_value(i,b,sizeof(b))) break;
        menu_label(x,y,b,0xffff,s,0);
    }
}
