/* wk.c: a title that waits for the GPU to catch up and submits again a moment later, with segments that take the GPU a while to walk (RECOMP_PB_SCAN=1). */
#include "kernel.h"
#include "xbox_memory_layout.h"
#include "platform/host_time.h"
#include <stdio.h>
#include <stdlib.h>
#include "cc.h"
typedef void (*recomp_func_t)(void);
recomp_func_t recomp_lookup(uint32_t va){(void)va;return NULL;}
recomp_func_t recomp_lookup_manual(uint32_t va){(void)va;return NULL;}
static int cmp(const void*a,const void*b){double x=*(double*)a,y=*(double*)b;return x<y?-1:x>y;}
static void until(uint64_t t){ while(xbox_HostNowNs()<t) cpu_pause(); }
int main(int argc,char**argv)
{
    FILE*f=fopen(argv[1],"rb"); fseek(f,0,2); long n=ftell(f); rewind(f); void*x=malloc(n); if(fread(x,1,n,f)!=(size_t)n) return 2;
    if(!xbox_MemoryLayoutInit(x,n)) return 3;
    volatile uint32_t*put=xbox_Nv2aRegPtr(0x800040),*get=xbox_Nv2aRegPtr(0x800044),*fl=xbox_Nv2aRegPtr(0x100410);
    static const int kb[]={64,512,2048}, wait_us[]={10,40};
    static double v[4000],w[4000];
    Sleep(1300);
    for(int i=0;i<3;i++) for(int j=0;j<2;j++){
        uint32_t p=0x01000000; enum{M=600};
        *put=p; Sleep(5);
        double c=cpu_other(); uint64_t t=xbox_HostNowNs();
        for(int k=0;k<M;k++){
            uint64_t t0;
            until(xbox_HostNowNs()+wait_us[j]*1000ull);        /* records the next segment */
            p+= kb[i]?kb[i]*1024:16; if(p>0x03000000) p=0x01000000+16;
            t0=xbox_HostNowNs();
            *fl|=0x10000; while(*fl&0x10000) cpu_pause();
            *put=p; v[k]=(xbox_HostNowNs()-t0)/1e3;
            while(*get!=p) cpu_pause();
            w[k]=(xbox_HostNowNs()-t0)/1e3;
        }
        double s=(xbox_HostNowNs()-t)/1e9; c=cpu_other()-c;
        qsort(v,M,sizeof*v,cmp); qsort(w,M,sizeof*w,cmp);
        printf("segment %3d KB, next one %2d us after the last is done: kick median %6.2f p99 %7.2f us, done after median %7.2f us, %6.0f loops/s, GPU thread %5.1f %%\n",kb[i],wait_us[j],v[M/2],v[M*99/100],w[M/2],M/s,100*c/s);
    }
    fflush(stdout); xbox_MemoryLayoutShutdown(); (void)argc; return 0;
}
