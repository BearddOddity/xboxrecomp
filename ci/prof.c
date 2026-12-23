/* prof.c: where a running program spends its time.
 *     prof PID SECONDS
 * 200 times a second it stops each thread for a moment and notes which function it is in. Changes nothing in the program. */
#include <windows.h>
#include <tlhelp32.h>
#include <dbghelp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define MAXT 128
typedef struct { char name[100]; unsigned all, by[MAXT]; } Fn;
static HANDLE th[MAXT]; static DWORD id[MAXT]; static double cpu0[MAXT]; static int nt;
static Fn *fn; static int nf;
static double cpu(HANDLE h) { FILETIME c, e, k, u; ULARGE_INTEGER a, b; if (!GetThreadTimes(h, &c, &e, &k, &u)) return 0; a.LowPart = k.dwLowDateTime; a.HighPart = k.dwHighDateTime; b.LowPart = u.dwLowDateTime; b.HighPart = u.dwHighDateTime; return (double)(a.QuadPart + b.QuadPart) / 1e7; }
static double now(void) { LARGE_INTEGER f, c; QueryPerformanceFrequency(&f); QueryPerformanceCounter(&c); return (double)c.QuadPart / (double)f.QuadPart; }
static int sort_t;
static int by_count(const void *a, const void *b) { const Fn *x = a, *y = b; unsigned m = sort_t < 0 ? x->all : x->by[sort_t], n = sort_t < 0 ? y->all : y->by[sort_t]; return m < n ? 1 : m > n ? -1 : 0; }
static int waiting(const char *n) { return strstr(n, "NtWait") || strstr(n, "NtDelay") || strstr(n, "ZwWait") || strstr(n, "ZwDelay") || strstr(n, "NtUserMsgWait") || strstr(n, "NtUserGetMessage") || strstr(n, "NtRemoveIo") || strstr(n, "NtAlertThread") || strstr(n, "WaitForAlert"); }
int main(int argc, char **argv)
{
    DWORD pid = argc > 1 ? (DWORD)atoi(argv[1]) : 0; double secs = argc > 2 ? atof(argv[2]) : 20, t0, dt; HANDLE p, snap; THREADENTRY32 te; int i, k, rounds = 0;
    struct { DWORD64 at; int t; } *s; size_t ns = 0, cap = 4000000;
    p = OpenProcess(PROCESS_QUERY_INFORMATION | PROCESS_VM_READ, FALSE, pid);
    if (!p) { printf("no process %lu (error %lu)\n", pid, GetLastError()); return 1; }
    snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0); te.dwSize = sizeof te;
    for (i = Thread32First(snap, &te); i; i = Thread32Next(snap, &te)) if (te.th32OwnerProcessID == pid && nt < MAXT) { HANDLE h = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, te.th32ThreadID); if (h) { id[nt] = te.th32ThreadID; cpu0[nt] = cpu(h); th[nt++] = h; } }
    s = malloc(cap * sizeof *s); fn = calloc(20000, sizeof *fn); if (!s || !fn) return 2;
    timeBeginPeriod(1); SetPriorityClass(GetCurrentProcess(), HIGH_PRIORITY_CLASS); t0 = now();
    while (now() - t0 < secs) {
        for (i = 0; i < nt && ns < cap; i++) { CONTEXT c; c.ContextFlags = CONTEXT_CONTROL; if (SuspendThread(th[i]) == (DWORD)-1) continue; if (GetThreadContext(th[i], &c)) { s[ns].at = c.Rip; s[ns++].t = i; } ResumeThread(th[i]); }
        rounds++; Sleep(4);
    }
    dt = now() - t0;
    SymSetOptions(SYMOPT_UNDNAME | SYMOPT_DEFERRED_LOADS);
    if (!SymInitialize(p, NULL, TRUE)) printf("no symbols (error %lu)\n", GetLastError());
    { static DWORD64 last_at[4096]; static int last_f[4096]; memset(last_f, -1, sizeof last_f);
      size_t j; for (j = 0; j < ns; j++) {
        unsigned h = (unsigned)(s[j].at * 2654435761u >> 12) & 4095; int f = last_at[h] == s[j].at ? last_f[h] : -1;
        if (f < 0) { union { SYMBOL_INFO i; char b[sizeof(SYMBOL_INFO) + 256]; } y; DWORD64 d; IMAGEHLP_MODULE64 mo; char n[400]; memset(&y, 0, sizeof y); y.i.SizeOfStruct = sizeof(SYMBOL_INFO); y.i.MaxNameLen = 255; memset(&mo, 0, sizeof mo); mo.SizeOfStruct = sizeof mo;
            if (!SymGetModuleInfo64(p, s[j].at, &mo)) strcpy(mo.ModuleName, "?");
            if (SymFromAddr(p, s[j].at, &d, &y.i)) snprintf(n, sizeof n, "%s!%s", mo.ModuleName, y.i.Name); else snprintf(n, sizeof n, "%s!?", mo.ModuleName);
            n[99] = 0; for (f = 0; f < nf && strcmp(fn[f].name, n); f++) ; if (f == nf) { if (nf == 20000) continue; strcpy(fn[nf++].name, n); }
            last_at[h] = s[j].at; last_f[h] = f; }
        fn[f].by[s[j].t]++; fn[f].all++; } }
    printf("%d rounds in %.1f s, %d threads\n", rounds, dt, nt);
    { double all = 0; for (i = 0; i < nt; i++) all += cpu(th[i]) - cpu0[i]; printf("the whole program: %.2f cores\n", all / dt); }
    { unsigned busy = 0; for (k = 0; k < nf; k++) if (!waiting(fn[k].name)) busy += fn[k].all; sort_t = -1; qsort(fn, nf, sizeof *fn, by_count); printf("\nall threads together, waits left out:\n"); for (i = k = 0; k < nf && i < 45; k++) if (!waiting(fn[k].name)) { printf("  %5.1f %%  %s\n", 100.0 * fn[k].all / (busy ? busy : 1), fn[k].name); i++; } }
    for (i = 0; i < nt; i++) { double c = 100 * (cpu(th[i]) - cpu0[i]) / dt; unsigned n = 0; if (c < 1) continue; for (k = 0; k < nf; k++) n += fn[k].by[i]; sort_t = i; qsort(fn, nf, sizeof *fn, by_count); printf("\nthread %lu: %.0f %% of a core\n", id[i], c); for (k = 0; k < 14 && k < nf && fn[k].by[i] * 200 > n; k++) printf("  %5.1f %%  %s\n", 100.0 * fn[k].by[i] / (n ? n : 1), fn[k].name); }
    return 0;
}
