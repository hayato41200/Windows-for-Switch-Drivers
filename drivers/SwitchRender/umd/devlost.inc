/* devlost.inc - 0.72.0: a GPU restart takes the work of every program away (switchgpu answers "lost", NVK
 * VK_ERROR_DEVICE_LOST, DXVK stops submitting). Nobody told the runtime: dwm.exe waited for ever and the
 * screens stood still until a restart (2026-12-29 23:01). Now each program hears D3DDDIERR_DEVICEREMOVED
 * from Map, Flush, queries and Present and makes a new device, as after a TDR on a PC.
 * dwm.exe also has a guard: if there is no new device that presents 15 s after the loss, the process ends
 * itself and winlogon starts a new one (the same as the watcher's dwm-restart).
 * Test without a GPU hang: write C:\Users\Public\swrumd-testlost.txt (counts for 10 s after it was written):
 * dwm.exe takes its devices for lost. swrumd-nolost.txt turns all of this off. */
#define SWR_REMOVED ((HRESULT)0x88760870)      /* D3DDDIERR_DEVICEREMOVED */
#define LW_MAX 8
static struct {
    SRWLOCK L;
    SWR_DEV *D[LW_MAX];
    HANDLE Thread;
    DWORD LostAt;                 /* 0 = no loss being watched */
    LONG PresAtNew;               /* g_kmPresents when the newest device was made */
    BOOL NewDev;                  /* a device was made after the loss */
} g_lw = { SRWLOCK_INIT };
static int g_lwOff = -1;
static LONG g_kmPresents;   /* presentbridge.inc */

static BOOL DevLost(SWR_DEV *d)
{
    if (!d || !d->Dev) return FALSE;
    if (d->Lost) return TRUE;
#ifdef SWR_TESTDIR   /* test builds only: the first device is lost after 200 questions */
    {
        static SWR_DEV *first; static int n;
        if (!first) first = d;
        if (d == first && ++n == 200 && GetEnvironmentVariableA("SWR_TESTLOST", NULL, 0)) { d->Lost = 1; return TRUE; }
    }
#endif
    if (SUCCEEDED(ID3D11Device_GetDeviceRemovedReason(d->Dev))) return FALSE;
    if (g_lwOff < 0) g_lwOff = TestFile("C:\\Users\\Public\\swrumd-nolost.txt") != INVALID_FILE_ATTRIBUTES;
    if (g_lwOff) return FALSE;
    if (!InterlockedExchange(&d->Lost, 1)) Log("bridge: device %p LOST (the GPU was restarted)", (void *)d->Dev);
    return TRUE;
}

/* TRUE = told the runtime that the device is gone */
static BOOL DevLostTell(SWR_DEV *d, const char *where)
{
    if (!DevLost(d)) return FALSE;
    if (InterlockedExchange(&d->Lost, 2) != 2) Log("bridge: device removed, told in %s", where);
    if (d->Cb && d->Cb->pfnSetErrorCb) d->Cb->pfnSetErrorCb(d->RtCore, SWR_REMOVED);
    return TRUE;
}

static BOOL LwTestAsked(void)
{
    WIN32_FILE_ATTRIBUTE_DATA a;
    FILETIME n;
    ULONGLONG t0, t1;
    if (!GetFileAttributesExA("C:\\Users\\Public\\swrumd-testlost.txt", GetFileExInfoStandard, &a)) return FALSE;
    GetSystemTimeAsFileTime(&n);
    t0 = ((ULONGLONG)a.ftLastWriteTime.dwHighDateTime << 32) | a.ftLastWriteTime.dwLowDateTime;
    t1 = ((ULONGLONG)n.dwHighDateTime << 32) | n.dwLowDateTime;
    return t1 >= t0 && t1 - t0 < 100000000ull;
}

static DWORD WINAPI LwThread(LPVOID p)
{
    BOOL tested = FALSE;
    (void)p;
    for (;;) {
        BOOL lost = FALSE, ask;
        int i;
        Sleep(2000);
        ask = !tested && LwTestAsked();
        if (ask) { tested = TRUE; Log("device loss: TEST, all devices of dwm.exe count as lost"); }
        AcquireSRWLockShared(&g_lw.L);
        for (i = 0; i < LW_MAX; i++) {
            if (!g_lw.D[i]) continue;
            if (ask) InterlockedCompareExchange(&g_lw.D[i]->Lost, 1, 0);
            if (DevLost(g_lw.D[i])) lost = TRUE;
        }
        ReleaseSRWLockShared(&g_lw.L);
        if (!g_lw.LostAt) {
            /* once per loss: a device DWM keeps although it is lost must not start this again */
            if (lost && !g_lw.NewDev) { g_lw.LostAt = GetTickCount() | 1; Log("device loss: watching whether dwm.exe comes back"); }
            if (!lost) g_lw.NewDev = FALSE;
            continue;
        }
        if (g_lw.NewDev && g_kmPresents > g_lw.PresAtNew + 2) {
            Log("device loss: dwm.exe presents again after %lu ms", GetTickCount() - g_lw.LostAt);
            g_lw.LostAt = 0;
        } else if (GetTickCount() - g_lw.LostAt > 15000) {
            Log("device loss: dwm.exe did not come back, it starts again");
            TerminateProcess(GetCurrentProcess(), 0xE0000071);
        }
    }
    return 0;
}

static void LwAdd(SWR_DEV *d)
{
    int i;
    BOOL lost = FALSE;
    if (lstrcmpiA(g_exe, "dwm.exe") != 0) return;
    AcquireSRWLockExclusive(&g_lw.L);
    for (i = 0; i < LW_MAX; i++) if (!g_lw.D[i]) { g_lw.D[i] = d; break; }
    /* also when DWM was faster than the thread and still holds the old device */
    for (i = 0; i < LW_MAX; i++) if (g_lw.D[i] && g_lw.D[i] != d && g_lw.D[i]->Lost) lost = TRUE;
    if (g_lw.LostAt || lost) { g_lw.PresAtNew = g_kmPresents; g_lw.NewDev = TRUE; }
    if (!g_lw.Thread) {
        HMODULE m;
        if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN, (LPCSTR)(ULONG_PTR)LwThread, &m))
            g_lw.Thread = CreateThread(NULL, 0, LwThread, NULL, 0, NULL);
    }
    ReleaseSRWLockExclusive(&g_lw.L);
}
static void LwRemove(SWR_DEV *d)
{
    int i;
    AcquireSRWLockExclusive(&g_lw.L);
    for (i = 0; i < LW_MAX; i++) if (g_lw.D[i] == d) g_lw.D[i] = NULL;
    ReleaseSRWLockExclusive(&g_lw.L);
}
