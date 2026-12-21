/*
 * switchjoysvc - registers a Joy-Con with Windows' Bluetooth when it is put on the rail, as the console does.
 *
 * switchjoy.sys talks to the Joy-Con and stores the link key; this service decides when, and does what needs
 * user mode: Windows' own notes on the device, the restart of the radio (BTHPORT reads the keys at its start
 * only) and the first start of the HID part.
 *
 *   HKLM\SYSTEM\CurrentControlSet\Services\switchjoy\Parameters
 *     AutoPair      1 (or missing) = register by itself, 0 = never write to a Joy-Con
 *     WirelessPad   1 (or missing) = a wireless Joy-Con is part of the gamepad
 *     WirelessIdleSec   a wireless Joy-Con not used for so long is turned off (missing = 300, 0 = never)
 *     L_/R_...      the record of the driver; Pair, Link = requests to it (1 left, 2 right)
 *   HKLM\SOFTWARE\SwitchWOA\JoyCon      for the control center (everybody may read it)
 *     Seq, Event0..7   ring of events: side << 8 | EV_...; Busy = 1 while registering
 *     Step             where the last registration got to (for logs)
 *     L_Pending ...    1 = the key is stored, the rest was not finished
 * The key itself is never read here.
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <initguid.h>
#include <cfgmgr32.h>
#include <bluetoothapis.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include "pattern.h"

#define PARAMS L"SYSTEM\\CurrentControlSet\\Services\\switchjoy\\Parameters"
#define STATE  L"SOFTWARE\\SwitchWOA\\JoyCon"
#define BTDEV  L"SYSTEM\\CurrentControlSet\\Services\\BTHPORT\\Parameters\\Devices\\"
#define RADIO  L"SWOA\\BTH_UART_H4\\0"
#define NAME   L"switchjoysvc"

enum { EV_BUSY = 1, EV_DONE = 2, EV_FAILED = 3 };

static SERVICE_STATUS_HANDLE StatusHandle;
static HANDLE Stop;

static DWORD Get(const wchar_t *Path, const wchar_t *Name, DWORD Default)
{
    DWORD v = 0, size = sizeof(v);
    return RegGetValueW(HKEY_LOCAL_MACHINE, Path, Name, RRF_RT_REG_DWORD, NULL, &v, &size) == ERROR_SUCCESS ? v : Default;
}

static void Set(const wchar_t *Path, const wchar_t *Name, DWORD Value)
{
    RegSetKeyValueW(HKEY_LOCAL_MACHINE, Path, Name, REG_DWORD, &Value, sizeof(Value));
}

static DWORD Side(int I, const wchar_t *Name)
{
    wchar_t n[40];
    swprintf_s(n, 40, L"%c_%s", I == 0 ? L'L' : L'R', Name);
    return Get(PARAMS, n, 0);
}

static DWORD Pending(int I) { return Get(STATE, I == 0 ? L"L_Pending" : L"R_Pending", 0); }
static void SetPending(int I, DWORD V) { Set(STATE, I == 0 ? L"L_Pending" : L"R_Pending", V); }

/* %ProgramData%\SwitchWOA\joycon-service.log: times and steps, no address and no key */
static void Note(const char *Format, ...)
{
    wchar_t path[MAX_PATH];
    char line[256];
    SYSTEMTIME t;
    HANDLE f;
    DWORD n;
    int k;
    va_list args;
    if (GetEnvironmentVariableW(L"ProgramData", path, MAX_PATH - 40) == 0) return;
    wcscat_s(path, MAX_PATH, L"\\SwitchWOA");
    CreateDirectoryW(path, NULL);
    wcscat_s(path, MAX_PATH, L"\\joycon-service.log");
    f = CreateFileW(path, FILE_APPEND_DATA, FILE_SHARE_READ, NULL, OPEN_ALWAYS, 0, NULL);
    if (f == INVALID_HANDLE_VALUE) return;
    if (GetFileSize(f, NULL) > 65536u) {        /* start over */
        CloseHandle(f);
        f = CreateFileW(path, GENERIC_WRITE, FILE_SHARE_READ, NULL, CREATE_ALWAYS, 0, NULL);
        if (f == INVALID_HANDLE_VALUE) return;
    }
    GetLocalTime(&t);
    k = sprintf_s(line, sizeof(line), "%04u-%02u-%02u %02u:%02u:%02u.%03u ", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond, t.wMilliseconds);
    va_start(args, Format);
    k += vsprintf_s(line + k, sizeof(line) - (size_t)k - 2, Format, args);
    va_end(args);
    line[k++] = '\r';
    line[k++] = '\n';
    WriteFile(f, line, (DWORD)k, &n, NULL);
    CloseHandle(f);
}

