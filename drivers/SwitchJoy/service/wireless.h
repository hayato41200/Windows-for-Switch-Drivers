/*
 * A wireless Joy-Con as part of the gamepad of switchjoy.sys: one thread per side reads its HID reports, sets it
 * up as the console does (full reports, calibration, vibration, player light) and hands every report to the driver,
 * which merges it with what is on the rails. The answer of the driver carries the vibration.
 */
#include <hidsdi.h>

DEFINE_GUID(FeedGuid, 0x5C0E3A52, 0x7F0B, 0x4C5E, 0x9A, 0x41, 0x5B, 0x2D, 0x57, 0x4A, 0x4F, 0x59);
#define SWJOY_FEED 0x0022A400u
typedef struct { UCHAR Side, Start, Length, Unused; UCHAR Report[49]; } FEED_IN;
typedef struct { ULONG Motors; UCHAR Rumble[4]; } FEED_OUT;

static volatile LONG AirMask, AirHold, AirOpen[2];      /* connected now; keep away (the radio restarts); handles open */

/* First interface of the class whose path contains the text (NULL = any). */
static HANDLE OpenInterface(const GUID *Class, const wchar_t *Text, DWORD Flags)
{
    ULONG size = 0;
    wchar_t *list, *p, low[400];
    HANDLE h = INVALID_HANDLE_VALUE;
    if (CM_Get_Device_Interface_List_SizeW(&size, (LPGUID)Class, NULL, CM_GET_DEVICE_INTERFACE_LIST_PRESENT) != CR_SUCCESS || size < 2) return h;
    size += 1024;
    list = calloc(size, sizeof(wchar_t));
    if (list == NULL) return h;
    if (CM_Get_Device_Interface_ListW((LPGUID)Class, NULL, list, size, CM_GET_DEVICE_INTERFACE_LIST_PRESENT) == CR_SUCCESS)
        for (p = list; *p != 0 && h == INVALID_HANDLE_VALUE; p += wcslen(p) + 1) {
            if (wcslen(p) >= ARRAYSIZE(low)) continue;
            wcscpy_s(low, ARRAYSIZE(low), p);
            _wcslwr_s(low, ARRAYSIZE(low));
            if (Text == NULL || (wcsstr(low, L"{00001124") != NULL && wcsstr(low, Text) != NULL))
                h = CreateFileW(p, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, Flags, NULL);
        }
    free(list);
    return h;
}

typedef struct { HANDLE Hid, WriteEvent; USHORT OutLength; UCHAR Counter; ULONG Failed, Slowest; } AIR;

static BOOL AirWrite(AIR *A, const UCHAR *Data, ULONG Length)
{
    UCHAR b[256] = { 0 };
    OVERLAPPED o = { 0 };
    DWORD n = 0;
    BOOL ok;
    const ULONGLONG t = GetTickCount64();
    if (Length > A->OutLength || A->OutLength > sizeof(b)) return FALSE;
    memcpy(b, Data, Length);
    o.hEvent = A->WriteEvent;
    ok = WriteFile(A->Hid, b, A->OutLength, NULL, &o) || GetLastError() == ERROR_IO_PENDING;
    if (ok) {
        if (WaitForSingleObject(A->WriteEvent, 500) != WAIT_OBJECT_0) CancelIoEx(A->Hid, &o);
        ok = GetOverlappedResult(A->Hid, &o, &n, TRUE);
    }
    A->Slowest = max(A->Slowest, (ULONG)(GetTickCount64() - t));
    A->Failed = ok ? 0 : A->Failed + 1;
    return ok;
}

static void AirCommand(AIR *A, UCHAR Sub, const UCHAR *Data, ULONG Length)
{
    UCHAR p[11 + 8] = { 0x01, 0, 0x00, 0x01, 0x40, 0x40, 0x00, 0x01, 0x40, 0x40 };
    p[1] = A->Counter++ & 0x0F;
    p[10] = Sub;
    memcpy(p + 11, Data, Length);
    AirWrite(A, p, 11 + Length);
}

