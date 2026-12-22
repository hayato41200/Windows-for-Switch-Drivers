/* framesync.inc - 0.61.0: a program does not stop at each present until the GPU has finished its frame.
 *
 * Measured 2026-12-21 (the PSP menu in PPSSPP): the wait in CpuPresent took 4-6 ms of every frame, CPU and GPU
 * worked one after the other (41-61 fps); without it 59.9 fps.
 * The program draws into its own texture (AppDoubleBuf); DWM's shared texture only receives the copy of a
 * finished frame. Without a wait DWM could compose before that copy and, when no further frame comes, keep
 * showing the frame before. So the program notes "frame n is on its way" in a small shared table, a thread notes
 * "frame n is done", and DWM waits for frames on their way before it draws, FS_DWM_MS at most.
 * The program uses this only while DWM looks at the table (Beat); else it waits as before.
 * The table holds only counters: the worst a program can do with it is to delay DWM by FS_DWM_MS a few times.
 * 0.61.2: osu! lost parts of its picture in single frames (2026-12-22): its frames take longer on the GPU than the
 * 8 ms DWM waited, so DWM read the shared texture before the copy. Now a program whose frames are slow waits for
 * them itself, as before 0.61.0, and notes them only when they are done: DWM neither reads them too early nor
 * waits for them. DWM_MS (24) covers the few slow frames before that, and single ones of a fast program.
 * 0.63.0: osu! waited 24 ms of each 54 ms frame while the GPU was half idle. Frames that end within FS_SLOW_US (35 ms)
 * no longer make the program wait; DWM waits for them, FS_DWM_MS (45) at most, and draws at the program's pace
 * meanwhile. Only slower ones make the program wait itself. (0.62.0 held the present back in the kernel with a
 * semaphore: dxgkrnl refuses a queued wait, 0x80004005, unless its signal is queued already; tested with
 * semaphores, mutexes and fences.)
 * Off: C:\Users\Public\swrumd-framesync-off.txt */
#define FS_NAME    "Local\\swrumd-frames"
#define FS_MAGIC   0x31534653u     /* 'SFS1' */
#define FS_SLOTS   64
#define FS_DWM_MS  45             /* more than FS_SLOW_US */
#define FS_LATE_US 7000           /* only counted (Late) */
#define FS_SLOW_US 35000          /* 0.61.2: a frame that ends later than this after its present is slow */
#define FS_SLOW_ON 12             /* slow frame +4, other -1: wait from 3 slow ones in a row... */
#define FS_SLOW_MAX 60            /* ...until up to 60 fast ones have passed */
typedef struct { volatile LONG Pid, Pend, Done, Frames, WaitUs, Late; LONG Rsv[2]; } FS_SLOT;
typedef struct {
    volatile LONG Magic;
    volatile LONG Beat;            /* GetTickCount of DWM's last look */
    volatile LONG DwmFrames, DwmWaits, DwmWaitUs, DwmTimeouts;
    LONG Rsv[2];
    FS_SLOT S[FS_SLOTS];
} FS_TABLE;
static struct {
    int On;                        /* -1 not read yet */
    FS_TABLE *T;
    ULONGLONG Try;
    /* program */
    SWR_DEV *Dev;
    FS_SLOT *S;
    ID3D11Fence *Fence;
    ID3D11DeviceContext4 *Ctx4;
    HANDLE Thread, Work, Idle, Ev;
    volatile LONG Stop, Val;
    volatile LONG Score;           /* 0.61.2: how slow the last frames were */
    LONGLONG Sent;
    BOOL Slow;
    BOOL Failed;
    /* dwm.exe */
    volatile LONG NewFrame;
    UCHAR Miss[FS_SLOTS];
} g_fs = { .On = -1, .NewFrame = 1 };

