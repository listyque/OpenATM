static const struct { unsigned code; const char *name; } binding_names[]={
    {KEY_UP,"Up"},{KEY_DOWN,"Down"},{KEY_LEFT,"Left"},{KEY_RIGHT,"Right"},
    {OPENATM_BUTTON_A,"A"},{OPENATM_BUTTON_B,"B"},{KEY_MENU,"X"},{BTN_Y,"Y"},
    {BTN_SELECT,"Select"},{BTN_START,"Start"},{KEY_PREVIOUS,"L1"},{KEY_NEXT,"R1"},
    {BTN_TL2,"L2"},{BTN_TR2,"R2"},{BTN_THUMBL,"L3"},{BTN_THUMBR,"R3"},
};
#define BINDING_COUNT (sizeof(binding_names)/sizeof(binding_names[0]))
#define BINDING_FILE "/data/config/button-bindings"

static char bindings_sysfs[80];
static unsigned binding_count, binding_rows[BINDING_COUNT];
static unsigned binding_from[BINDING_COUNT], binding_to[BINDING_COUNT];
static unsigned binding_saved[BINDING_COUNT];

static const char *binding_name(unsigned code)
{
    for(unsigned i=0;i<BINDING_COUNT;i++)
        if(binding_names[i].code==code) return binding_names[i].name;
    return "";
}

static void read_bindings(void)
{
    binding_count=0;
    bindings_sysfs[0]=0;
    for(int event=0;event<8;event++) {
        char path[sizeof(bindings_sysfs)];
        snprintf(path,sizeof(path),"/sys/class/input/event%d/device/openatm_bindings",event);
        FILE *f=fopen(path,"r");
        if(!f) continue;
        unsigned count=0, from, to;
        int rc;
        while((rc=fscanf(f,"%u:%u",&from,&to))==2 && count<BINDING_COUNT &&
              *binding_name(from) && *binding_name(to)) {
            binding_from[count]=from;
            binding_to[count++]=to;
        }
        fclose(f);
        if(rc!=EOF || !count) continue;
        for(unsigned i=0;i<BINDING_COUNT;i++)
            for(unsigned j=0;j<count;j++)
                if(binding_names[i].code==binding_from[j]) binding_rows[binding_count++]=j;
        memcpy(binding_saved,binding_to,count*sizeof(binding_to[0]));
        strcpy(bindings_sysfs,path);
        return;
    }
}

static void load_bindings(void)
{
    if(!getenv("OPENATM_USERDATA")) return;
    read_bindings();
    if(!binding_count) return;
    char value[192];
    read_line(BINDING_FILE,value,sizeof(value));
    if(value[0] && write_value(bindings_sysfs,value))
        fprintf(stderr,"Ignoring invalid saved button bindings\n");
}

static void step_binding(unsigned row,int direction)
{
    unsigned source=binding_rows[row];
    for(unsigned i=0;i<binding_count;i++) {
        if(binding_from[binding_rows[i]]!=binding_to[source]) continue;
        unsigned target=binding_from[binding_rows[(i+binding_count+direction)%binding_count]];
        for(unsigned j=0;j<binding_count;j++) {
            if(binding_to[j]!=target) continue;
            binding_to[j]=binding_to[source];
            binding_to[source]=target;
            return;
        }
    }
}

static void binding_text(char value[192],const unsigned *map)
{
    size_t len=0;
    for(unsigned i=0;i<binding_count;i++)
        len+=snprintf(value+len,192-len,"%s%u:%u",i?" ":"",binding_from[i],map[i]);
    strcpy(value+len,"\n");
}

static const char *save_bindings(void)
{
    char value[192], previous[192];
    binding_text(value,binding_to);
    if(write_value(bindings_sysfs,value)) return "Could not apply bindings";
    if(session_value(BINDING_FILE,value)) {
        binding_text(previous,binding_saved);
        if(write_value(bindings_sysfs,previous)) return "Could not save or restore bindings";
        return "Could not save bindings";
    }
    memcpy(binding_saved,binding_to,binding_count*sizeof(binding_to[0]));
    return "Saving bindings...";
}
