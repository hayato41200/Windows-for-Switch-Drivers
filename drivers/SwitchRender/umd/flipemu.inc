/* flipemu.inc - 0.56.0: DWM's flips in switchdisplay's GPU mode, finished here instead of in dxgkrnl.
 *
 * The frame reaches the screens by escape (mergedpanel.inc). The kernel flip that goes with it cannot
 * work on an adapter without an interrupt: refused, DXGI returns PRESENT_MODE_CHANGED and DWM presents
 * the picture again (half the frame rate, and at times DWM never draws again: picture frozen while it
 * presents at 60 fps, 2026-12-20 10:36); not handed over at all, the present count in GetFrameStatistics
 * never moves and DWM waits ~6 s for every frame.
 * dxgi.dll takes D3DKMTPresent and D3DKMTGetDeviceState with GetProcAddress into its own tables, so its
 * GetProcAddress import is patched: a flip of DWM is accepted here, and the present statistics say it was
 * shown at the first vsync after it. Only in dwm.exe, only with the merged panel.
 * 0.56.1: dxgi's GetFrameStatisticsDWM does not use D3DKMTGetDeviceState but D3DKMTGetProperties type 4
 * (not in the WDK; layout from dxgi 10.0.22621: FE_PROP4), already wrapped by kmthook.inc.
 * 0.59.1: after the screen was off, dxgkrnl turns a source (and the vsync) on again only with the next
 * flip it gets (ETW 2026-12-20: NeedToActivateSource = 3, then nothing): none came, so the picture
 * stayed black. 0.59.1 gave it the flips while the vsync stood still: refused with 0xC01E0006 (occluded),
 * still black. 0.59.2: D3DKMTSetDisplayMode (see FeWakeMode), which commits the source again.
 * 0.59.4: the vsync is watched for each source. With two screens the first repair started only one of them,
 * the shared time moved again and the other one stayed off: DWM waited for each of its frames (slow, 2026-12-21).
 * Off: C:\Users\Public\swrumd-noflipemu.txt (the kernel gets the flips again). */

typedef FARPROC (WINAPI *FE_GPA)(HMODULE, LPCSTR);
static FE_GPA g_feGpa;
static KH_FN g_fePresent, g_feState;
static int g_feOn = -1;
#define FE_Q 16
static SRWLOCK g_feLock = SRWLOCK_INIT;
static struct FE_SRC {
    struct { UINT Count; LONGLONG Qpc; } Q[FE_Q];
    UINT Head, Tail;
    UINT Count, Refresh;          /* last one shown */
    LONGLONG Qpc;
    LONG Flips, Shown;
} g_fe[2];

/* 0.59.2: the kernel's newest vsync time (any source); 0.59.4: also of each source, and when it was read */
static volatile LONG64 g_feSync, g_feSyncOf[2], g_feReadAt[2];

static void FeSync(UINT sid, LONGLONG qpc)
{
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    if (qpc > g_feSync) InterlockedExchange64(&g_feSync, qpc);
    InterlockedExchange64(&g_feSyncOf[sid], qpc);
    InterlockedExchange64(&g_feReadAt[sid], t.QuadPart);
}

static volatile LONG g_feDevice;          /* DXGI's kernel device (FeProps) */
static volatile LONG g_feRot[2] = { 1, 1 }, g_feScan[2] = { 1, 1 };   /* D3DDDI_ROTATION, scan line ordering */

/* Thread pool: DWM's own thread must not wait for win32k here. */
static DWORD WINAPI FeModeQuery(void *unused)
{
    UINT32 np = 8, nm = 16, i;
    DISPLAYCONFIG_PATH_INFO path[8];
    DISPLAYCONFIG_MODE_INFO mode[16];
    LONG r = QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &np, path, &nm, mode, NULL);
    (void)unused;
    if (r != ERROR_SUCCESS) { Log("flipemu: QueryDisplayConfig -> %ld", r); return 0; }
    for (i = 0; i < np; i++) {
        UINT32 id = path[i].sourceInfo.id;
        if (id > 1) continue;
        InterlockedExchange(&g_feRot[id], (LONG)path[i].targetInfo.rotation);
        InterlockedExchange(&g_feScan[id], (LONG)path[i].targetInfo.scanLineOrdering);
        Log("flipemu: source %u rotation %d scan lines %d", id, (int)path[i].targetInfo.rotation, (int)path[i].targetInfo.scanLineOrdering);
    }
    return 0;
}

