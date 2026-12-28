/* vb.c: a vblank at 60 Hz whose service routine stores to the interrupt words, alone and beside a title
 * that kicks off 40 times a frame: how long its stores take, how many get through, what the frames do. vb XBE [SECONDS] */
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
static int cmp(const void*a,const void*b){double x=*(double*)a,y=*(double*)b;return x<y?-1:x>y;}
static volatile uint32_t *put,*get,*fl;
static void until(uint64_t t){ while(xbox_HostNowNs()<t) cpu_pause(); }
static void kickoff(uint32_t p){ *fl|=0x10000u; while(*fl&0x10000u) cpu_pause(); *put=p; }
static volatile LONG on; static int nv; static double vs[4000], va[4000], vf[4000];
static DWORD WINAPI vblank(LPVOID u)
{
    volatile uint32_t*pc=xbox_Nv2aRegPtr(0x600100),*pm=xbox_Nv2aRegPtr(0x100),*en=xbox_Nv2aRegPtr(0x140);
    uint64_t e=xbox_HostNowNs(); (void)u;
    while(on){
        uint64_t a=xbox_HostNowNs(),b;
        InterlockedOr((volatile LONG*)pc,1); InterlockedOr((volatile LONG*)pm,1<<24);    /* raised */
        *en=0; *pc=1; *en=1;                                                             /* the service routine */
        b=xbox_HostNowNs();
        while((*pc|*pm)&&xbox_HostNowNs()-b<100000000ull) cpu_pause();
        if(nv<4000){ vs[nv]=(b-a)/1e3; va[nv++]=(xbox_HostNowNs()-b)/1e3; }
        e+=16666667; a=xbox_HostNowNs();
        if(e>a) Sleep((DWORD)((e-a)/1000000)); else e=a;
    }
    return 0;
}
int main(int argc,char**argv)
{
    FILE*f=fopen(argv[1],"rb"); fseek(f,0,2); long n=ftell(f); rewind(f); void*x=malloc(n); if(fread(x,1,n,f)!=(size_t)n) return 2;
    int secs=argc>2?atoi(argv[2]):2; uint32_t p=0x1000;
    if(!xbox_MemoryLayoutInit(x,n)) return 3;
    put=xbox_Nv2aRegPtr(0x800040);get=xbox_Nv2aRegPtr(0x800044);fl=xbox_Nv2aRegPtr(0x100410);
    Sleep(1300); kickoff(p); Sleep(20);
    for(int mode=0;mode<3;mode++){
        HANDLE h; double c; uint64_t t,e; int nf=0;
        nv=0; on=1; h=CreateThread(NULL,0,vblank,NULL,0,NULL); c=cpu_other(); e=t=xbox_HostNowNs();
        if(mode==0) Sleep(secs*1000);
        else for(int fr=0;fr<60*secs&&xbox_HostNowNs()-t<(uint64_t)secs*2000000000ull;fr++){
            for(int k=0;k<40;k++){ until(e+k*50000ull); kickoff(p+=16); }
            while(*get!=p) cpu_pause();
            vf[nf++]=(xbox_HostNowNs()-e)/1e6; e+=16666667;
            if(mode==1) until(e); else while(xbox_HostNowNs()<e){ uint64_t b=xbox_HostNowNs(); kickoff(p); until(b+130000<e?b+130000:e); }
        }
        c=cpu_other()-c; t=xbox_HostNowNs()-t; on=0; WaitForSingleObject(h,2000); CloseHandle(h);
        qsort(vs,nv,sizeof*vs,cmp);qsort(va,nv,sizeof*va,cmp);qsort(vf,nf,sizeof*vf,cmp);
        printf("%-22s %5.1f vblanks/s, its stores median %7.1f p99 %8.1f max %8.1f us, answered %6.1f p99 %8.1f us, others' CPU %5.1f %%",
            mode==0?"vblank alone:":mode==1?"and 40 kicks a frame:":"and 7,000 empty ones:",nv/(t/1e9),vs[nv/2],vs[nv*99/100],vs[nv-1],va[nv/2],va[nv*99/100],100*c/(t/1e9));
        if(nf) printf(", frame work %.2f p99 %.2f max %.2f ms (%d frames)",vf[nf/2],vf[nf*99/100],vf[nf-1],nf);
        printf("\n"); fflush(stdout);
    }
    xbox_MemoryLayoutShutdown();
    return 0;
}
