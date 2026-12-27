/* gr.c: what the idle GPU thread costs, and how long a store waits for it. */
#ifdef __linux__
#define _GNU_SOURCE
#include <sched.h>
#include <dirent.h>
#include <unistd.h>
#include <sys/syscall.h>
#endif
#include "kernel.h"
#include "xbox_memory_layout.h"
#include "platform/host_time.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "cc.h"
typedef void (*recomp_func_t)(void);
recomp_func_t recomp_lookup(uint32_t va){(void)va;return NULL;}
recomp_func_t recomp_lookup_manual(uint32_t va){(void)va;return NULL;}
static double cpu_other(void)   /* seconds of CPU used by every thread but this one */
{
#ifdef _WIN32
    FILETIME c,e,k,u,k2,u2; ULARGE_INTEGER a,b,d,f;
    GetProcessTimes(GetCurrentProcess(),&c,&e,&k,&u); GetThreadTimes(GetCurrentThread(),&c,&e,&k2,&u2);
    a.LowPart=k.dwLowDateTime;a.HighPart=k.dwHighDateTime;b.LowPart=u.dwLowDateTime;b.HighPart=u.dwHighDateTime;
    d.LowPart=k2.dwLowDateTime;d.HighPart=k2.dwHighDateTime;f.LowPart=u2.dwLowDateTime;f.HighPart=u2.dwHighDateTime;
    return (double)(a.QuadPart+b.QuadPart-d.QuadPart-f.QuadPart)/1e7;
#else
    struct timespec p,t; clock_gettime(CLOCK_PROCESS_CPUTIME_ID,&p); clock_gettime(CLOCK_THREAD_CPUTIME_ID,&t);
    return (p.tv_sec-t.tv_sec)+(p.tv_nsec-t.tv_nsec)/1e9;
#endif
}
static int cmp(const void*a,const void*b){double x=*(double*)a,y=*(double*)b;return x<y?-1:x>y;}
static void until(uint64_t t){ while(xbox_HostNowNs()<t) { cpu_pause(); } }
static volatile uint32_t *get;
static double taken;
/* As D3D does it: the flush, its answer, DMA_PUT. The title's time in it; `taken` is when the GPU has it. */
static double kick(volatile uint32_t*put,volatile uint32_t*fl)
{
    uint64_t t0=xbox_HostNowNs(),t1; uint32_t p=*put?*put+16:0x1000;
    *fl|=0x10000;
    while(*fl&0x10000) cpu_pause();
    *put=p; t1=xbox_HostNowNs();
    while(*get!=p) cpu_pause();
    taken=(xbox_HostNowNs()-t0)/1e3;
    return (t1-t0)/1e3;
}
#ifdef __linux__
static void pin(void)   /* PIN=1: this thread on CPU 0, every other thread on 1 to 3 */
{
    DIR*d=opendir("/proc/self/task"); struct dirent*e; cpu_set_t a,b; int me=(int)syscall(SYS_gettid);
    CPU_ZERO(&a);CPU_SET(0,&a);CPU_ZERO(&b);CPU_SET(1,&b);CPU_SET(2,&b);CPU_SET(3,&b);
    while((e=readdir(d))) if(e->d_name[0]!='.'){int t=atoi(e->d_name); sched_setaffinity(t,sizeof a,t==me?&a:&b);}
    closedir(d);
}
#endif
static volatile LONG vbl_on;
static DWORD WINAPI vbl_thread(LPVOID u)   /* the interrupt words as a vblank raises them, and the handler's acknowledgement */
{
    volatile LONG*pc=(volatile LONG*)xbox_Nv2aRegPtr(0x600100),*pm=(volatile LONG*)xbox_Nv2aRegPtr(0x100),*en=(volatile LONG*)xbox_Nv2aRegPtr(0x140);
    (void)u; while(vbl_on){ InterlockedOr(pc,1); InterlockedOr(pm,1<<24); *en=0; *pc=1; *en=1; Sleep(16);} return 0;
}
int main(int argc,char**argv)
{
    FILE*f=fopen(argv[1],"rb"); fseek(f,0,2); long n=ftell(f); rewind(f); void*x=malloc(n); if(fread(x,1,n,f)!=(size_t)n) return 2;
    if(!xbox_MemoryLayoutInit(x,n)) return 3;
    volatile uint32_t*put=xbox_Nv2aRegPtr(0x800040),*fl=xbox_Nv2aRegPtr(0x100410);
    get=xbox_Nv2aRegPtr(0x800044);
    static double v[4000],w2[4000];
    static const int gaps[]={0,100,500,2000,5000,16000};
#ifdef __linux__
    if(getenv("PIN")) pin();
#endif
    Sleep(1300);
    kick(put,fl); Sleep(20);
    { double c=cpu_other(); uint64_t t=xbox_HostNowNs(); Sleep(1000); printf("idle: %.1f %% of a core\n",100*(cpu_other()-c)/((xbox_HostNowNs()-t)/1e9)); }
    for(unsigned g=0;g<sizeof gaps/sizeof*gaps;g++){
        int m=gaps[g]>=5000?100:gaps[g]>=900?300:1000; double sum=0,c=cpu_other(); uint64_t t=xbox_HostNowNs();
        for(int i=0;i<m;i++){ until(xbox_HostNowNs()+gaps[g]*1000ull); v[i]=kick(put,fl); w2[i]=taken; sum+=v[i]; }
        double w=(xbox_HostNowNs()-t)/1e9,cc=cpu_other()-c;
        qsort(v,m,sizeof*v,cmp); qsort(w2,m,sizeof*w2,cmp);
        printf("kick after %5d us: title median %7.2f p99 %8.2f max %8.2f us, GPU has it after %7.2f p99 %8.2f us   GPU thread %5.1f %%\n",gaps[g],v[m/2],v[m*99/100],v[m-1],w2[m/2],w2[m*99/100],100*cc/w);
    }
    { HANDLE h; vbl_on=1; h=CreateThread(NULL,0,vbl_thread,NULL,0,NULL); double c=cpu_other(); uint64_t t=xbox_HostNowNs(); Sleep(1000);
      printf("idle with a vblank: %.1f %% of a core\n",100*(cpu_other()-c)/((xbox_HostNowNs()-t)/1e9)); vbl_on=0; WaitForSingleObject(h,1000); CloseHandle(h); }
    /* 60 frames a second: 80 kicks 100 us apart, then quiet to the next frame */
    { double c=cpu_other(),s=0; uint64_t t=xbox_HostNowNs(),e=t; for(int fr=0;fr<60;fr++){ for(int k=0;k<80;k++){ until(e+k*100000ull); s+=kick(put,fl);} e+=16666667; until(e);} 
      printf("60 frames, 80 kicks each: GPU thread %.1f %% of a core, kicks took %.3f ms a frame\n",100*(cpu_other()-c)/((xbox_HostNowNs()-t)/1e9),s/60/1e3); }
    fflush(stdout);
    xbox_MemoryLayoutShutdown();
    (void)argc; return 0;
}