/* 0.59.3: straight to the kernel: the runtime's callback passes the orientation DXGI gave it, and outside
 * DXGI's own call there is none (0.59.2: E_FAIL, modality not supported). */
static LONG FeSetMode(SWR_RES *r, UINT sid)
{
    typedef LONG (APIENTRY *FE_MODE)(D3DKMT_SETDISPLAYMODE *);
    static FE_MODE set;
    static LONG best[2] = { -1, -1 }, lines;
    LONG st = -1;
    int i;
    if (!set) {
        HMODULE g = GetModuleHandleA("gdi32.dll");
        set = g ? (FE_MODE)(void *)GetProcAddress(g, "D3DKMTSetDisplayMode") : NULL;
        if (!set) return -1;
    }
    for (i = 0; i < 4; i++) {      /* 0: current values; 1: the same, topology kept; 2: scan lines not given; 3: not given, topology kept */
        D3DKMT_SETDISPLAYMODE m;
        int v = best[sid] >= 0 ? (int)((best[sid] + i) & 3) : i;
        memset(&m, 0, sizeof(m));
        m.hDevice = (D3DKMT_HANDLE)g_feDevice;
        m.hPrimaryAllocation = r->KmAlloc;
        m.ScanLineOrdering = (v & 2) ? (D3DDDI_VIDEO_SIGNAL_SCANLINE_ORDERING)0 : (D3DDDI_VIDEO_SIGNAL_SCANLINE_ORDERING)g_feScan[sid];
        m.DisplayOrientation = (D3DDDI_ROTATION)g_feRot[sid];
        m.Flags.PreserveVidPn = v & 1;
        st = set(&m);
        if (InterlockedIncrement(&lines) <= 100)
            Log("flipemu: source %u SetDisplayMode device 0x%X alloc 0x%X rotation %ld variant %d -> 0x%08lX", sid,
                m.hDevice, m.hPrimaryAllocation, g_feRot[sid], v, (unsigned long)st);
        if (st == 0) { best[sid] = v; break; }
    }
    return st;
}

/* Called for each present of DWM (KmPresent) with the source's kernel allocation. When the same vsync
 * time is seen over several presents and 300 ms, the vsync is off for good, not just idle: the screen
 * was turned off. Once the monitor has power again, SetDisplayMode turns the source on. DWM's flips
 * never reach the kernel, so none can be left unfinished there (the reason SetDisplayMode is off
 * otherwise, presentbridge.inc 0.55.0). */
