/* All work is opt-in. The child owns temporary buffers and never writes media. */
static char last_ddr[32]="No record";
static char bench_result[BENCH_SD-BENCH_CPU+1][40];
static pid_t bench_child;
static int bench_pipe, bench_row;
#define BENCH_SECONDS 6.0

static void sample_ddr_receipt(void)
{
    strcpy(last_ddr,"No record");
    ddr_measured=read_int_file("/sys/bus/platform/devices/b0350000.gpu/ddr_mhz",0);
    if(ddr_measured>0) snprintf(last_ddr,sizeof(last_ddr),"%d MHz at boot",ddr_measured);
    FILE *f=fopen("/proc/cmdline","r");
    if(!f) return;
    char token[128];
    while(fscanf(f,"%127s",token)==1) {
        if(ddr_measured>0 && ddr_measured!=360) continue;
        if(!strcmp(token,"openatm.ddr=nand-360")) strcpy(last_ddr,"NAND / 360 MHz");
        if(!strcmp(token,"openatm.ddr=sram-360")) strcpy(last_ddr,"SRAM / 360 MHz");
    }
    fclose(f);
}

static double bench_seconds(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC,&t);
    return t.tv_sec+t.tv_nsec*1e-9;
}

static int bench_storage(int row,char *result,size_t size)
{
    int project_x=!strcmp(device_name,"Project X");
    int physical=project_x && row==BENCH_NAND;
    const char *path=row==BENCH_SD ? "/dev/mmcblk0" : physical ? "/dev/mtd0ro" : "/dev/nbd0";
    if(physical && system("/bin/project-x-services nand-bench")) return -1;
    if(project_x && row==BENCH_SD && access(path,R_OK))
        (void)system("/bin/project-x-services sd");

    int fd=open(path,O_RDONLY|O_CLOEXEC|(physical ? 0 : O_DIRECT));
    struct stat st;
    void *buf=NULL;
    unsigned count=0;
    double elapsed=0;
    if(fd<0) perror(path);
    else if(!fstat(fd,&st) && (physical ? S_ISCHR(st.st_mode) : S_ISBLK(st.st_mode)) &&
            !posix_memalign(&buf,4096,65536)) {
        double start=bench_seconds();
        do {
            ssize_t n=pread(fd,buf,65536,(off_t)(8u<<20)+(count%64)*65536);
            if(n!=65536) {
                if(n<0) perror(path);
                else fprintf(stderr,"%s: short benchmark read (%zd bytes)\n",path,n);
                break;
            }
            count++;
        } while((elapsed=bench_seconds()-start)<BENCH_SECONDS);
    }
    free(buf);
    if(fd>=0) close(fd);
    if(physical && system("/bin/project-x-services nand-stop")) return -1;
    if(elapsed<BENCH_SECONDS) return -1;
    snprintf(result,size,"%.1f MiB/s",count/(16.0*elapsed));
    return 0;
}

