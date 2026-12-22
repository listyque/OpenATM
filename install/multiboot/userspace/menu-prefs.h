/* Settings take effect immediately. One low-priority child commits them to NAND. */
#define PREF_ROOT "/data/config/"
#define PREF_LOCK "/tmp/openatm-prefs.lock"

struct pref_change {
    char path[80], value[192];
    int remove;
};

static struct pref_change pref_pending[NSET+4], pref_writing[NSET+4];
static size_t pref_pending_count, pref_writing_count;
static pid_t pref_writer;
static int pref_lock=-1;

static int persistent_pref(const char *path)
{
    return !strncmp(path,PREF_ROOT,sizeof(PREF_ROOT)-1);
}

static struct pref_change *find_pref(struct pref_change *changes,size_t count,const char *path)
{
    for(size_t i=0;i<count;i++) if(!strcmp(changes[i].path,path)) return &changes[i];
    return NULL;
}

static void read_line(const char *path,char *out,size_t size)
{
    const struct pref_change *change=find_pref(pref_pending,pref_pending_count,path);
    if(!change) change=find_pref(pref_writing,pref_writing_count,path);
    out[0]=0;
    if(change) {
        if(!change->remove) snprintf(out,size,"%s",change->value);
    } else {
        FILE *f=fopen(path,"r");
        if(f) { (void)fgets(out,size,f); fclose(f); }
    }
    out[strcspn(out,"\r\n")]=0;
}

static int sync_pref_dir(const char *dir)
{
    int fd=open(dir,O_RDONLY|O_DIRECTORY|O_CLOEXEC);
    if(fd<0) return -1;
    int rc=fsync(fd);
    close(fd);
    return rc;
}

static int write_pref(const char *path,const char *value)
{
    if(!value) return unlink(path) && errno!=ENOENT ? -1 : 0;
    char tmp[96];
    if(snprintf(tmp,sizeof(tmp),"%s.XXXXXX",path)>=(int)sizeof(tmp)) return -1;
    int fd=mkstemp(tmp);
    if(fd<0) return -1;
    ssize_t n=write(fd,value,strlen(value));
    int saved=n==(ssize_t)strlen(value) && !fsync(fd);
    int rc=close(fd);
    if(saved && !rc && !rename(tmp,path)) return 0;
    unlink(tmp);
    return -1;
}

static int session_value(const char *path,const char *value)
{
    if(!persistent_pref(path)) return write_pref(path,value) || sync_pref_dir("/tmp") ? -1 : 0;
    struct pref_change *change=find_pref(pref_pending,pref_pending_count,path);
    if(strlen(path)>=sizeof(pref_pending[0].path) || (value && strlen(value)>=sizeof(pref_pending[0].value)) ||
       (!change && pref_pending_count==sizeof(pref_pending)/sizeof(pref_pending[0]))) return -1;
    if(pref_lock<0) {
        int fd=open(PREF_LOCK,O_CREAT|O_CLOEXEC|O_NOFOLLOW|O_WRONLY,0600);
        if(fd<0) return -1;
        if(flock(fd,LOCK_EX|LOCK_NB)) { close(fd); return -1; }
        pref_lock=fd;
    }
    if(!change) change=&pref_pending[pref_pending_count++];
    strcpy(change->path,path);
    change->remove=!value;
    if(value) strcpy(change->value,value);
    return 0;
}

static int prefs_busy(void)
{
    return pref_lock>=0;
}

static int poll_pref_updates(void)
{
    int result=0;
    if(pref_writer>0) {
        int status;
        if(waitpid(pref_writer,&status,WNOHANG)!=pref_writer) return 0;
        result=WIFEXITED(status) && !WEXITSTATUS(status) ? 1 : -1;
        pref_writer=0;
        pref_writing_count=0;
    }
    if(pref_pending_count) {
        pref_writer=fork();
        if(pref_writer==0) {
            (void)nice(8);
            int64_t start=monotonic_ms();
            if(ensure_pref_writable(PREF_ROOT)) _exit(1);
            int64_t mounted=monotonic_ms();
            int failed=0;
            for(size_t i=0;i<pref_pending_count;i++) {
                const struct pref_change *c=&pref_pending[i];
                failed|=write_pref(c->path,c->remove ? NULL : c->value);
            }
            failed|=sync_pref_dir(PREF_ROOT)!=0;
            fprintf(stderr,"settings_write_ms remount=%lld commit=%lld entries=%zu\n",
                    (long long)(mounted-start),(long long)(monotonic_ms()-mounted),pref_pending_count);
            _exit(failed!=0);
        }
        if(pref_writer>0) {
            pref_writing_count=pref_pending_count;
            memcpy(pref_writing,pref_pending,pref_pending_count*sizeof(*pref_pending));
        } else result=-1;
        pref_pending_count=0;
    }
    if(pref_writer<=0 && prefs_busy()) { close(pref_lock); pref_lock=-1; }
    return result;
}