static void Step(DWORD V) { Set(STATE, L"Step", V); Note("step %u", V); }

static void Event(int I, int Kind)
{
    const DWORD seq = Get(STATE, L"Seq", 0);
    wchar_t n[16];
    swprintf_s(n, 16, L"Event%u", seq % 8u);
    Set(STATE, n, ((DWORD)I << 8) | (DWORD)Kind);
    Set(STATE, L"Seq", seq + 1u);
}

/* FALSE = the service is stopping */
static BOOL Sleep2(DWORD Ms) { return WaitForSingleObject(Stop, Ms) == WAIT_TIMEOUT; }

static BOOL RadioPresent(void)
{
    BLUETOOTH_FIND_RADIO_PARAMS p = { sizeof(p) };
    HANDLE radio = NULL;
    HBLUETOOTH_RADIO_FIND f = BluetoothFindFirstRadio(&p, &radio);
    if (f == NULL) return FALSE;
    CloseHandle(radio);
    BluetoothFindRadioClose(f);
    return TRUE;
}

static BOOL RestartDevice(const wchar_t *Id)
{
    wchar_t exe[MAX_PATH], cmd[700];
    STARTUPINFOW si = { sizeof(si) };
    PROCESS_INFORMATION pi;
    DWORD code = 1;
    GetSystemDirectoryW(exe, MAX_PATH);
    wcscat_s(exe, MAX_PATH, L"\\pnputil.exe");
    swprintf_s(cmd, 700, L"\"%s\" /restart-device \"%s\"", exe, Id);
    if (!CreateProcessW(exe, cmd, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi)) return FALSE;
    if (WaitForSingleObject(pi.hProcess, 60000) == WAIT_OBJECT_0) GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return code == 0;
}

