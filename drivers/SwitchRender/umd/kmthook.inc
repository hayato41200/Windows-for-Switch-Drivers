/* kmthook.inc - W6b diagnostics (swrumd 0.3.0).
 * Logs every D3DKMT* / NtGdiDdDDI* call the D3D runtime makes after OpenAdapter,
 * with its NTSTATUS, by patching the import tables (normal and delay-load) of
 * d3d11.dll, dxgi.dll and d3d10*.dll in the calling process. Every D3DKMT thunk
 * takes one pointer and returns NTSTATUS, so one wrapper shape fits all.
 * Included by swrumd.c. Diagnostics only: remove once the device path works. */

#define KH_SLOTS 96
typedef LONG(APIENTRY *KH_FN)(void *);
static KH_FN g_khOrig[KH_SLOTS];
static char g_khName[KH_SLOTS][48];
static LONG g_khCount;
static volatile LONG g_khLines;
static BOOL g_khDone;

static volatile LONG g_khSkipped;
static void (*g_khProps)(void *p, LONG st);   /* 0.56.1: flipemu.inc fills in DWM's present statistics */
static void KhLog(int i, void *p, LONG st)
{
    /* 0.39.3: D3DKMTGetProperties filled the whole quota in dwm.exe; count it, log the rest */
    if (strcmp(g_khName[i], "D3DKMTGetProperties") == 0) {
        LONG n = InterlockedIncrement(&g_khSkipped);
        if (g_khProps) g_khProps(p, st);
        if (n == 1 || n % 5000 == 0) Log("kmt D3DKMTGetProperties: %ld calls so far (not logged one by one)", n);
        return;
    }
    if (InterlockedIncrement(&g_khLines) > 1500) return;
    if (p && (strcmp(g_khName[i], "D3DKMTQueryAdapterInfo") == 0 || strcmp(g_khName[i], "NtGdiDdDDIQueryAdapterInfo") == 0)) {
        const UINT *q = (const UINT *)p;   /* {D3DKMT_HANDLE hAdapter; KMTQUERYADAPTERINFOTYPE Type; ...} */
        Log("kmt %s type %u size %u -> 0x%08lX", g_khName[i], q[1], *(const UINT *)((const char *)p + 16), (unsigned long)st);
    } else if (p && (strcmp(g_khName[i], "D3DKMTEscape") == 0)) {
        Log("kmt %s -> 0x%08lX", g_khName[i], (unsigned long)st);
    } else {
        Log("kmt %s -> 0x%08lX", g_khName[i], (unsigned long)st);
    }
}

#define KH_W(n) static LONG APIENTRY KhW##n(void *p) { LONG s = g_khOrig[n](p); KhLog(n, p, s); return s; }
KH_W(0) KH_W(1) KH_W(2) KH_W(3) KH_W(4) KH_W(5) KH_W(6) KH_W(7)
KH_W(8) KH_W(9) KH_W(10) KH_W(11) KH_W(12) KH_W(13) KH_W(14) KH_W(15)
KH_W(16) KH_W(17) KH_W(18) KH_W(19) KH_W(20) KH_W(21) KH_W(22) KH_W(23)
KH_W(24) KH_W(25) KH_W(26) KH_W(27) KH_W(28) KH_W(29) KH_W(30) KH_W(31)
KH_W(32) KH_W(33) KH_W(34) KH_W(35) KH_W(36) KH_W(37) KH_W(38) KH_W(39)
KH_W(40) KH_W(41) KH_W(42) KH_W(43) KH_W(44) KH_W(45) KH_W(46) KH_W(47)
KH_W(48) KH_W(49) KH_W(50) KH_W(51) KH_W(52) KH_W(53) KH_W(54) KH_W(55)
KH_W(56) KH_W(57) KH_W(58) KH_W(59) KH_W(60) KH_W(61) KH_W(62) KH_W(63)
KH_W(64) KH_W(65) KH_W(66) KH_W(67) KH_W(68) KH_W(69) KH_W(70) KH_W(71)
KH_W(72) KH_W(73) KH_W(74) KH_W(75) KH_W(76) KH_W(77) KH_W(78) KH_W(79)
KH_W(80) KH_W(81) KH_W(82) KH_W(83) KH_W(84) KH_W(85) KH_W(86) KH_W(87)
KH_W(88) KH_W(89) KH_W(90) KH_W(91) KH_W(92) KH_W(93) KH_W(94) KH_W(95)
static const KH_FN g_khWrap[KH_SLOTS] = {
    KhW0, KhW1, KhW2, KhW3, KhW4, KhW5, KhW6, KhW7,
    KhW8, KhW9, KhW10, KhW11, KhW12, KhW13, KhW14, KhW15,
    KhW16, KhW17, KhW18, KhW19, KhW20, KhW21, KhW22, KhW23,
    KhW24, KhW25, KhW26, KhW27, KhW28, KhW29, KhW30, KhW31,
    KhW32, KhW33, KhW34, KhW35, KhW36, KhW37, KhW38, KhW39,
    KhW40, KhW41, KhW42, KhW43, KhW44, KhW45, KhW46, KhW47,
    KhW48, KhW49, KhW50, KhW51, KhW52, KhW53, KhW54, KhW55,
    KhW56, KhW57, KhW58, KhW59, KhW60, KhW61, KhW62, KhW63,
    KhW64, KhW65, KhW66, KhW67, KhW68, KhW69, KhW70, KhW71,
    KhW72, KhW73, KhW74, KhW75, KhW76, KhW77, KhW78, KhW79,
    KhW80, KhW81, KhW82, KhW83, KhW84, KhW85, KhW86, KhW87,
    KhW88, KhW89, KhW90, KhW91, KhW92, KhW93, KhW94, KhW95,
};