static void FeWakeMode(SWR_RES *r)
{
    typedef LONG (APIENTRY *FE_POWER)(const D3DKMT_CHECKMONITORPOWERSTATE *);
    static FE_POWER power;
    static LONG64 seen[2], first[2], last[2];
    static LONG presents[2], lines;
    static BOOL asked[2], pend[2];     /* pend: the screens were off, this source was not started since */
    LONG64 sync;
    BOOL other;
    D3DKMT_CHECKMONITORPOWERSTATE ps;
    LARGE_INTEGER t, f;
    LONG st;
    UINT sid = r->VidPn;
    if (g_feOn != 1 || sid > 1 || !r->KmAlloc || !g_feSync || !g_feDevice) return;
    QueryPerformanceCounter(&t);
    QueryPerformanceFrequency(&f);
    sync = g_feSyncOf[sid] ? g_feSyncOf[sid] : g_feSync;
    if (sync != seen[sid]) { seen[sid] = sync; first[sid] = t.QuadPart; presents[sid] = 0; asked[sid] = FALSE; return; }
    if (++presents[sid] >= 2 && !asked[sid] && t.QuadPart - first[sid] > f.QuadPart / 10) {
        asked[sid] = TRUE;
        QueueUserWorkItem(FeModeQuery, NULL, WT_EXECUTEDEFAULT);
    }
    /* The other screen runs: this one is off only if it was not started after the screens were off, and
     * its time was read again long after its last vsync (not just unread). DWM presents slowly then. */
    other = g_feSync - sync > f.QuadPart / 4;
    if (other && (!pend[sid] || g_feReadAt[sid] - sync < f.QuadPart * 3 / 10)) return;
    if (presents[sid] < (other ? 2 : 4) || t.QuadPart - first[sid] < f.QuadPart * 3 / 10) return;
    if (last[sid] && t.QuadPart - last[sid] < f.QuadPart / 2) return;
    if (!power) {
        HMODULE g = GetModuleHandleA("gdi32.dll");
        power = g ? (FE_POWER)(void *)GetProcAddress(g, "D3DKMTCheckMonitorPowerState") : NULL;
        if (!power) return;
    }
    memset(&ps, 0, sizeof(ps));
    ps.hAdapter = g_mp.Adapter;
    ps.VidPnSourceId = sid;
    st = power(&ps);
    last[sid] = t.QuadPart;
    if (st != 0) {
        pend[0] = pend[1] = TRUE;
        if (InterlockedIncrement(&lines) <= 100) Log("flipemu: no vsync, source %u monitor power 0x%08lX", sid, (unsigned long)st);
        return;
    }
    if (FeSetMode(r, sid) == 0) {
        pend[sid] = FALSE;
        if (!other) pend[sid ^ 1u] = TRUE;     /* both were off */
    }
}

static LONG APIENTRY FePresent(void *a)
{
    D3DKMT_PRESENT *p = (D3DKMT_PRESENT *)a;
    static volatile LONG other;
    UINT sid;
    LONG n;
    if (!p || g_feOn != 1 || !MergedPanelOn() || !p->Flags.Flip || p->hDestination || p->VidPnSourceId > 1) {
        LONG st = g_fePresent(a);
        if (InterlockedIncrement(&other) <= 5)
            Log("flipemu: D3DKMTPresent to the kernel: flags 0x%08X source %u dst 0x%X count %u -> 0x%08lX",
                p ? p->Flags.Value : 0, p ? p->VidPnSourceId : 0, p ? p->hDestination : 0, p ? p->PresentCount : 0, (unsigned long)st);
        return st;
    }
    sid = p->VidPnSourceId;
    AcquireSRWLockExclusive(&g_feLock);
    if (g_fe[sid].Tail - g_fe[sid].Head == FE_Q) g_fe[sid].Head++;
    {
        UINT i = g_fe[sid].Tail % FE_Q;
        LARGE_INTEGER t;
        QueryPerformanceCounter(&t);
        g_fe[sid].Q[i].Count = p->PresentCount;
        g_fe[sid].Q[i].Qpc = t.QuadPart;
        g_fe[sid].Tail++;
    }
    n = ++g_fe[sid].Flips;
    ReleaseSRWLockExclusive(&g_feLock);
    if (n <= 5 || n % 3000 == 0)
        Log("flipemu: source %u flip #%ld count %u flags 0x%08X interval %u", sid, n, p->PresentCount, p->Flags.Value, (UINT)p->FlipInterval);
    return 0;
}

