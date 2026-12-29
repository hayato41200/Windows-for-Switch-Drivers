/*
 * 1.13.65: what the blue screen says about ended processes (drawing: swd-stoptext.inc).
 *   screen    stop code, for CRITICAL_PROCESS_DIED the image name and exit status of the process, the process the
 *             stop came from, and the last process exits with an error
 *   registry  Parameters\ExitLog: exits with an error in the first 5 minutes (flushed at once); the start before
 *             it is in ExitLogPrev
 */
#include <aux_klib.h>
#include "swd-stoptext.inc"

NTKERNELAPI NTSTATUS PsLookupProcessByProcessId(HANDLE ProcessId, PEPROCESS *Process);
NTKERNELAPI PEPROCESS PsGetThreadProcess(PETHREAD Thread);
typedef PCHAR (NTAPI *PFN_IMAGENAME)(PEPROCESS Process);

#define EXIT_RING 8
typedef struct _SWD_EXIT { ULONG Status, Sec, Pid; char Name[16]; } SWD_EXIT;
static SWD_EXIT gExit[EXIT_RING];
static volatile LONG gExitCount;
static PFN_IMAGENAME gImageName;
static BOOLEAN gStopAux, gExitHook;
static WCHAR gExitLog[600];
static volatile LONG gExitLogBusy;
static ULONG gExitLogLines;

static ULONG StopSeconds(VOID) { return (ULONG)(KeQueryInterruptTime() / 10000000ull); }

static VOID StopName(PEPROCESS P, char *Out)
{
    ULONG i = 0;
    PCHAR n = (P && gImageName) ? gImageName(P) : NULL;
    if (n) for (; i < 15 && n[i]; i++) Out[i] = n[i];
    if (i == 0) Out[i++] = '?';
    Out[i] = 0;
}

static VOID SwdExitNotify(HANDLE ParentId, HANDLE ProcessId, BOOLEAN Create)
{
    PEPROCESS p;
    SWD_EXIT e;
    WCHAR line[64];
    UNREFERENCED_PARAMETER(ParentId);
    if (Create || !NT_SUCCESS(PsLookupProcessByProcessId(ProcessId, &p))) return;
    e.Status = (ULONG)PsGetProcessExitStatus(p);
    e.Sec = StopSeconds();
    e.Pid = (ULONG)(ULONG_PTR)ProcessId;
    StopName(p, e.Name);
    ObDereferenceObject(p);
    /* 0 and small codes are ordinary results; NTSTATUS errors and exceptions have the top bits set */
    if ((e.Status & 0xC0000000u) != 0xC0000000u) return;
    gExit[(ULONG)(InterlockedIncrement(&gExitCount) - 1) % EXIT_RING] = e;
    if (e.Sec > 300 || InterlockedCompareExchange(&gExitLogBusy, 1, 0) != 0) return;
    if (gExitLogLines < 10 && gParamPath.Length &&
        NT_SUCCESS(RtlStringCbPrintfW(line, sizeof(line), L"%u s %S 0x%08X; ", e.Sec, e.Name, e.Status)) &&
        NT_SUCCESS(RtlStringCbCatW(gExitLog, sizeof(gExitLog), line))) {
        gExitLogLines++;
        (VOID)RtlWriteRegistryValue(RTL_REGISTRY_ABSOLUTE, gParamPath.Buffer, L"ExitLog", REG_SZ, gExitLog,
                                    (ULONG)((wcslen(gExitLog) + 1) * sizeof(WCHAR)));
        RegFlushParams();
    }
    InterlockedExchange(&gExitLogBusy, 0);
}