/* A button, or a stick that moved by more than a drift: the Joy-Con is in use. */
static BOOL AirUsed(int I, const UCHAR *B, USHORT *Rest, ULONG *Buttons)
{
    const UCHAR *s = B + (I == 0 ? 6 : 9);
    const USHORT v[2] = { (USHORT)(s[0] | ((s[1] & 0x0F) << 8)), (USHORT)((s[1] >> 4) | (s[2] << 4)) };
    const ULONG b = B[3] | ((ULONG)B[4] << 8) | ((ULONG)B[5] << 16);
    BOOL used = b != *Buttons;
    int k;
    *Buttons = b;
    for (k = 0; k < 2; ++k) if (abs((int)v[k] - (int)Rest[k]) > 0x80) { Rest[k] = v[k]; used = TRUE; }
    return used;
}

static void AirRun(int I, HANDLE Hid, HANDLE Driver, const HIDP_CAPS *Caps)
{
    static const struct { UCHAR Sub, Length, Data[5]; } setup[] = {
        { 0x03, 1, { 0x30 } },                          /* full reports, 60 a second */
        { 0x10, 5, { 0x3D, 0x60, 0, 0, 0x12 } },        /* stick calibration: factory, the user's */
        { 0x10, 5, { 0x10, 0x80, 0, 0, 0x16 } },
        { 0x48, 1, { 0x01 } },                          /* vibration on */
        { 0x30, 1, { 0x01 } } };                        /* light 1; they blink without this */
    AIR a = { Hid, CreateEventW(NULL, TRUE, FALSE, NULL), Caps->OutputReportByteLength, 0, 0, 0 };
    HANDLE read = CreateEventW(NULL, TRUE, FALSE, NULL), wait[2] = { Stop, read };
    const ULONG length = Caps->InputReportByteLength;
    UCHAR *b = calloc(1, length);
    OVERLAPPED o = { 0 };
    ULONG step = 0, tries = 0, reports = 0, gap = 0, motors = 0, quiet = 0;
    const ULONGLONG begin = GetTickCount64();
    ULONGLONG last = begin, next = begin, rumble = 0;
    ULONGLONG used = begin, asked = begin;
    ULONG buttons = 0;
    USHORT rest[2] = { 0, 0 };
    BOOL start = TRUE, pending = FALSE;
    const char *why = "stop";
    o.hEvent = read;
    while (b != NULL && a.WriteEvent != NULL && read != NULL) {
        ULONGLONG now = GetTickCount64();
        DWORD n = 0, w;
        if (AirHold) { why = "radio restart"; break; }
        if ((AirMask >> I & 1) == 0 && now - last > 500) { why = "disconnected"; break; }
        if (a.Failed >= 5) { why = "writes fail"; break; }
        if (!pending) {
            ResetEvent(read);
            if (!ReadFile(Hid, b, length, NULL, &o) && GetLastError() != ERROR_IO_PENDING) { why = "reads fail"; break; }
            pending = TRUE;
        }
        if (step < ARRAYSIZE(setup) && now >= next) {
            if (tries++ >= 10) { Note("wireless %d: no answer to %02x", I, setup[step].Sub); step++; tries = 0; continue; }
            AirCommand(&a, setup[step].Sub, setup[step].Data, setup[step].Length);
            next = GetTickCount64() + 200;
        }
        w = WaitForMultipleObjects(2, wait, FALSE, 50);
        if (w == WAIT_OBJECT_0) break;
        now = GetTickCount64();
        if (w == WAIT_TIMEOUT) {
            if (now - last > 3000 && step == ARRAYSIZE(setup)) { step = tries = 0; last = now; }        /* it came back: set it up again */
            continue;
        }
        pending = FALSE;
        if (!GetOverlappedResult(Hid, &o, &n, FALSE)) { why = "read ended"; break; }
        if (n < 13) continue;
        if (b[0] == 0x3F) {                             /* the short reports: not set up (any more) */
            if (step != 0 && now >= next) { step = tries = 0; next = now; }
            continue;
        }
        if (b[0] != 0x30 && b[0] != 0x21) continue;
        if (reports != 0) gap = max(gap, (ULONG)(now - last));
        last = now;
        reports++;
        if (AirUsed(I, b, rest, &buttons) || motors != 0) used = now;
        else if (now - used > 5000 && now >= asked) {
            const DWORD limit = Get(PARAMS, L"WirelessIdleSec", 300);
            asked = now + 1000;
            if (limit != 0 && now - used >= (ULONGLONG)limit * 1000) {
                static const UCHAR off = 0;
                Note("wireless %d: not used for %lu s, turned off", I, (ULONG)((now - used) / 1000));
                AirCommand(&a, 0x06, &off, 1);  /* any button wakes it and connects it again */
                asked = now + 10000;            /* time to go */
            }
        }
        if (step < ARRAYSIZE(setup) && b[0] == 0x21 && n >= 20 && b[14] == setup[step].Sub &&
            (b[14] != 0x10 || (b[15] == setup[step].Data[0] && b[16] == setup[step].Data[1]))) {
            tries = 0;
            next = now;
            if (++step == ARRAYSIZE(setup)) Note("wireless %d: ready after %lu ms", I, (ULONG)(now - begin));
        }
        {
            FEED_IN in = { (UCHAR)I, (UCHAR)start, (UCHAR)min(n, sizeof(in.Report)), 0, { 0 } };
            FEED_OUT out = { 0 };
            memcpy(in.Report, b, in.Length);
            if (!DeviceIoControl(Driver, SWJOY_FEED, &in, sizeof(in), &out, sizeof(out), &n, NULL)) { Note("wireless %d: the driver says %lu", I, GetLastError()); why = "driver"; break; }
            start = FALSE;
            if (step == ARRAYSIZE(setup) && (out.Motors != motors || ((out.Motors != 0 || quiet != 0) && now - rumble >= 50))) {
                UCHAR p[10] = { 0x10, 0 };
                p[1] = a.Counter++ & 0x0F;
                memcpy(p + 2, out.Rumble, 4);
                memcpy(p + 6, out.Rumble, 4);
                if (out.Motors != 0) quiet = 3;
                else if (quiet != 0) quiet--;
                motors = out.Motors;
                rumble = now;
                AirWrite(&a, p, sizeof(p));
            }
        }
    }
    if (pending) { DWORD n; CancelIoEx(Hid, &o); GetOverlappedResult(Hid, &o, &n, TRUE); }
    {
        const ULONG ms = (ULONG)(last - begin);
        Note("wireless %d: end (%s), %lu reports in %lu ms, longest gap %lu ms, slowest write %lu ms", I, why, reports, ms, gap, a.Slowest);
    }
    if (read != NULL) CloseHandle(read);
    if (a.WriteEvent != NULL) CloseHandle(a.WriteEvent);
    free(b);
}

