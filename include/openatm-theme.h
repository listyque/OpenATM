#ifndef OPENATM_THEME_H
#define OPENATM_THEME_H

#include "openatm-language.h"
#include <stdint.h>
#include <unistd.h>

#define OPENATM_THEME_FILE "openatm/config/theme.conf"
#define OPENATM_PALETTE_FILE "openatm/config/palettes.tsv"

struct openatm_palette {
    char id[56], name[40];
    uint32_t bg,ink,muted,accent,tile,focus,action_ink;
};

enum { OPENATM_PALETTE_FAMILIES=6, OPENATM_PALETTE_COUNT=2*OPENATM_PALETTE_FAMILIES };
static const struct openatm_palette openatm_default_palettes[OPENATM_PALETTE_COUNT]={
    {"glacier-dark","Glacier",0x282723,0xc7cecd,0xa8b6ba,0x83dbff,0x343a3b,0xfff2d6,0x32424a},
    {"jade-dark","Jade",0x282723,0xc7cecd,0xa8b6ba,0x65f3c2,0x343a3b,0xfff2d6,0x32424a},
    {"apricot-dark","Apricot",0x282723,0xc7cecd,0xa8b6ba,0xffbd80,0x343a3b,0xfff2d6,0x32424a},
    {"guava-dark","Guava",0x282723,0xc7cecd,0xa8b6ba,0xff9bbe,0x343a3b,0xfff2d6,0x32424a},
    {"yuzu-dark","Yuzu",0x282723,0xc7cecd,0xa8b6ba,0xe2f475,0x343a3b,0xfff2d6,0x32424a},
    {"titanium-dark","Titanium",0x282723,0xc7cecd,0xa8b6ba,0xd5e4e8,0x343a3b,0xfff2d6,0x32424a},
    {"glacier-light","Glacier",0xfff6dc,0x3d4d57,0x53636c,0x104f89,0xfffcf5,0x172c36,0xe1e9ed},
    {"jade-light","Jade",0xfff1c9,0x3d4d57,0x53636c,0x00544b,0xfffcf5,0x172c36,0xe1e9ed},
    {"apricot-light","Apricot",0xfff3cd,0x3d4d57,0x53636c,0x903510,0xfffcf5,0x172c36,0xe1e9ed},
    {"guava-light","Guava",0xfff0da,0x3d4d57,0x53636c,0x8e2048,0xfffcf5,0x172c36,0xe1e9ed},
    {"yuzu-light","Yuzu",0xfff5c1,0x3d4d57,0x53636c,0x495300,0xfffcf5,0x172c36,0xe1e9ed},
    {"titanium-light","Titanium",0xfff1d9,0x3d4d57,0x53636c,0x2c4355,0xfffcf5,0x172c36,0xe1e9ed},
};

static inline int openatm_palette_is_light(const struct openatm_palette *p)
{
    unsigned bg=p->bg;
    return 3*(bg>>16)+6*((bg>>8)&255)+(bg&255)>1450;
}

static inline int openatm_palette_index(const char *id)
{
    for(unsigned i=0;i<OPENATM_PALETTE_COUNT;i++)
        if(!strcmp(id,openatm_default_palettes[i].id)) return i;
    return -1;
}

// The hint bar stays dark in both modes. Keep the key and its caption
// independent of the page's foreground, including during palette previews.
enum { OPENATM_HINT_CAPTION=0xc4cfd3, OPENATM_HINT_KEY=0xd4dedf, OPENATM_HINT_INK=0x30414d };