/* Windows' notes on the device. Services = the cached services only: they go away with the restart of the radio. */
static LSTATUS WriteNotes(int I, const wchar_t *Mac, const wchar_t *Radio, BOOL Services)
{
    wchar_t root[128], path[300];
    LSTATUS first = ERROR_SUCCESS;
    ULONG k;
    swprintf_s(root, 128, BTDEV L"%s", Mac);
    for (k = 0; k < ARRAYSIZE(Pattern); ++k) {
        const BTNOTE *p = &Pattern[k];
        const BOOL cached = wcsstr(p->Key, L"CachedServices") != NULL;
        const wchar_t *at = wcschr(p->Key, L'@');
        BYTE data[600];
        DWORD i;
        LSTATUS s;
        if (Services && !cached) continue;
        if (at != NULL) swprintf_s(path, 300, L"%s\\%.*s%s%s", root, (int)(at - p->Key), p->Key, Radio, at + 1);
        else swprintf_s(path, 300, p->Key[0] != 0 ? L"%s\\%s" : L"%s", root, p->Key);
        if (p->Size > sizeof(data)) return ERROR_INSUFFICIENT_BUFFER;
        memcpy(data, p->Data, p->Size);
        if (cached && I == 0) {                 /* the product: attribute 0202 of the PnP record */
            for (i = 0; i + 6u <= p->Size; ++i)
                if (data[i] == 0x09 && data[i + 1] == 0x02 && data[i + 2] == 0x02 && data[i + 3] == 0x09 && data[i + 4] == 0x20 && data[i + 5] == 0x07) data[i + 5] = 0x06;
        }
        s = RegSetKeyValueW(HKEY_LOCAL_MACHINE, path, p->Name, p->Type, data, p->Size);
        if (s != ERROR_SUCCESS && first == ERROR_SUCCESS) first = s;
    }
    if (!Services) {
        const char *name = I == 0 ? "Joy-Con (L)" : "Joy-Con (R)";
        FILETIME now;
        ULONG u;
        static const struct { const wchar_t *Id; const char *Text; } text[] = {
            { L"{00001000-0000-1000-8000-00805f9b34fb}", "Wireless Gamepad" },
            { L"{00001124-0000-1000-8000-00805f9b34fb}", "Wireless Gamepad" },
            { L"{00001200-0000-1000-8000-00805f9b34fb}", "Wireless Gamepad PnP Server" } };
        GetSystemTimeAsFileTime(&now);
        RegSetKeyValueW(HKEY_LOCAL_MACHINE, root, L"Name", REG_BINARY, name, 12);
        RegSetKeyValueW(HKEY_LOCAL_MACHINE, root, L"LastSeen", REG_QWORD, &now, 8);
        RegSetKeyValueW(HKEY_LOCAL_MACHINE, root, L"LastConnected", REG_QWORD, &now, 8);
        Set(root, L"PID", I == 0 ? 0x2006 : 0x2007);
        for (u = 0; u < ARRAYSIZE(text); ++u) {
            BYTE t[256] = { 0 };
            memcpy(t, text[u].Text, strlen(text[u].Text));
            swprintf_s(path, 300, L"%s\\ServicesFor%s\\%s\\C00000000", root, Radio, text[u].Id);
            RegSetKeyValueW(HKEY_LOCAL_MACHINE, path, L"PriLangServiceName", REG_BINARY, t, sizeof(t));
        }
    }
    return first;
}

/* The HID part of this Joy-Con: BTHENUM\{00001124-...}_VID&..._PID&...\...&<address>_C00000000 */
static BOOL FindHid(const wchar_t *Mac, wchar_t *Id, ULONG Count)
{
    ULONG size = 0;
    wchar_t *list, *p, up[16];
    BOOL found = FALSE;
    const ULONG flags = CM_GETIDLIST_FILTER_ENUMERATOR | CM_GETIDLIST_FILTER_PRESENT;
    if (CM_Get_Device_ID_List_SizeW(&size, L"BTHENUM", flags) != CR_SUCCESS || size < 2) return FALSE;
    size += 1024;
    list = calloc(size, sizeof(wchar_t));
    if (list == NULL) return FALSE;
    wcscpy_s(up, 16, Mac);
    _wcsupr_s(up, 16);
    if (CM_Get_Device_ID_ListW(L"BTHENUM", list, size, flags) == CR_SUCCESS)
        for (p = list; *p != 0 && !found; p += wcslen(p) + 1) {
            _wcsupr_s(p, wcslen(p) + 1);
            if (wcsstr(p, L"{00001124") != NULL && wcsstr(p, up) != NULL && wcslen(p) < Count) { wcscpy_s(Id, Count, p); found = TRUE; }
        }
    free(list);
    return found;
}

/* The HID part of this Joy-Con runs without a problem? */
static BOOL HidRuns(const wchar_t *Id, ULONG *Status, ULONG *Problem)
{
    DEVINST node;
    *Status = *Problem = 0;
    if (CM_Locate_DevNodeW(&node, (DEVINSTID_W)Id, CM_LOCATE_DEVNODE_NORMAL) != CR_SUCCESS || CM_Get_DevNode_Status(Status, Problem, node, 0) != CR_SUCCESS) return FALSE;
    return (*Status & DN_HAS_PROBLEM) == 0 && (*Status & DN_STARTED) != 0;
}