static DWORD WINAPI AirThread(void *Context)
{
    const int i = (int)(INT_PTR)Context;
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
    while (Sleep2(100)) {
        HANDLE hid, driver = INVALID_HANDLE_VALUE;
        PHIDP_PREPARSED_DATA data;
        HIDP_CAPS caps = { 0 };
        GUID hidClass;
        if ((AirMask >> i & 1) == 0 || AirHold || Get(PARAMS, L"WirelessPad", 1) == 0) continue;
        InterlockedExchange(&AirOpen[i], 1);
        if (AirHold) { InterlockedExchange(&AirOpen[i], 0); continue; }
        HidD_GetHidGuid(&hidClass);
        hid = OpenInterface(&hidClass, i == 0 ? L"_pid&2006" : L"_pid&2007", FILE_FLAG_OVERLAPPED);
        if (hid != INVALID_HANDLE_VALUE) driver = OpenInterface(&FeedGuid, NULL, 0);
        if (hid != INVALID_HANDLE_VALUE && driver != INVALID_HANDLE_VALUE && HidD_GetPreparsedData(hid, &data)) {
            HidP_GetCaps(data, &caps);
            HidD_FreePreparsedData(data);
            HidD_SetNumInputBuffers(hid, 8);            /* new input matters, not all of it */
            Note("wireless %d: open, in %u out %u", i, caps.InputReportByteLength, caps.OutputReportByteLength);
            if (caps.InputReportByteLength >= 49 && caps.OutputReportByteLength >= 19) AirRun(i, hid, driver, &caps);
        } else Note("wireless %d: cannot open (hid %d, driver %d)", i, hid != INVALID_HANDLE_VALUE, driver != INVALID_HANDLE_VALUE);
        if (driver != INVALID_HANDLE_VALUE) CloseHandle(driver);
        if (hid != INVALID_HANDLE_VALUE) CloseHandle(hid);
        InterlockedExchange(&AirOpen[i], 0);
        if (!Sleep2(1000)) break;
    }
    return 0;
}

/* An open HID handle would keep the radio from restarting. */
static void AirWait(BOOL Hold)
{
    int k;
    InterlockedExchange(&AirHold, Hold);
    for (k = 0; Hold && k < 60 && (AirOpen[0] || AirOpen[1]); ++k) Sleep(50);
}