static LONG APIENTRY FeState(void *a)
{
    D3DKMT_GETDEVICESTATE *q = (D3DKMT_GETDEVICESTATE *)a;
    LONG st = g_feState(a);
    BOOL dwm;
    UINT sid, sync;
    LONGLONG at;
    static volatile LONG lines;
    if (st != 0 || !q || g_feOn != 1) return st;
    dwm = q->StateType == D3DKMT_DEVICESTATE_PRESENT_DWM;
    if (!dwm && q->StateType != D3DKMT_DEVICESTATE_PRESENT) return st;
    sid = dwm ? q->PresentStateDWM.VidPnSourceId : q->PresentState.VidPnSourceId;
    if (sid > 1) return st;
    sync = dwm ? q->PresentStateDWM.PresentStatsDWM.SyncRefreshCount : q->PresentState.PresentStats.SyncRefreshCount;
    at = dwm ? q->PresentStateDWM.PresentStatsDWM.SyncQPCTime.QuadPart : q->PresentState.PresentStats.SyncQPCTime.QuadPart;
    FeSync(sid, at);
    AcquireSRWLockExclusive(&g_feLock);
    if (g_fe[sid].Flips) {
        while (g_fe[sid].Head != g_fe[sid].Tail && g_fe[sid].Q[g_fe[sid].Head % FE_Q].Qpc < at) {
            g_fe[sid].Count = g_fe[sid].Q[g_fe[sid].Head % FE_Q].Count;
            g_fe[sid].Refresh = sync;
            g_fe[sid].Qpc = at;
            g_fe[sid].Head++;
            g_fe[sid].Shown++;
        }
        if (g_fe[sid].Shown) {
            if (dwm) {
                q->PresentStateDWM.PresentStatsDWM.PresentCount = g_fe[sid].Count;
                q->PresentStateDWM.PresentStatsDWM.PresentRefreshCount = g_fe[sid].Refresh;
                q->PresentStateDWM.PresentStatsDWM.PresentQPCTime.QuadPart = g_fe[sid].Qpc;
            } else {
                q->PresentState.PresentStats.PresentCount = g_fe[sid].Count;
                q->PresentState.PresentStats.PresentRefreshCount = g_fe[sid].Refresh;
            }
        }
    }
    if (InterlockedIncrement(&lines) <= 8)
        Log("flipemu: state %d source %u: shown count %u at refresh %u, now %u (waiting %u)", (int)q->StateType, sid,
            g_fe[sid].Count, g_fe[sid].Refresh, sync, g_fe[sid].Tail - g_fe[sid].Head);
    ReleaseSRWLockExclusive(&g_feLock);
    return st;
}

/* D3DKMTGetProperties: { UINT Type; UINT Size; UINT64; void *Data; ... }; type 4, size 0x40: */
typedef struct FE_PROP4 {
    UINT A, B;                    /* in: source id and device (or the other way round) */
    UINT StatSize;                /* in: 0x38 */
    UINT PresentCount;
    UINT PresentRefresh;
    UINT Pad;
    LONGLONG PresentQpc;
    UINT SyncRefresh;
    UINT Pad2;
    LONGLONG SyncQpc;
    UINT Tail[4];
} FE_PROP4;

static void FeProps(void *a, LONG st)
{
    const UINT *h = (const UINT *)a;
    FE_PROP4 *q;
    UINT sid, oc, orf, wait;
    LONG shown;
    static volatile LONG lines, calls;
    if (st != 0 || !h || g_feOn != 1 || h[0] != 4 || h[1] != sizeof(FE_PROP4)) return;
    q = *(FE_PROP4 **)((char *)a + 16);
    if (!q) return;
    sid = q->A <= 1 ? q->A : q->B;
    if (InterlockedIncrement(&lines) <= 6)
        Log("flipemu: props4 in A 0x%X B 0x%X size 0x%X: count %u refresh %u qpc %lld, sync %u qpc %lld, tail %u %u %u %u",
            q->A, q->B, q->StatSize, q->PresentCount, q->PresentRefresh, q->PresentQpc, q->SyncRefresh, q->SyncQpc,
            q->Tail[0], q->Tail[1], q->Tail[2], q->Tail[3]);
    if (sid > 1 || !q->SyncQpc) return;
    FeSync(sid, q->SyncQpc);
    g_feDevice = (LONG)(q->A <= 1 ? q->B : q->A);
    oc = q->PresentCount; orf = q->PresentRefresh;
    AcquireSRWLockExclusive(&g_feLock);
    while (g_fe[sid].Head != g_fe[sid].Tail && g_fe[sid].Q[g_fe[sid].Head % FE_Q].Qpc < q->SyncQpc) {
        g_fe[sid].Count = g_fe[sid].Q[g_fe[sid].Head % FE_Q].Count;
        g_fe[sid].Refresh = q->SyncRefresh;
        g_fe[sid].Qpc = q->SyncQpc;
        g_fe[sid].Head++;
        g_fe[sid].Shown++;
    }
    shown = g_fe[sid].Shown;
    if (shown) {
        q->PresentCount = g_fe[sid].Count;
        q->PresentRefresh = g_fe[sid].Refresh;
        q->PresentQpc = g_fe[sid].Qpc;
    }
    wait = g_fe[sid].Tail - g_fe[sid].Head;
    ReleaseSRWLockExclusive(&g_feLock);
    if (shown) {
        LONG c = InterlockedIncrement(&calls);
        if (c <= 8 || c % 3000 == 0)
            Log("flipemu: props4 source %u: kernel said count %u refresh %u, now count %u refresh %u (sync %u), %u waiting, %ld shown",
                sid, oc, orf, q->PresentCount, q->PresentRefresh, q->SyncRefresh, wait, shown);
    }
}

