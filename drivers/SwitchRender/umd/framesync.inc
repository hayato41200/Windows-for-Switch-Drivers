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
 * 0.64.0: osu!'s UI still flickered at times (2026-12-25): it copied its next frame into the shared texture while DWM
 * was composing from it. (Tests: waiting for DWM before the copy cured it; waiting for the GPU's copy engine or
 * submitting only to an idle GPU did not.) Now both sides look at each other: DWM notes when it starts to compose
 * (Begin) and when the GPU is done with that (DwmDone); the program announces its frame (Pend) and copies only when
 * DWM is not composing. If both start at once DWM steps back and takes the new frame.
 * 0.64.1: it still flickered at times: both waits were short (DWM 45 ms, the program 30 ms) and when one ran out the
 * copy and the composition met again. Now 120 and 250 ms; both kinds of time-outs are counted (after the places).
 * Off: C:\Users\Public\swrumd-framesync-off.txt */
#define FS_NAME    "Local\\swrumd-frames"   /* same name: old copies see another FS_MAGIC */
#define FS_MAGIC   0x33534653u     /* 'SFS3' (0.64.1) */
#define FS_SLOTS   64
#define FS_DWM_MS  120             /* more than FS_SLOW_US */
#define FS_HOLD_MS 250            /* 0.64.0: a program waits this long at most for DWM's composition (0.64.1: was 30) */
#define FS_LATE_US 7000           /* only counted (Late) */
#define FS_SLOW_US 35000          /* 0.61.2: a frame that ends later than this after its present is slow */
#define FS_SLOW_ON 12             /* slow frame +4, other -1: wait from 3 slow ones in a row... */
#define FS_SLOW_MAX 60            /* ...until up to 60 fast ones have passed */
typedef struct { volatile LONG Pid, Pend, Done, Frames, WaitUs, Late; LONG Rsv[2]; } FS_SLOT;
typedef struct {
    volatile LONG Magic;
    volatile LONG Beat;            /* GetTickCount of DWM's last look */
    volatile LONG DwmFrames, DwmWaits, DwmWaitUs, DwmTimeouts;
    volatile LONG Begin, DwmDone;  /* 0.64.0: DWM's compositions started / finished on the GPU */
    FS_SLOT S[FS_SLOTS];
    volatile LONG Holds, HoldUs, HoldMaxUs, HoldOver30, HoldTimeouts, DwmMaxUs, DwmOver45, Rsv2;  /* 0.64.1: programs' waits for DWM; DWM's longest */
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
        if (g_fs.T && FsDwm()) { g_fs.T->Begin = 0; g_fs.T->DwmDone = 0; }   /* 0.64.0: left by an ended dwm.exe */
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
/* 0.64.0, dwm.exe: a thread notes when the GPU is done with a composition */
static struct {
    SWR_DEV *Dev;
    ID3D11Fence *Fence;
    ID3D11DeviceContext4 *Ctx4;
    HANDLE Thread, Work, Ev;
    volatile LONG Stop, Val, Mark;     /* fence value, the Begin that goes with it */
    BOOL Failed;
} g_fd;
static DWORD WINAPI FsDwmThread(LPVOID a)
{
    (void)a;
    for (;;) {
        LONG v, m;
        WaitForSingleObject(g_fd.Work, INFINITE);
        if (g_fd.Stop) return 0;
        m = g_fd.Mark;                 /* before Val: never newer than the fence value waited for */
        MemoryBarrier();
        v = g_fd.Val;
        if (SUCCEEDED(ID3D11Fence_SetEventOnCompletion(g_fd.Fence, (UINT64)v, g_fd.Ev))) WaitForSingleObject(g_fd.Ev, 2000);
        if (g_fs.T) InterlockedExchange(&g_fs.T->DwmDone, m);
    }
}
static void FsDwmStop(void)
{
    if (g_fd.Thread) {
        InterlockedExchange(&g_fd.Stop, 1);
        SetEvent(g_fd.Work);
        WaitForSingleObject(g_fd.Thread, 3000);
        CloseHandle(g_fd.Thread);
    }
    if (g_fd.Ctx4) ID3D11DeviceContext4_Release(g_fd.Ctx4);
    if (g_fd.Fence) ID3D11Fence_Release(g_fd.Fence);
    if (g_fd.Work) CloseHandle(g_fd.Work);
    if (g_fd.Ev) CloseHandle(g_fd.Ev);
    memset(&g_fd, 0, sizeof(g_fd));
    if (g_fs.T) InterlockedExchange(&g_fs.T->DwmDone, g_fs.T->Begin);
}
static BOOL FsDwmStart(SWR_DEV *d)
{
    ID3D11Device5 *d5 = NULL;
    BOOL ok;
    if (g_fd.Dev) return g_fd.Dev == d;
    if (g_fd.Failed) return FALSE;
    ok = SUCCEEDED(ID3D11Device_QueryInterface(d->Dev, &IID_ID3D11Device5, (void **)&d5)) &&
         SUCCEEDED(ID3D11Device5_CreateFence(d5, 0, D3D11_FENCE_FLAG_NONE, &IID_ID3D11Fence, (void **)&g_fd.Fence)) &&
         SUCCEEDED(ID3D11DeviceContext_QueryInterface(d->Ctx, &IID_ID3D11DeviceContext4, (void **)&g_fd.Ctx4));
    if (d5) ID3D11Device5_Release(d5);
    if (ok) {
        g_fd.Work = CreateEventW(NULL, FALSE, FALSE, NULL);
        g_fd.Ev = CreateEventW(NULL, FALSE, FALSE, NULL);
        ok = g_fd.Work && g_fd.Ev && (g_fd.Thread = CreateThread(NULL, 0, FsDwmThread, NULL, 0, NULL)) != NULL;
    }
    Log("frame sync: DWM side %s", ok ? "ready" : "failed");
    if (!ok) { FsDwmStop(); g_fd.Failed = TRUE; return FALSE; }
    g_fd.Dev = d;
    return TRUE;
}
/* dwm.exe, at its present: everything that reads the programs' textures is drawn */
static void FsDwmEnd(SWR_DEV *d)
{
    FS_TABLE *t = g_fs.T;
    LONG b;
    if (!FsDwm() || !t || t->Begin == g_fd.Mark) return;      /* nothing drawn since the last present */
    b = t->Begin;
    if (!FsDwmStart(d) || FAILED(ID3D11DeviceContext4_Signal(g_fd.Ctx4, g_fd.Fence, (UINT64)(g_fd.Val + 1)))) {
        g_fd.Mark = b;
        InterlockedExchange(&t->DwmDone, b);     /* programs do not wait then, as before 0.64.0 */
        return;
    }
    ID3D11DeviceContext_Flush(d->Ctx);
    InterlockedIncrement(&g_fd.Val);
    MemoryBarrier();
    InterlockedExchange(&g_fd.Mark, b);
    SetEvent(g_fd.Work);
}
static BOOL FsPending(FS_TABLE *t)
{
    UINT i;
    for (i = 0; i < FS_SLOTS; i++) if (t->S[i].Pid && (LONG)(t->S[i].Done - t->S[i].Pend) < 0) return TRUE;
    return FALSE;
}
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
again:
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
    /* 0.64.0: a program that announces a frame from here on waits for this composition; one that did it
     * just now may not have seen Begin: step back and wait for its frame */
    InterlockedIncrement(&t->Begin);
    MemoryBarrier();
    if (FsPending(t) && FsUs(KmNow() - t0) < FS_DWM_MS * 1000) {
        InterlockedDecrement(&t->Begin);
        goto again;
    }
    {   /* 0.64.1 */
        LONG us = FsUs(KmNow() - t0);
        if (us > t->DwmMaxUs) InterlockedExchange(&t->DwmMaxUs, us);
        if (us > 45000) InterlockedIncrement(&t->DwmOver45);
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
    if (d && g_fd.Dev == d) FsDwmStop();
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
/* 0.64.0, program, after its frame is announced: until DWM's composition is done on the GPU */
static void FsHold(SWR_DEV *d, FS_TABLE *t)
{
    LONGLONG t0 = KmNow();
    if ((LONG)(t->DwmDone - t->Begin) >= 0) return;
    ID3D11DeviceContext_Flush(d->Ctx);           /* the GPU can start with the drawing meanwhile */
    while ((LONG)(t->DwmDone - t->Begin) < 0 && FsUs(KmNow() - t0) < FS_HOLD_MS * 1000) {
        LARGE_INTEGER due;
        due.QuadPart = -2500;
        if (!d->HrTimer) d->HrTimer = CreateWaitableTimerExW(NULL, NULL, 0x00000002, TIMER_ALL_ACCESS);
        if (d->HrTimer && SetWaitableTimer(d->HrTimer, &due, 0, NULL, NULL, FALSE)) WaitForSingleObject(d->HrTimer, 5);
        else Sleep(1);
    }
    {   /* 0.64.1 */
        LONG us = FsUs(KmNow() - t0);
        InterlockedIncrement(&t->Holds);
        InterlockedExchangeAdd(&t->HoldUs, us);
        if (us > t->HoldMaxUs) InterlockedExchange(&t->HoldMaxUs, us);
        if (us > 30000) InterlockedIncrement(&t->HoldOver30);
        if ((LONG)(t->DwmDone - t->Begin) < 0) InterlockedIncrement(&t->HoldTimeouts);
    }
}
/* program: hand the frame over without waiting for it. FALSE: not possible now, wait as before. */
static BOOL FsPresent(SWR_DEV *d, SWR_RES *r)
{
    FS_TABLE *t;
    LONGLONG t0;
    LONG v;
    LONGLONG sent;
    if (FsDwm() || !r->Pres || !r->KmAlloc || g_noCpuPres != 1 || ComposeLockOn()) return FALSE;
    t = FsTable();
    if (!t || t->Magic != (LONG)FS_MAGIC || (DWORD)(GetTickCount() - (DWORD)t->Beat) > 500) return FALSE;
    if (!FsStart(d)) return FALSE;
    t0 = KmNow();
    if (WaitForSingleObject(g_fs.Idle, 2500) != WAIT_OBJECT_0) return FALSE;    /* one frame ahead, no more */
    if (!FsSlot(t)) return FALSE;
    v = g_fs.Val + 1;
    sent = KmNow();
    if (g_fs.Slow) {      /* 0.64.0: the drawing first, then announce: DWM waits for the short copy only */
        WaitDxvkIdle(d, 0x7FFFFFFF);
        InterlockedIncrement(&g_fs.S->Rsv[1]);      /* 0.63.0: frames the program waited for itself */
    }
    InterlockedExchange(&g_fs.S->Pend, v);          /* 0.64.0: before the copy (was: after it) */
    MemoryBarrier();
    FsHold(d, t);
    AppDoubleBuf(d, r);
    if (FAILED(ID3D11DeviceContext4_Signal(g_fs.Ctx4, g_fs.Fence, (UINT64)v))) {
        g_fs.Failed = TRUE;
        InterlockedExchange(&g_fs.S->Pend, g_fs.Val);
        return FALSE;
    }
    ID3D11DeviceContext_Flush(d->Ctx);
    ResetEvent(g_fs.Idle);
    InterlockedExchange(&g_fs.Val, v);
    g_fs.Sent = sent;
    SetEvent(g_fs.Work);
    if (g_fs.Slow ? g_fs.Score == 0 : g_fs.Score >= FS_SLOW_ON) {      /* 0.61.2 */
        static volatile LONG q;
        g_fs.Slow = !g_fs.Slow;
        if (LogQuota(&q, 20)) Log("frame sync: frame %ld: %s", v, g_fs.Slow ? "slow frames, this program waits for them" : "fast frames, no wait");
    }
    InterlockedIncrement(&g_fs.S->Frames);
    InterlockedExchangeAdd(&g_fs.S->WaitUs, FsUs(KmNow() - t0));
    return TRUE;
}