/* The key is in Windows. Everything after it; may be done again. 0 = done, else the step that failed.
 *
 * HidBth makes the very first connection to a device itself, for 30 s, and deletes the pairing when that fails
 * (a Joy-Con on the rail does not answer). A device it has been connected to before may be away. So these two
 * marks have to be there before its first start: they are set the moment the device shows up, while Windows
 * still looks for its driver. Set later (0.4.0) the first try was running already and took the pairing along. */
static DWORD Finish(int I, const wchar_t *Mac, const wchar_t *Radio)
{
    wchar_t id[400], path[512], notes[200];
    ULONG problem = 0, status = 0;
    ULONGLONG start, seen;
    Step(20);
    if (WriteNotes(I, Mac, Radio, FALSE) != ERROR_SUCCESS) return 20;
    Step(21);
    if (!RestartDevice(RADIO)) return 21;
    Step(22);
    swprintf_s(notes, 200, BTDEV L"%s\\CachedServices", Mac);
    start = GetTickCount64();
    while (!FindHid(Mac, id, ARRAYSIZE(id))) {
        HKEY k;
        /* the start of the radio removes them */
        if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, notes, 0, KEY_READ, &k) == ERROR_SUCCESS) RegCloseKey(k);
        else WriteNotes(I, Mac, Radio, TRUE);
        if (GetTickCount64() - start > 30000 || !Sleep2(20)) return 22;
    }
    seen = GetTickCount64();
    swprintf_s(path, 512, L"SYSTEM\\CurrentControlSet\\Enum\\%s\\Device Parameters", id);
    Set(path, L"VirtuallyCabled", 1);
    Set(path, L"ConnectionAuthenticated", 1);
    HidRuns(id, &status, &problem);
    Note("device after %u ms, marked in %u ms, status %08lx problem %lu", (unsigned)(seen - start), (unsigned)(GetTickCount64() - seen), status, problem);
    Step(23);
    if (WriteNotes(I, Mac, Radio, TRUE) != ERROR_SUCCESS || Get(path, L"VirtuallyCabled", 0) != 1) return 23;
    while (!HidRuns(id, &status, &problem) && GetTickCount64() - seen < 15000) if (!Sleep2(250)) return 23;
    Note("device runs %d after %u ms, status %08lx problem %lu", HidRuns(id, &status, &problem), (unsigned)(GetTickCount64() - seen), status, problem);
    Step(24);
    if (!HidRuns(id, &status, &problem)) {      /* started without the services: once more */
        WriteNotes(I, Mac, Radio, TRUE);
        RestartDevice(id);
        if (!Sleep2(4000)) return 24;
        Note("restarted: runs %d, status %08lx problem %lu", HidRuns(id, &status, &problem), status, problem);
        if (!HidRuns(id, &status, &problem)) return 24;
    }
    if (Get(path, L"VirtuallyCabled", 0) != 1) { Note("the mark is gone"); return 24; }
    Step(25);
    return 0;
}

static BOOL Address(int I, wchar_t *Mac, wchar_t *Radio)
{
    const DWORD high = Side(I, L"MacHigh"), low = Side(I, L"MacLow"), own = Get(L"SYSTEM\\CurrentControlSet\\Services\\switchbt\\Parameters", L"AddressSuffix", 0xFFFFFFFFu);
    if ((high == 0 && low == 0) || own == 0xFFFFFFFFu) return FALSE;
    swprintf_s(Mac, 16, L"%06x%06x", high & 0xFFFFFFu, low & 0xFFFFFFu);
    swprintf_s(Radio, 16, L"98b6e9%06x", own & 0xFFFFFFu);
    return TRUE;
}

#include "wireless.h"

