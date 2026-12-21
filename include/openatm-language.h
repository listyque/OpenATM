#ifndef OPENATM_LANGUAGE_H
#define OPENATM_LANGUAGE_H

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct openatm_message {
    char *source, *text;
};

struct openatm_language {
    struct openatm_message messages[384];
    size_t count;
};

static const char *openatm_sd_root(void)
{
    const char *root=getenv("OPENATM_SD_ROOT");
    return root && *root ? root : "/mnt/microsd";
}

static int openatm_message_compare(const void *a, const void *b)
{
    const struct openatm_message *left=a, *right=b;
    return strcmp(left->source,right->source);
}

/* Call again if the SD card has not been mounted yet. The catalog belongs to the UI process. */
static int openatm_language_load(struct openatm_language *language, const char *component)
{
    const char *root=openatm_sd_root();
    char path[512], code[16];
    if(snprintf(path,sizeof(path),"%s/openatm/config/language.conf",root)>=(int)sizeof(path)) return 0;
    FILE *file=fopen(path,"r");
    if(!file) return 0;
    int configured=fgets(code,sizeof(code),file)!=NULL;
    fclose(file);
    if(!configured) return 1;
    char *locale=code;
    if(!strncmp(locale,"\xef\xbb\xbf",3)) locale+=3;
    locale+=strspn(locale," \t");
    locale[strcspn(locale," \t\r\n")]=0;
    if(strcmp(locale,"en") && strcmp(locale,"ru")) return 1;

    if(snprintf(path,sizeof(path),"%s/openatm/languages/%s/%s.tsv",root,locale,component)>=(int)sizeof(path)) return 1;
    file=fopen(path,"r");
    if(!file) return 1;
    char line[2048];
    while(language->count<sizeof(language->messages)/sizeof(language->messages[0]) &&
          fgets(line,sizeof(line),file)) {
        size_t end=strcspn(line,"\r\n");
        if(!line[end] && end==sizeof(line)-1) {
            int ch;
            while((ch=fgetc(file))!='\n' && ch!=EOF) {}
            continue;
        }
        line[end]=0;
        if(!line[0] || line[0]=='#') continue;
        char *text=strchr(line,'\t');
        if(!text || text==line || !text[1]) continue;
        *text++=0;
        char *source=strdup(line);
        if(!source) break;
        char *translated=strdup(text);
        if(!translated) { free(source); break; }
        language->messages[language->count++]=(struct openatm_message){source,translated};
    }
    fclose(file);
    qsort(language->messages,language->count,sizeof(language->messages[0]),openatm_message_compare);
    return 1;
}

static const char *openatm_message(const struct openatm_language *language, const char *source)
{
    if(!source || !*source) return source;
    const struct openatm_message key={.source=(char *)source};
    const struct openatm_message *found=bsearch(&key,language->messages,language->count,
        sizeof(language->messages[0]),openatm_message_compare);
    return found ? found->text : source;
}

#endif