static KH_FN KhResolve(const char *name)
{
    static const char *mods[] = { "gdi32.dll", "win32u.dll", "d3d11.dll" };
    for (int m = 0; m < 3; m++) {
        HMODULE h = GetModuleHandleA(mods[m]);
        if (!h) h = LoadLibraryA(mods[m]);
        if (h) { FARPROC f = GetProcAddress(h, name); if (f) return (KH_FN)(void *)f; }
    }
    return NULL;
}

static int KhSlot(const char *name)
{
    for (LONG i = 0; i < g_khCount; i++) if (strcmp(g_khName[i], name) == 0) return (int)i;
    if (g_khCount >= KH_SLOTS) return -1;
    KH_FN f = KhResolve(name);
    if (!f) return -1;
    lstrcpynA(g_khName[g_khCount], name, sizeof(g_khName[0]));
    g_khOrig[g_khCount] = f;
    return (int)g_khCount++;
}

static void KhPatchThunks(BYTE *base, IMAGE_THUNK_DATA *names, IMAGE_THUNK_DATA *iat, const char *mod, int *patched)
{
    for (; names->u1.AddressOfData; names++, iat++) {
        if (IMAGE_SNAP_BY_ORDINAL(names->u1.Ordinal)) continue;
        const char *fn = (const char *)((IMAGE_IMPORT_BY_NAME *)(base + names->u1.AddressOfData))->Name;
        if (strncmp(fn, "D3DKMT", 6) != 0 && strncmp(fn, "NtGdiDdDDI", 10) != 0) continue;
        int s = KhSlot(fn);
        if (s < 0) { Log("kmthook: %s!%s not resolved", mod, fn); continue; }
        DWORD old;
        if (VirtualProtect(&iat->u1.Function, sizeof(iat->u1.Function), PAGE_READWRITE, &old)) {
            iat->u1.Function = (ULONG_PTR)g_khWrap[s];
            VirtualProtect(&iat->u1.Function, sizeof(iat->u1.Function), old, &old);
            (*patched)++;
        }
    }
}

static void KhHookModule(const char *mod)
{
    BYTE *base = (BYTE *)GetModuleHandleA(mod);
    if (!base) return;
    IMAGE_NT_HEADERS *nt = (IMAGE_NT_HEADERS *)(base + ((IMAGE_DOS_HEADER *)base)->e_lfanew);
    IMAGE_DATA_DIRECTORY *dir = nt->OptionalHeader.DataDirectory;
    int patched = 0;
    if (dir[IMAGE_DIRECTORY_ENTRY_IMPORT].VirtualAddress) {
        IMAGE_IMPORT_DESCRIPTOR *d = (IMAGE_IMPORT_DESCRIPTOR *)(base + dir[IMAGE_DIRECTORY_ENTRY_IMPORT].VirtualAddress);
        for (; d->Name; d++) {
            if (!d->OriginalFirstThunk) continue;
            KhPatchThunks(base, (IMAGE_THUNK_DATA *)(base + d->OriginalFirstThunk), (IMAGE_THUNK_DATA *)(base + d->FirstThunk), mod, &patched);
        }
    }
    if (dir[IMAGE_DIRECTORY_ENTRY_DELAY_IMPORT].VirtualAddress) {
        IMAGE_DELAYLOAD_DESCRIPTOR *d = (IMAGE_DELAYLOAD_DESCRIPTOR *)(base + dir[IMAGE_DIRECTORY_ENTRY_DELAY_IMPORT].VirtualAddress);
        for (; d->DllNameRVA; d++) {
            if (!d->ImportNameTableRVA || !d->ImportAddressTableRVA) continue;
            KhPatchThunks(base, (IMAGE_THUNK_DATA *)(base + d->ImportNameTableRVA), (IMAGE_THUNK_DATA *)(base + d->ImportAddressTableRVA), mod, &patched);
        }
    }
    Log("kmthook: %s: %d imports patched", mod, patched);
}

static void KhInstall(void)
{
    if (g_khDone) return;
    g_khDone = TRUE;
    {   /* the runtime unloads the UMD after CloseAdapter; the patched imports point here */
        HMODULE self;
        GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN, (LPCSTR)(void *)KhInstall, &self);
    }
    KhHookModule("d3d11.dll");
    KhHookModule("dxgi.dll");
    KhHookModule("d3d10.dll");
    KhHookModule("d3d10_1core.dll");
    KhHookModule("d3d10core.dll");
    if (lstrcmpiA(g_exe, "dwm.exe") == 0) {   /* 0.50.1 (step 2a): what DWM itself asks the kernel */
        KhHookModule("dwmcore.dll");
        KhHookModule("udwm.dll");
        KhHookModule("dcomp.dll");
        KhHookModule("d2d1.dll");
        KhHookModule("dwmredir.dll");
        KhHookModule("dwmghost.dll");
    }
}