/* Which Joy-Cons are connected wirelessly now: 1 left, 2 right (Windows is asked, nothing is sent). */
static DWORD WirelessNow(void)
{
    BLUETOOTH_DEVICE_SEARCH_PARAMS s = { sizeof(s) };
    BLUETOOTH_DEVICE_INFO d = { sizeof(d) };
    HBLUETOOTH_DEVICE_FIND f;
    DWORD on = 0;
    s.fReturnConnected = TRUE;
    f = BluetoothFindFirstDevice(&s, &d);
    if (f == NULL) return 0;
    do {
        if (d.fConnected && wcscmp(d.szName, L"Joy-Con (L)") == 0) on |= 1u;
        if (d.fConnected && wcscmp(d.szName, L"Joy-Con (R)") == 0) on |= 2u;
        d.dwSize = sizeof(d);
    } while (BluetoothFindNextDevice(f, &d));
    BluetoothFindDeviceClose(f);
    return on;
}

static DWORD Register(int I)
{
    const DWORD check = Side(I, L"KeyCheck"), bit = 1u << I;
    wchar_t mac[16], radio[16], n[24];
    DWORD left, r;
    int i;
    if (!Address(I, mac, radio)) return 1;
    swprintf_s(n, 24, L"%c_LinkStatus", I == 0 ? L'L' : L'R');
    if (check == 0 || check == 4) {             /* not registered here: a new entry in the Joy-Con */
        Step(10);
        Set(PARAMS, I == 0 ? L"L_PairStatus" : L"R_PairStatus", 0);
        Set(PARAMS, n, 0);
        Set(PARAMS, L"Pair", bit);
        for (i = 0; i < 40; ++i) {
            if (!Sleep2(500)) return 10;
            if (i >= 4 && Get(PARAMS, L"Pair", 0) == 0 && Side(I, L"PairStatus") != 0) break;
        }
        if (Side(I, L"PairStatus") != 1) return 10;
    } else {                                    /* Windows forgot it; the Joy-Con did not */
        Step(11);
        Set(PARAMS, n, 0);
        Set(PARAMS, L"Link", bit);
    }
    Step(12);
    for (i = 0; i < 40; ++i) {
        if (!Sleep2(500)) return 12;
        if (i >= 4 && Get(PARAMS, L"Link", 0) == 0 && Side(I, L"LinkStatus") != 0) break;
    }
    left = Side(I, L"LinkStatus");
    if (left != 1 && left != 2) return 12;
    SetPending(I, 1);
    r = Finish(I, mac, radio);
    if (r != 0) return r;
    /* Still there? 1 = Windows had deleted it (stored again now, so once more from there). */
    Set(PARAMS, n, 0);
    Set(PARAMS, L"Link", bit);
    for (i = 0; i < 20; ++i) {
        if (!Sleep2(500)) return 26;
        if (i >= 4 && Get(PARAMS, L"Link", 0) == 0 && Side(I, L"LinkStatus") != 0) break;
    }
    if (Side(I, L"LinkStatus") == 1) {
        r = Finish(I, mac, radio);
        if (r != 0) return r;
    }
    SetPending(I, 0);
    Step(30);
    return 0;
}

