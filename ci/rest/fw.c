/* fw.c: what the GPU thread costs while a title waits for a flip and keeps
 * kicking off, and what that does to a frame. fw XBE [SECONDS] */
#ifdef __linux__
#define _GNU_SOURCE
#endif
#include "kernel.h"
#include "xbox_memory_layout.h"
#include "platform/host_time.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "cc.h"
typedef void (*recomp_func_t)(void);
recomp_func_t recomp_lookup(uint32_t va);
recomp_func_t recomp_lookup(uint32_t va){(void)va;return NULL;}
recomp_func_t recomp_lookup_manual(uint32_t va);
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
static volatile uint32_t *put,*get,*fl;
static void until(uint64_t t){ while(xbox_HostNowNs()<t) cpu_pause(); }
/* D3D's KickOff: the flush, its answer, then DMA_PUT, moved or not. */
static void kickoff(uint32_t p)
{
    *fl|=0x10000u;
    while(*fl&0x10000u) cpu_pause();
    *put=p;
}
#define N 400000
static double ve[N], vk[4000], vg[4000], vf[4000];
int main(int argc,char**argv)
{
    FILE*f=fopen(argv[1],"rb"); fseek(f,0,2); long n=ftell(f); rewind(f); void*x=malloc(n); if(fread(x,1,n,f)!=(size_t)n) return 2;
    int secs=argc>2?atoi(argv[2]):1;
    int gaps[16]={-1,900,435,130,20,0}, ng=6;   /* us between two empty kickoffs; -1: none */
    if(argc>3) for(ng=0;ng+3<argc&&ng<16;ng++) gaps[ng]=atoi(argv[ng+3]);
    uint32_t p=0x1000;
    if(!xbox_MemoryLayoutInit(x,n)) return 3;
    put=xbox_Nv2aRegPtr(0x800040);get=xbox_Nv2aRegPtr(0x800044);fl=xbox_Nv2aRegPtr(0x100410);
    Sleep(1300); kickoff(p); Sleep(20);
    printf("60 frames a second, 40 kickoffs in the first 2 ms, then a wait for the flip\n");
    for(int g=0;g<ng;g++){
        int frames=60*secs, ne=0; long long all=0; double c=cpu_other(); uint64_t t=xbox_HostNowNs(),e=t;
        for(int fr=0;fr<frames;fr++){
            uint64_t a=xbox_HostNowNs();
            kickoff(p+=16); vk[fr]=(xbox_HostNowNs()-a)/1e3;            /* the title's time in the frame's first kickoff */
            while(*get!=p) cpu_pause();
            vg[fr]=(xbox_HostNowNs()-a)/1e3;                              /* until the GPU has taken it */
            for(int k=1;k<40;k++){ until(e+k*50000ull); kickoff(p+=16); }
            while(*get!=p) cpu_pause();
            vf[fr]=(xbox_HostNowNs()-e)/1e6;                              /* the frame's work, from its vblank */
            e+=16666667;
            if(gaps[g]<0) until(e);
            else while(xbox_HostNowNs()<e){
                uint64_t b=xbox_HostNowNs();
                kickoff(p); if(ne<N) ve[ne++]=(xbox_HostNowNs()-b)/1e3; all++;
                until(b+gaps[g]*1000ull<e?b+gaps[g]*1000ull:e);
            }
        }
        double w=(xbox_HostNowNs()-t)/1e9,cc=cpu_other()-c;
        qsort(ve,ne,sizeof*ve,cmp);qsort(vk,frames,sizeof*vk,cmp);qsort(vg,frames,sizeof*vg,cmp);qsort(vf,frames,sizeof*vf,cmp);
        printf("%4d us apart, %7.0f/s: GPU thread %5.1f %%",gaps[g],all/w,100*cc/w);
        if(ne) printf(" | empty kickoff median %6.2f p99 %7.2f us",ve[ne/2],ve[(long long)ne*99/100]); else printf(" | %41s","");
        printf(" | first kickoff %6.1f p99 %6.1f us, taken after %6.1f p99 %6.1f us | frame work %.2f p99 %.2f ms\n",vk[frames/2],vk[frames*99/100],vg[frames/2],vg[frames*99/100],vf[frames/2],vf[frames*99/100]);
        fflush(stdout);
    }
    xbox_MemoryLayoutShutdown();
    return 0;
}