static int bench_measure(int row,char *result,size_t size)
{
    double t, elapsed, work;
    const char *unit="MiB/s";
    if(row==BENCH_CPU) {
        volatile uint32_t seed=1;
        unsigned batches=0;
        t=bench_seconds();
        do {
            uint32_t value=seed;
            for(unsigned i=0;i<(1u<<20);i++) {
                value^=value<<13; value^=value>>17; value^=value<<5;
            }
            if(value!=0x81a38387u) return -1;
            batches++;
        } while((elapsed=bench_seconds()-t)<BENCH_SECONDS);
        work=(double)batches*(1u<<20)/1e6; unit="Miter/s";
    } else if(row==BENCH_RAM || row==BENCH_2D) {
        size_t bytes=row==BENCH_RAM ? 8u<<20 : 480*320*2;
        uint16_t *src=malloc(bytes), *dst=malloc(bytes);
        if(!src || !dst) { free(src); free(dst); return -1; }
        for(size_t i=0;i<bytes/2;i++) src[i]=(uint16_t)(i^(i>>16));
        memset(dst,0,bytes);
        __asm__ volatile("" ::: "memory");
        t=bench_seconds();
        unsigned count=0, batch=row==BENCH_RAM ? 4 : 32;
        do {
            for(unsigned i=0;i<batch;i++) {
                if(row==BENCH_RAM) memcpy(dst,src,bytes);
                else rotate565(dst,320,src,480,320,0,320,0,480);
                __asm__ volatile("" ::: "memory");
            }
            count+=batch;
        } while((elapsed=bench_seconds()-t)<BENCH_SECONDS);
        int ok=row==BENCH_RAM ? !memcmp(dst,src,bytes) :
            dst[319]==src[0] && dst[479*320]==src[480*320-1];
        free(src); free(dst);
        if(!ok || elapsed<=0) return -1;
        work=row==BENCH_RAM ? (double)bytes*count/1048576. : 480.*320*count/1e6;
        snprintf(result,size,"%.1f %s",work/elapsed,row==BENCH_RAM?unit:"Mpix/s");
        return 0;
    } else if(row==BENCH_GPU) {
        /* The helper requires GL_RENDERER to identify a physical SGX540. */
        char probe[512];
        ssize_t n=readlink("/proc/self/exe",probe,sizeof(probe)-1);
        if(n<=0 || (size_t)n>=sizeof(probe)-1) return -1;
        probe[n]=0;
        char *leaf=strrchr(probe,'/');
        if(!leaf || sizeof(probe)-(size_t)(leaf-probe)<sizeof("/openatm-sgx-bench")) return -1;
        strcpy(leaf,"/openatm-sgx-bench");
        const char *helper="/bin/openatm-sgx-bench";
        if(access(helper,X_OK)) helper="/tmp/openatm-sgx-bench";
        if(access(helper,X_OK)) helper=probe;
        if(access(helper,X_OK)) return -1;
        const char *runner="/opt/openatm/sgx/sgx-run";
        if(access(runner,X_OK)) runner="/mnt/microsd/ports/openatm-runtime/sgx-run";
        int ends[2];
        if(pipe2(ends,O_CLOEXEC)) return -1;
        pid_t parent=getpid(), gpu=fork();
        if(gpu==0) {
            if(prctl(PR_SET_PDEATHSIG,SIGTERM) || getppid()!=parent || dup2(ends[1],1)<0) _exit(1);
            close(ends[0]); close(ends[1]);
            execl("/bin/sh","sh","-c",
                  "if [ ! -d /sys/module/pvrsrvkm_sgx540_130 ]; then "
                  "trap '\"$0\" --stop >/dev/null 2>&1 || :' EXIT; fi; "
                  "\"$0\" \"$1\" --benchmark",
                  runner,helper,(char*)NULL);
            _exit(1);
        }
        close(ends[1]);
        if(gpu<0) { close(ends[0]); return -1; }
        FILE *f=fdopen(ends[0],"r");
        char line[128]; double ms=0;
        if(f) {
            while(fgets(line,sizeof(line),f)) {
                double value;
                if(sscanf(line,"SGX_DRAW_MS=%lf",&value)==1) ms=value;
            }
            fclose(f);
        } else close(ends[0]);
        int status;
        if(waitpid(gpu,&status,0)!=gpu || !WIFEXITED(status) || WEXITSTATUS(status) || !(ms>0)) return -1;
        snprintf(result,size,"%.2f ms/draw",ms);
        return 0;
    } else if(row==BENCH_NAND || row==BENCH_SD) return bench_storage(row,result,size);
    else return -1;
    if(elapsed<=0) return -1;
    snprintf(result,size,"%.1f %s",work/elapsed,unit);
    return 0;
}

static void start_bench(int row)
{
    if(bench_child) return;
    char *result=bench_result[row-BENCH_CPU];
    int ends[2];
    if(pipe2(ends,O_CLOEXEC)) { strcpy(result,"Unavailable"); return; }
    pid_t child=fork();
    if(child==0) {
        close(ends[0]);
        alarm(20);
        char text[40]="Unavailable";
        if(!bench_measure(row,text,sizeof(text)) && write(ends[1],text,strlen(text))>0)
            _exit(0);
        _exit(1);
    }
    close(ends[1]);
    if(child<0) { close(ends[0]); strcpy(result,"Unavailable"); return; }
    bench_pipe=ends[0]; bench_row=row; bench_child=child;
    strcpy(result,"Running...");
}

static int bench_poll(void)
{
    if(bench_child) {
        int status;
        if(waitpid(bench_child,&status,WNOHANG)==bench_child) {
            char *r=bench_result[bench_row-BENCH_CPU];
            ssize_t n=read(bench_pipe,r,sizeof(bench_result[0])-1);
            int success=n>0 && WIFEXITED(status) && !WEXITSTATUS(status);
            if(success) r[n]=0;
            else strcpy(r,"Unavailable");
            printf("benchmark=%d result=%s\n",bench_row,r);
            fflush(stdout);
            close(bench_pipe); bench_child=0;
            if(success) return bench_row;
        }
    }
    return -1;
}

static const char *bench_value(int row)
{
    const char *r=bench_result[row-BENCH_CPU];
    return *r ? r : "A  Run";
}