static void Work(void)
{
    /* per side: seconds connected in a row, tries for this attachment, attachment that is dealt with */
    int stable[2] = { 0, 0 }, tries[2] = { 0, 0 }, away[2] = { 0, 0 }, later[2] = { 0, 0 };
    BOOL done[2] = { FALSE, FALSE };
    DWORD wireless = 0xFFFFFFFFu;
    Set(STATE, L"Busy", 0);
    while (Sleep2(500)) {
        const DWORD on = WirelessNow();
        static BOOL odd;
        int i;
        InterlockedExchange(&AirMask, (LONG)on);
        if (on != wireless) { Set(PARAMS, L"Wireless", on); wireless = on; Note("wireless %lu", on); }
        odd = !odd;
        if (odd) continue;                      /* the rest once a second */
        for (i = 0; i < 2; ++i) {
            DWORD check, r;
            if (later[i] > 0 && --later[i] == 0) {      /* did it last? Windows gives up on a device after 30 s */
                wchar_t mac[16], radio[16], path[200];
                HKEY k;
                BOOL there = FALSE;
                if (Address(i, mac, radio)) {
                    swprintf_s(path, 200, BTDEV L"%s\\ServicesFor%s", mac, radio);
                    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, path, 0, KEY_READ, &k) == ERROR_SUCCESS) { there = TRUE; RegCloseKey(k); }
                }
                Note("side %d: 45 s later the registration is %s", i, there ? "there" : "GONE");
                Set(STATE, L"Lasted", there);
                if (!there && ++tries[i] < 3) { done[i] = FALSE; SetPending(i, 1); }
            }
            if (Side(i, L"Connected") != 1) {
                stable[i] = 0;
                if (++away[i] >= 3 && Side(i, L"Detected") == 0) { done[i] = FALSE; tries[i] = 0; }
                continue;
            }
            away[i] = 0;
            if (++stable[i] < 4 || done[i] || Side(i, L"PairingKnown") != 1) continue;
            if (Get(PARAMS, L"AutoPair", 1) == 0) continue;
            check = Side(i, L"KeyCheck");
            if ((check == 2 || check == 3) && Pending(i) == 0) { done[i] = TRUE; continue; }
            if (!RadioPresent()) continue;      /* Bluetooth is off: nothing is written, tried again when it is on */
            Set(STATE, L"Busy", 1);
            Event(i, EV_BUSY);
            Note("side %d: key check %lu, pending %lu", i, check, Pending(i));
            AirWait(TRUE);
            r = Register(i);
            AirWait(FALSE);
            Note("side %d: result %lu", i, r);
            Set(STATE, L"LastError", r);
            Set(STATE, L"Busy", 0);
            if (r == 0) { done[i] = TRUE; later[i] = 45; Event(i, EV_DONE); }
            else if (++tries[i] >= 3) { done[i] = TRUE; Event(i, EV_FAILED); }
            stable[i] = 0;
        }
    }
}

static DWORD WINAPI Control(DWORD Code, DWORD Type, void *Data, void *Context)
{
    (void)Type; (void)Data; (void)Context;
    if (Code == SERVICE_CONTROL_STOP || Code == SERVICE_CONTROL_SHUTDOWN) {
        SERVICE_STATUS s = { SERVICE_WIN32_OWN_PROCESS, SERVICE_STOP_PENDING, 0, 0, 0, 0, 70000 };
        SetServiceStatus(StatusHandle, &s);
        SetEvent(Stop);
        return NO_ERROR;
    }
    return Code == SERVICE_CONTROL_INTERROGATE ? NO_ERROR : ERROR_CALL_NOT_IMPLEMENTED;
}

static void WINAPI ServiceMain(DWORD Count, LPWSTR *Args)
{
    SERVICE_STATUS s = { SERVICE_WIN32_OWN_PROCESS, SERVICE_RUNNING, SERVICE_ACCEPT_STOP | SERVICE_ACCEPT_SHUTDOWN, 0, 0, 0, 0 };
    HANDLE air[2];
    int i;
    (void)Count; (void)Args;
    StatusHandle = RegisterServiceCtrlHandlerExW(NAME, Control, NULL);
    if (StatusHandle == NULL) return;
    SetServiceStatus(StatusHandle, &s);
    Set(STATE, L"ServiceVersion", 0x00000600);
    Note("service 0.6.0");
    for (i = 0; i < 2; ++i) air[i] = CreateThread(NULL, 0, AirThread, (void *)(INT_PTR)i, 0, NULL);
    Work();
    for (i = 0; i < 2; ++i) if (air[i] != NULL) { WaitForSingleObject(air[i], 5000); CloseHandle(air[i]); }
    Set(PARAMS, L"Wireless", 0);
    s.dwCurrentState = SERVICE_STOPPED;
    s.dwControlsAccepted = 0;
    SetServiceStatus(StatusHandle, &s);
}

int wmain(void)
{
    const SERVICE_TABLE_ENTRYW table[] = { { (LPWSTR)NAME, ServiceMain }, { NULL, NULL } };
    Stop = CreateEventW(NULL, TRUE, FALSE, NULL);
    return Stop != NULL && StartServiceCtrlDispatcherW(table) ? 0 : 1;
}