static BOOL FsDwm(void)
{
    static int dwm = -1;
    if (dwm < 0) dwm = lstrcmpiA(g_exe, "dwm.exe") == 0;
    return dwm == 1;
}
static FS_TABLE *FsTable(void)
{
    HANDLE h;
    if (g_fs.On < 0) {
        g_fs.On = TestFile("C:\\Users\\Public\\swrumd-framesync-off.txt") == INVALID_FILE_ATTRIBUTES;
        Log("frame sync: %s (swrumd-framesync-off.txt)", g_fs.On ? "on" : "off");
    }
    if (g_fs.On != 1) return NULL;
    if (g_fs.T) return g_fs.T;
    if (GetTickCount64() - g_fs.Try < 2000) return NULL;
    g_fs.Try = GetTickCount64();
    if (FsDwm()) {
        SECURITY_ATTRIBUTES sa = { sizeof(sa), NULL, FALSE };
        HMODULE adv = LoadLibraryA("advapi32.dll");
        PFN_SDDL2SD f = adv ? (PFN_SDDL2SD)(void *)GetProcAddress(adv, "ConvertStringSecurityDescriptorToSecurityDescriptorA") : NULL;
        /* SYSTEM, administrators, dwm itself and signed-in users; no AppContainers */
        if (!f || !f("D:(A;;GA;;;SY)(A;;GA;;;BA)(A;;GA;;;OW)(A;;GRGW;;;IU)", 1, &sa.lpSecurityDescriptor, NULL)) return NULL;
        h = CreateFileMappingA(INVALID_HANDLE_VALUE, &sa, PAGE_READWRITE, 0, sizeof(FS_TABLE), FS_NAME);
        LocalFree(sa.lpSecurityDescriptor);
    } else h = OpenFileMappingA(FILE_MAP_READ | FILE_MAP_WRITE, FALSE, FS_NAME);
    if (h) {
        g_fs.T = (FS_TABLE *)MapViewOfFile(h, FILE_MAP_READ | FILE_MAP_WRITE, 0, 0, sizeof(FS_TABLE));
        if (!FsDwm()) CloseHandle(h);      /* dwm keeps the name alive */
        if (g_fs.T && FsDwm()) InterlockedExchange(&g_fs.T->Magic, (LONG)FS_MAGIC);
    }
    Log("frame sync: table %p (error %lu)", (void *)g_fs.T, g_fs.T ? 0ul : GetLastError());
    return g_fs.T;
}
static LONG FsUs(LONGLONG t)
{
    static LONGLONG f;
    if (!f) { LARGE_INTEGER q; QueryPerformanceFrequency(&q); f = q.QuadPart; }
    return (LONG)(t * 1000000 / f);
}

static void FsNewFrame(void) { InterlockedExchange(&g_fs.NewFrame, 1); }
/* dwm.exe, before the first draw of a frame */
static void FsDwmWait(SWR_DEV *d)
{
    FS_TABLE *t;
    LONGLONG t0;
    BOOL waited = FALSE;
    UINT i;
    if (!g_fs.NewFrame || !FsDwm() || !InterlockedExchange(&g_fs.NewFrame, 0)) return;
    t = FsTable();
    if (!t) return;
    InterlockedExchange(&t->Beat, (LONG)GetTickCount());
    InterlockedIncrement(&t->DwmFrames);
    t0 = KmNow();
    for (i = 0; i < FS_SLOTS; i++) {
        FS_SLOT *s = &t->S[i];
        LONG pend = s->Pend;
        if (!s->Pid || g_fs.Miss[i] >= 3) {
            /* a program that never finishes (stopped in the middle): its place is free again */
            if (g_fs.Miss[i] >= 3) { s->Pend = 0; s->Done = 0; InterlockedExchange(&s->Pid, 0); }
            g_fs.Miss[i] = 0;
            continue;
        }
        while ((LONG)(s->Done - pend) < 0 && FsUs(KmNow() - t0) < FS_DWM_MS * 1000) {
            LARGE_INTEGER due;
            due.QuadPart = -2500;
            waited = TRUE;
            if (!d->HrTimer) d->HrTimer = CreateWaitableTimerExW(NULL, NULL, 0x00000002, TIMER_ALL_ACCESS);
            if (d->HrTimer && SetWaitableTimer(d->HrTimer, &due, 0, NULL, NULL, FALSE)) WaitForSingleObject(d->HrTimer, 5);
            else Sleep(1);
        }
        if ((LONG)(s->Done - pend) < 0) {
            InterlockedIncrement(&t->DwmTimeouts);
            /* a frame can take long: count only a program that makes no progress at all */
            if (s->Rsv[0] == s->Done) g_fs.Miss[i]++; else g_fs.Miss[i] = 0;
            s->Rsv[0] = s->Done;
        } else g_fs.Miss[i] = 0;
    }
    if (waited) { InterlockedIncrement(&t->DwmWaits); InterlockedExchangeAdd(&t->DwmWaitUs, FsUs(KmNow() - t0)); }
}