// Project X Kit 1.0. Translucent panel, glass and edge use RRGGBBAA.
struct openatm_style {
    uint32_t bg[3],wave[3],panel,glass,edge,rim,bar,key;
};
static inline const struct openatm_style *openatm_style(const struct openatm_palette *p)
{
    static const struct openatm_style styles[]={
    {{0x282723,0x20292b,0x12191e},{0x104f89,0x172127,0x104f89},0x343a3bfa,0x1e282af2,0xffffff65,0xffffff,0x283943,0xffa63a},
    {{0x282723,0x20292b,0x12191e},{0x00544b,0x172127,0x00544b},0x343a3bfa,0x1e282af2,0xffffff65,0xffffff,0x283943,0xffa63a},
    {{0x282723,0x20292b,0x12191e},{0x903510,0x172127,0x903510},0x343a3bfa,0x1e282af2,0xffffff65,0xffffff,0x283943,0xffa63a},
    {{0x282723,0x20292b,0x12191e},{0x8e2048,0x172127,0x8e2048},0x343a3bfa,0x1e282af2,0xffffff65,0xffffff,0x283943,0xffa63a},
    {{0x282723,0x20292b,0x12191e},{0x495300,0x172127,0x495300},0x343a3bfa,0x1e282af2,0xffffff65,0xffffff,0x283943,0xffa63a},
    {{0x282723,0x20292b,0x12191e},{0x2c4355,0x172127,0x2c4355},0x343a3bfa,0x1e282af2,0xffffff65,0xffffff,0x283943,0xffa63a},
    {{0xfff6dc,0xfff6dc,0x83cde6},{0x104f89,0x83cde6,0x104f89},0xfffcf5f5,0xfffdf1ce,0xffffffed,0xffffff,0x283943,0xffd45f},
    {{0xfff1c9,0xfff1c9,0x69cfb5},{0x00544b,0x69cfb5,0x00544b},0xfffcf5f5,0xfffdf1ce,0xffffffed,0xffffff,0x283943,0xffd45f},
    {{0xfff3cd,0xfff3cd,0xffae7c},{0x903510,0xffae7c,0x903510},0xfffcf5f5,0xfffdf1ce,0xffffffed,0xffffff,0x283943,0xffd45f},
    {{0xfff0da,0xfff0da,0xf993a8},{0x8e2048,0xf993a8,0x8e2048},0xfffcf5f5,0xfffdf1ce,0xffffffed,0xffffff,0x283943,0xffd45f},
    {{0xfff5c1,0xfff5c1,0xcedd63},{0x495300,0xcedd63,0x495300},0xfffcf5f5,0xfffdf1ce,0xffffffed,0xffffff,0x283943,0xffd45f},
    {{0xfff1d9,0xfff1d9,0xb2bec4},{0x2c4355,0xb2bec4,0x2c4355},0xfffcf5f5,0xfffdf1ce,0xffffffed,0xffffff,0x283943,0xffd45f},
    };
    int index=openatm_palette_index(p->id);
    if(index<0) index=openatm_palette_is_light(p)?7:1;
    return &styles[index];
}

static inline uint32_t openatm_color_mix(uint32_t from,uint32_t to,unsigned alpha)
{
    uint32_t result=0;
    for(unsigned shift=0;shift<24;shift+=8) {
        unsigned a=(from>>shift)&255,b=(to>>shift)&255;
        result|=((a*(255-alpha)+b*alpha+127)/255)<<shift;
    }
    return result;
}

static inline char *openatm_theme_field(char **line,int separator)
{
    char *value=*line;
    if(!value) return NULL;
    char *end=strchr(value,separator);
    if(end) *end++=0;
    *line=end;
    return value;
}

static inline int openatm_palette_parse(char *line,struct openatm_palette *out)
{
    struct openatm_palette p={0};
    line[strcspn(line,"\r\n")]=0;
    char *id=openatm_theme_field(&line,'\t'), *name=openatm_theme_field(&line,'\t');
    if(!name || !*id || !*name || strlen(id)>=sizeof(p.id) || strlen(name)>=sizeof(p.name) ||
       id[strspn(id,"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-:")]) return 0;
    uint32_t *colors[]={&p.bg,&p.ink,&p.muted,&p.accent,&p.tile,&p.focus,&p.action_ink};
    for(unsigned i=0;i<sizeof(colors)/sizeof(colors[0]);i++) {
        char *value=openatm_theme_field(&line,',');
        if(!value || strlen(value)!=7 || value[0]!='#' || strspn(value+1,"0123456789abcdefABCDEF")!=6)
            return 0;
        *colors[i]=strtoul(value+1,NULL,16);
    }
    if(line) return 0;
    strcpy(p.id,id);
    strcpy(p.name,name);
    *out=p;
    return 1;
}