static FARPROC WINAPI FeGetProcAddress(HMODULE m, LPCSTR name)
{
    FARPROC f = g_feGpa(m, name);
    if (!f || (ULONG_PTR)name < 0x10000) return f;
    if (strcmp(name, "D3DKMTPresent") == 0) {
        g_fePresent = (KH_FN)(void *)f;
        Log("flipemu: dxgi takes D3DKMTPresent");
        return (FARPROC)(void *)FePresent;
    }
    if (strcmp(name, "D3DKMTGetDeviceState") == 0) {
        g_feState = (KH_FN)(void *)f;
        Log("flipemu: dxgi takes D3DKMTGetDeviceState");
        return (FARPROC)(void *)FeState;
    }
    return f;
}

static int FePatch(BYTE *base, IMAGE_THUNK_DATA *names, IMAGE_THUNK_DATA *iat)
{
    int n = 0;
    for (; names->u1.AddressOfData; names++, iat++) {
        DWORD old;
        if (IMAGE_SNAP_BY_ORDINAL(names->u1.Ordinal)) continue;
        if (strcmp((const char *)((IMAGE_IMPORT_BY_NAME *)(base + names->u1.AddressOfData))->Name, "GetProcAddress") != 0) continue;
        if (VirtualProtect(&iat->u1.Function, sizeof(iat->u1.Function), PAGE_READWRITE, &old)) {
            iat->u1.Function = (ULONG_PTR)FeGetProcAddress;
            VirtualProtect(&iat->u1.Function, sizeof(iat->u1.Function), old, &old);
            n++;
        }
    }
    return n;
}

/* Called once from KhInstall's place (the UMD stays pinned from then on). */
static void FeInstall(void)
{
    BYTE *base = (BYTE *)GetModuleHandleA("dxgi.dll");
    IMAGE_NT_HEADERS *nt;
    IMAGE_IMPORT_DESCRIPTOR *d;
    int n = 0;
    if (g_feOn >= 0 || lstrcmpiA(g_exe, "dwm.exe") != 0) return;
    g_feOn = 0;
    if (TestFile("C:\\Users\\Public\\swrumd-noflipemu.txt") != INVALID_FILE_ATTRIBUTES) {
        Log("flipemu: off (swrumd-noflipemu.txt)");
        return;
    }
    if (!base) return;
    g_feGpa = (FE_GPA)(void *)GetProcAddress(GetModuleHandleA("kernelbase.dll"), "GetProcAddress");
    if (!g_feGpa) g_feGpa = GetProcAddress;
    nt = (IMAGE_NT_HEADERS *)(base + ((IMAGE_DOS_HEADER *)base)->e_lfanew);
    if (!nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT].VirtualAddress) return;
    d = (IMAGE_IMPORT_DESCRIPTOR *)(base + nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT].VirtualAddress);
    for (; d->Name; d++)
        if (d->OriginalFirstThunk) n += FePatch(base, (IMAGE_THUNK_DATA *)(base + d->OriginalFirstThunk), (IMAGE_THUNK_DATA *)(base + d->FirstThunk));
    g_feOn = n ? 1 : 0;
    if (g_feOn) g_khProps = FeProps;
    Log("flipemu: dxgi GetProcAddress patched %d", n);
}