static DWORD WINAPI FsThread(LPVOID a)
{
    (void)a;
    for (;;) {
        LONG v;
        FS_SLOT *s;
        WaitForSingleObject(g_fs.Work, INFINITE);
        if (g_fs.Stop) return 0;
        v = g_fs.Val;
        s = g_fs.S;
        if (SUCCEEDED(ID3D11Fence_SetEventOnCompletion(g_fs.Fence, (UINT64)v, g_fs.Ev)) &&
            WaitForSingleObject(g_fs.Ev, 2000) != WAIT_OBJECT_0) Log("frame sync: frame %ld not finished after 2 s", v);
        {   /* 0.61.2 */
            LONG us = FsUs(KmNow() - g_fs.Sent), k = g_fs.Score + (us > FS_SLOW_US ? 4 : -1);
            InterlockedExchange(&g_fs.Score, k < 0 ? 0 : k > FS_SLOW_MAX ? FS_SLOW_MAX : k);
            if (s && us > FS_LATE_US) InterlockedIncrement(&s->Late);
        }
        if (s) InterlockedExchange(&s->Done, v);
        SetEvent(g_fs.Idle);
    }
}
static void FsRelease(void)
{
    if (g_fs.Ctx4) ID3D11DeviceContext4_Release(g_fs.Ctx4);
    if (g_fs.Fence) ID3D11Fence_Release(g_fs.Fence);
    if (g_fs.Work) CloseHandle(g_fs.Work);
    if (g_fs.Idle) CloseHandle(g_fs.Idle);
    if (g_fs.Ev) CloseHandle(g_fs.Ev);
    g_fs.Ctx4 = NULL; g_fs.Fence = NULL; g_fs.Work = g_fs.Idle = g_fs.Ev = NULL;
}
/* the device goes away (before DXVK's) */
static void FsDestroy(SWR_DEV *d)
{
    if (g_fs.Dev != d || !d) return;
    if (g_fs.Thread) {
        WaitForSingleObject(g_fs.Idle, 3000);
        InterlockedExchange(&g_fs.Stop, 1);
        SetEvent(g_fs.Work);
        WaitForSingleObject(g_fs.Thread, 3000);
        CloseHandle(g_fs.Thread);
        g_fs.Thread = NULL;
    }
    if (g_fs.S) { g_fs.S->Pend = 0; g_fs.S->Done = 0; InterlockedExchange(&g_fs.S->Pid, 0); g_fs.S = NULL; }
    FsRelease();
    g_fs.Stop = 0;
    g_fs.Dev = NULL;
}
static BOOL FsStart(SWR_DEV *d)
{
    ID3D11Device5 *d5 = NULL;
    BOOL ok;
    if (g_fs.Dev) return g_fs.Dev == d;      /* one device per program; others wait as before */
    if (g_fs.Failed) return FALSE;
    ok = SUCCEEDED(ID3D11Device_QueryInterface(d->Dev, &IID_ID3D11Device5, (void **)&d5)) &&
         SUCCEEDED(ID3D11Device5_CreateFence(d5, 0, D3D11_FENCE_FLAG_NONE, &IID_ID3D11Fence, (void **)&g_fs.Fence)) &&
         SUCCEEDED(ID3D11DeviceContext_QueryInterface(d->Ctx, &IID_ID3D11DeviceContext4, (void **)&g_fs.Ctx4));
    if (d5) ID3D11Device5_Release(d5);
    if (ok) {
        g_fs.Val = 0;
        g_fs.Score = 0; g_fs.Slow = FALSE;
        g_fs.Work = CreateEventW(NULL, FALSE, FALSE, NULL);
        g_fs.Idle = CreateEventW(NULL, TRUE, TRUE, NULL);
        g_fs.Ev = CreateEventW(NULL, FALSE, FALSE, NULL);
        ok = g_fs.Work && g_fs.Idle && g_fs.Ev && (g_fs.Thread = CreateThread(NULL, 0, FsThread, NULL, 0, NULL)) != NULL;
    }
    Log("frame sync: program side %s", ok ? "ready" : "failed");
    if (!ok) { FsRelease(); g_fs.Failed = TRUE; return FALSE; }
    g_fs.Dev = d;
    return TRUE;
}
/* 0.61.1: a program that ends without destroying its device leaves its place taken */
static void FsReclaim(FS_TABLE *t)
{
    UINT i, n = 0;
    for (i = 0; i < FS_SLOTS; i++) {
        LONG pid = t->S[i].Pid;
        DWORD ec = STILL_ACTIVE;
        HANDLE h;
        if (!pid) continue;
        h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, (DWORD)pid);
        if (h) { if (!GetExitCodeProcess(h, &ec)) ec = STILL_ACTIVE; CloseHandle(h); }
        else if (GetLastError() == ERROR_INVALID_PARAMETER) ec = 0;     /* no such process */
        if (ec != STILL_ACTIVE && InterlockedCompareExchange(&t->S[i].Pid, 0, pid) == pid) n++;
    }
    Log("frame sync: %u places of ended programs freed", n);
}
static BOOL FsSlot(FS_TABLE *t)
{
    LONG pid = (LONG)GetCurrentProcessId();
    UINT i;
    if (g_fs.S && g_fs.S->Pid == pid) return TRUE;
    if (!g_fs.S) FsReclaim(t);      /* first frame of this program */
    g_fs.S = NULL;
    for (i = 0; i < FS_SLOTS; i++) {
        FS_SLOT *s = &t->S[i];
        if (InterlockedCompareExchange(&s->Pid, pid, 0) != 0) continue;
        s->Frames = s->WaitUs = s->Late = s->Rsv[1] = 0;
        InterlockedExchange(&s->Pend, g_fs.Val);
        InterlockedExchange(&s->Done, g_fs.Val);
        g_fs.S = s;
        return TRUE;
    }
    return FALSE;
}
/* program: hand the frame over without waiting for it. FALSE: not possible now, wait as before. */
static BOOL FsPresent(SWR_DEV *d, SWR_RES *r)
{
    FS_TABLE *t;
    LONGLONG t0;
    LONG v;
    if (FsDwm() || !r->Pres || !r->KmAlloc || g_noCpuPres != 1 || ComposeLockOn()) return FALSE;
    t = FsTable();
    if (!t || t->Magic != (LONG)FS_MAGIC || (DWORD)(GetTickCount() - (DWORD)t->Beat) > 500) return FALSE;
    if (!FsStart(d)) return FALSE;
    t0 = KmNow();
    if (WaitForSingleObject(g_fs.Idle, 2500) != WAIT_OBJECT_0) return FALSE;    /* one frame ahead, no more */
    if (!FsSlot(t)) return FALSE;
    AppDoubleBuf(d, r);
    v = g_fs.Val + 1;
    if (FAILED(ID3D11DeviceContext4_Signal(g_fs.Ctx4, g_fs.Fence, (UINT64)v))) { g_fs.Failed = TRUE; return FALSE; }
    ID3D11DeviceContext_Flush(d->Ctx);
    ResetEvent(g_fs.Idle);
    InterlockedExchange(&g_fs.Val, v);
    g_fs.Sent = KmNow();
    if (g_fs.Slow ? g_fs.Score == 0 : g_fs.Score >= FS_SLOW_ON) {      /* 0.61.2 */
        static volatile LONG q;
        g_fs.Slow = !g_fs.Slow;
        if (LogQuota(&q, 20)) Log("frame sync: frame %ld: %s", v, g_fs.Slow ? "slow frames, this program waits for them" : "fast frames, no wait");
    }
    if (g_fs.Slow) {
        SetEvent(g_fs.Work);
        WaitForSingleObject(g_fs.Idle, 2500);
        InterlockedIncrement(&g_fs.S->Rsv[1]);      /* 0.63.0: frames the program waited for itself */
        InterlockedExchange(&g_fs.S->Pend, v);      /* done already: DWM has nothing to wait for */
    } else {
        InterlockedExchange(&g_fs.S->Pend, v);      /* before the kernel tells DWM */
        SetEvent(g_fs.Work);
    }
    InterlockedIncrement(&g_fs.S->Frames);
    InterlockedExchangeAdd(&g_fs.S->WaitUs, FsUs(KmNow() - t0));
    return TRUE;
}