static inline int openatm_palette_print(FILE *file,const struct openatm_palette *p)
{
    return fprintf(file,"%s\t%s\t#%06x,#%06x,#%06x,#%06x,#%06x,#%06x,#%06x\n",
                   p->id,p->name,p->bg,p->ink,p->muted,p->accent,p->tile,p->focus,p->action_ink)>=0;
}

static inline FILE *openatm_theme_open(const char *relative)
{
    char path[512];
    int n=snprintf(path,sizeof(path),"%s/%s",openatm_sd_root(),relative);
    return n>0 && n<(int)sizeof(path) ? fopen(path,"r") : NULL;
}

static inline int openatm_theme_next(FILE *file,struct openatm_palette *p)
{
    char line[256];
    while(fgets(line,sizeof(line),file)) {
        if(!strchr(line,'\n') && !feof(file)) {
            int ch;
            while((ch=fgetc(file))!='\n' && ch!=EOF) {}
            continue;
        }
        if(openatm_palette_parse(line,p)) return 1;
    }
    return 0;
}

static inline int openatm_theme_load(struct openatm_palette *p)
{
    FILE *file=openatm_theme_open(OPENATM_THEME_FILE);
    if(!file) return 0;
    int ok=openatm_theme_next(file,p);
    fclose(file);
    return ok;
}

static inline void openatm_palettes_load(struct openatm_palette palettes[OPENATM_PALETTE_COUNT])
{
    memcpy(palettes,openatm_default_palettes,sizeof(openatm_default_palettes));
    FILE *file=openatm_theme_open(OPENATM_PALETTE_FILE);
    if(!file) return;
    struct openatm_palette row;
    while(openatm_theme_next(file,&row)) {
        int i=openatm_palette_index(row.id);
        if(i>=0) palettes[i]=row;
    }
    fclose(file);
}

static inline unsigned openatm_selected_palette(const char *pending)
{
    struct openatm_palette selected;
    FILE *file=pending ? fopen(pending,"r") : NULL;
    int ok=file && openatm_theme_next(file,&selected);
    if(file) fclose(file);
    if(!ok) ok=openatm_theme_load(&selected);
    if(!ok) return OPENATM_PALETTE_FAMILIES+1; /* Jade light */
    int i=openatm_palette_index(selected.id);
    if(i>=0) return (unsigned)i;
    static const char *legacy[]={"sapphire","sea-glass","pine","rose-quartz","orchid","pearl"};
    static const unsigned closest[]={0,1,1,3,3,OPENATM_PALETTE_COUNT-1};
    for(unsigned n=0;n<sizeof(legacy)/sizeof(*legacy);n++)
        if(!strcmp(selected.id,legacy[n])) return closest[n];
    return 0;
}

static inline int openatm_theme_write(const char *path,const struct openatm_palette *p)
{
    char tmp[560];
    int n=snprintf(tmp,sizeof(tmp),"%s.XXXXXX",path);
    if(n<=0 || n>=(int)sizeof(tmp)) return 0;
    int fd=mkstemp(tmp);
    if(fd<0) return 0;
    FILE *file=fdopen(fd,"w");
    int ok=0;
    if(file) {
        ok=openatm_palette_print(file,p) && !fflush(file) && !fsync(fd);
        ok=!fclose(file) && ok;
    } else close(fd);
    if(ok && !rename(tmp,path)) return 1;
    unlink(tmp);
    return 0;
}

#endif