/* DriverEntry, after SwdModeDecide. NewBoot: the first load since Windows started. */
static VOID SwdStopInit(BOOLEAN NewBoot)
{
    UNICODE_STRING n;
    if (NewBoot && gParamPath.Length) {
        /* ExitLog -> ExitLogPrev */
        RTL_QUERY_REGISTRY_TABLE t[2];
        UNICODE_STRING old;
        RtlZeroMemory(t, sizeof(t));
        RtlZeroMemory(gExitLog, sizeof(gExitLog));
        old.Buffer = gExitLog; old.Length = 0; old.MaximumLength = sizeof(gExitLog) - sizeof(WCHAR);
        t[0].Flags = RTL_QUERY_REGISTRY_DIRECT | RTL_QUERY_REGISTRY_TYPECHECK;
        t[0].Name = L"ExitLog";
        t[0].EntryContext = &old;
        t[0].DefaultType = (REG_SZ << RTL_QUERY_REGISTRY_TYPECHECK_SHIFT) | REG_NONE;
        (VOID)RtlQueryRegistryValues(RTL_REGISTRY_ABSOLUTE, gParamPath.Buffer, t, NULL, NULL);
        (VOID)RtlWriteRegistryValue(RTL_REGISTRY_ABSOLUTE, gParamPath.Buffer, L"ExitLogPrev", REG_SZ, gExitLog,
                                    (ULONG)((wcslen(gExitLog) + 1) * sizeof(WCHAR)));
        RtlZeroMemory(gExitLog, sizeof(gExitLog));
        (VOID)RtlWriteRegistryValue(RTL_REGISTRY_ABSOLUTE, gParamPath.Buffer, L"ExitLog", REG_SZ, gExitLog, sizeof(WCHAR));
    }
    RtlInitUnicodeString(&n, L"PsGetProcessImageFileName");
    gImageName = (PFN_IMAGENAME)(ULONG_PTR)MmGetSystemRoutineAddress(&n);
    gStopAux = NT_SUCCESS(AuxKlibInitialize());
    gExitHook = NT_SUCCESS(PsSetCreateProcessNotifyRoutine(SwdExitNotify, FALSE));
}

/* Must run before the driver goes away (unload, or a DriverEntry that fails). */
static VOID SwdStopExit(VOID)
{
    if (gExitHook) { gExitHook = FALSE; (VOID)PsSetCreateProcessNotifyRoutine(SwdExitNotify, TRUE); }
}

/* Blue screen, any IRQL: called after each piece Windows draws, so its own text cannot cover ours for long. */
static VOID SwdStopDraw(PUCHAR Fb, SIZE_T Pitch, UINT W, UINT H)
{
    static char s[5 + EXIT_RING][80];
    static ULONG n;
    ULONG i;
    if (n == 0) {
        KBUGCHECK_DATA b;
        char name[16];
        LONG count = gExitCount;
        RtlZeroMemory(&b, sizeof(b));
        b.BugCheckDataSize = sizeof(b);
        if (gStopAux) (VOID)AuxKlibGetBugCheckData(&b);
        (VOID)RtlStringCbPrintfA(s[n++], sizeof(s[0]), "SWITCHDISPLAY %u.%u.%u STOP 0x%X AT %u S  GPU MODE %u",
                                 SWD_VERSION >> 16, (SWD_VERSION >> 8) & 0xFF, SWD_VERSION & 0xFF, b.BugCheckCode, StopSeconds(), gModeNow);
        if (b.BugCheckCode == 0xEF && b.Parameter1) {
            PEPROCESS p = NULL;
            if (b.Parameter2 == 0) p = (PEPROCESS)b.Parameter1;
            else if (b.Parameter2 == 1) p = PsGetThreadProcess((PETHREAD)b.Parameter1);
            if (p) {
                StopName(p, name);
                (VOID)RtlStringCbPrintfA(s[n++], sizeof(s[0]), "ENDED: %s PID %u EXIT 0x%08X", name,
                                         (ULONG)(ULONG_PTR)PsGetProcessId(p), (ULONG)PsGetProcessExitStatus(p));
            }
        } else {
            (VOID)RtlStringCbPrintfA(s[n++], sizeof(s[0]), "P1 0x%llX P2 0x%llX", (ULONGLONG)b.Parameter1, (ULONGLONG)b.Parameter2);
            (VOID)RtlStringCbPrintfA(s[n++], sizeof(s[0]), "P3 0x%llX P4 0x%llX", (ULONGLONG)b.Parameter3, (ULONGLONG)b.Parameter4);
        }
        StopName(PsGetCurrentProcess(), name);
        (VOID)RtlStringCbPrintfA(s[n++], sizeof(s[0]), "STOPPED BY: %s PID %u", name, (ULONG)(ULONG_PTR)PsGetProcessId(PsGetCurrentProcess()));
        (VOID)RtlStringCbPrintfA(s[n++], sizeof(s[0]), "ERROR EXITS: %d", count);
        for (i = 0; i < EXIT_RING && (LONG)i < count; i++) {
            const SWD_EXIT *e = &gExit[(ULONG)(count - 1 - (LONG)i) % EXIT_RING];
            (VOID)RtlStringCbPrintfA(s[n++], sizeof(s[0]), "%u S %s PID %u 0x%08X", e->Sec, e->Name, e->Pid, e->Status);
        }
    }
    if (H < n * STOP_LINEH) return;
    for (i = 0; i < n; i++) StopTextLine(Fb, Pitch, W, H, H - (n - i) * STOP_LINEH, s[i]);
}
