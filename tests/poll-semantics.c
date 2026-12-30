// Standalone NT event semantics and ABI checks. No user files or windows.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <stdarg.h>
#include <stdint.h>

typedef LONG (NTAPI *WaitFn)(HANDLE, BYTE, LARGE_INTEGER *);
typedef LONG (NTAPI *NoteFn)(void *);
static WaitFn ntwait;
static NoteFn note;
static LARGE_INTEGER zero;
static LONG apcs, nested_error;
static HANDLE nested;
static int errors;
static unsigned checked;
#ifdef __x86_64__
extern uint64_t poll_preserve(WaitFn entry, HANDLE h, BYTE alertable, LARGE_INTEGER *timeout);
#else
static uint64_t poll_preserve(WaitFn entry,HANDLE h,BYTE alertable,LARGE_INTEGER *timeout) {
    return (DWORD)entry(h,alertable,timeout);
}
#endif
static void logline(const char *fmt,...) {
    char line[280];
    va_list ap;
    va_start(ap,fmt);
    vsnprintf(line,sizeof line,fmt,ap);
    va_end(ap);
    puts(line);
    if (note) {
        WCHAR text[280]; unsigned n=0;
        while (n<280 && line[n]) text[n]=(BYTE)line[n],++n;
        struct { USHORT len,room; WCHAR *p; } msg={(USHORT)(2*n),(USHORT)(2*n),text};
        note(&msg);
    }
}
static void expect(const char *name,uint64_t actual,DWORD expected) {
    ++checked;
    if (actual==(uint64_t)expected) return;
    if (++errors<=6)
        logline("[poll-test] FAIL %s expected=%08lx status=%08lx abi=%04lx",name,
                (unsigned long)expected,(unsigned long)actual,(unsigned long)(actual>>32));
}
#define CHECK(name,expr) expect((name),!!(expr),1)
#define POLL(name,h,alert,ptr,code) expect(name,poll_preserve(ntwait,h,alert,ptr),code)
static VOID CALLBACK callback(ULONG_PTR token) {
    if (token!=0x3456 || poll_preserve(ntwait,nested,FALSE,&zero)!=WAIT_TIMEOUT)
        InterlockedIncrement(&nested_error);
    InterlockedIncrement(&apcs);
}
struct Race {
    HANDLE start, ready;
    LONG successes, failures;
};
static DWORD WINAPI contender(void *ptr) {
    struct Race *race=(struct Race*)ptr;
    if (WaitForSingleObject(race->start,3000)!=WAIT_OBJECT_0) return 1;
    for (unsigned i=0;i<2000;++i) {
        const uint64_t status=poll_preserve(ntwait,race->ready,FALSE,&zero);
        if (status==0) InterlockedIncrement(&race->successes);
        else if (status!=WAIT_TIMEOUT) InterlockedIncrement(&race->failures);
    }
    return 0;
}
static void contention(void) {
    struct Race r={CreateEventW(NULL,TRUE,FALSE,NULL),CreateEventW(NULL,FALSE,TRUE,NULL),0,0};
    HANDLE a=CreateThread(NULL,0,contender,&r,0,NULL);
    HANDLE b=CreateThread(NULL,0,contender,&r,0,NULL);
    if (!r.start || !r.ready || !a || !b || !SetEvent(r.start) ||
        WaitForSingleObject(a,10000)!=WAIT_OBJECT_0 || WaitForSingleObject(b,10000)!=WAIT_OBJECT_0) {
        logline("[poll-test] FAIL worker wait");
        ExitProcess(2);
    }
    DWORD ca=1,cb=1;
    CHECK("worker A",GetExitCodeThread(a,&ca) && !ca);
    CHECK("worker B",GetExitCodeThread(b,&cb) && !cb);
    CHECK("one auto-reset winner",r.successes==1);
    CHECK("worker ABI",!r.failures);
    CloseHandle(a); CloseHandle(b); CloseHandle(r.start); CloseHandle(r.ready);
}
int main(void) {
    setvbuf(stdout,NULL,_IONBF,0);
    HMODULE ntdll=GetModuleHandleW(L"ntdll.dll");
    ntwait=(WaitFn)(void*)GetProcAddress(ntdll,"NtWaitForSingleObject");
    note=(NoteFn)(void*)GetProcAddress(ntdll,"NtDisplayString");
    HANDLE m=CreateEventW(NULL,TRUE,FALSE,NULL);
    HANDLE a=CreateEventW(NULL,FALSE,FALSE,NULL);
    HANDLE s=CreateSemaphoreW(NULL,1,3,NULL);
    HANDLE dup=NULL;
    nested=CreateEventW(NULL,TRUE,FALSE,NULL);
    if (!ntwait || !m || !a || !s || !nested ||
        !DuplicateHandle(GetCurrentProcess(),a,GetCurrentProcess(),&dup,0,FALSE,DUPLICATE_SAME_ACCESS)) {
        logline("[poll-test] FAIL setup last=%lu",GetLastError());
        return 1;
    }
#ifdef __x86_64__
    logline("[poll-test] begin x64 preserve=GPR,XMM6-15,MXCSR,x87,SP");
#elif defined(__aarch64__)
    logline("[poll-test] begin ARM64");
#else
    logline("[poll-test] begin x86");
#endif
    LARGE_INTEGER local={.QuadPart=0};
    LARGE_INTEGER short_delay={.QuadPart=-10000};
    POLL("manual clear",m,0,&local,WAIT_TIMEOUT);
    CHECK("set manual",SetEvent(m));
    for (unsigned i=0;i<2160;++i)
        POLL("manual set repeated",m,0,&local,0);
    POLL("infinite set",m,0,NULL,0);
    CHECK("reset manual",ResetEvent(m));
    POLL("manual clear after reset",m,0,&local,WAIT_TIMEOUT);
    POLL("relative timeout",m,0,&short_delay,WAIT_TIMEOUT);
    CHECK("manual unchanged timeout",local.QuadPart==0 && short_delay.QuadPart==-10000);
    CHECK("auto twice",SetEvent(a) && SetEvent(a));
    POLL("auto consume duplicate",dup,0,&local,0);
    POLL("auto already consumed",a,0,&local,WAIT_TIMEOUT);
    CHECK("auto source",SetEvent(dup));
    POLL("auto consume",a,0,&zero,0);
    POLL("auto empty",dup,0,&local,WAIT_TIMEOUT);
    CHECK("close duplicate",CloseHandle(dup));
    POLL("closed duplicate",dup,0,&local,0xc0000008UL);
    POLL("semaphore consume fallback",s,0,&local,0);
    POLL("semaphore exhausted fallback",s,0,&local,WAIT_TIMEOUT);
    POLL("current process",GetCurrentProcess(),0,&local,WAIT_TIMEOUT);
    POLL("current thread",GetCurrentThread(),0,&local,WAIT_TIMEOUT);
    logline("[poll-test] events checked=%u errors=%d",checked,errors);
    CHECK("queue APC",QueueUserAPC(callback,GetCurrentThread(),0x3456)!=0);
    POLL("nonalert deferred",m,0,&local,WAIT_TIMEOUT);
    CHECK("no early APC",apcs==0);
    POLL("alertable APC",m,TRUE,&local,WAIT_IO_COMPLETION);
    CHECK("one APC",apcs==1 && nested_error==0);
    POLL("alertable empty",m,TRUE,&local,WAIT_TIMEOUT);
    CHECK("second APC",QueueUserAPC(callback,GetCurrentThread(),0x3456)!=0);
    expect("win32 nonalert",WaitForSingleObjectEx(m,0,FALSE),WAIT_TIMEOUT);
    CHECK("second APC deferred",apcs==1);
    expect("win32 alert",WaitForSingleObjectEx(m,0,TRUE),WAIT_IO_COMPLETION);
    CHECK("two APCs",apcs==2 && nested_error==0);
    logline("[poll-test] apc checked=%u errors=%d",checked,errors);
    contention();
    CloseHandle(m); CloseHandle(a); CloseHandle(s); CloseHandle(nested);
    logline("[poll-test] %s checks=%u workerChecks=4000 errors=%d",errors ? "FAIL" : "PASS",checked,errors);
    return errors!=0;
}
