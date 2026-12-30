/* d3d9route.c - Direct3D 9 programs on the GPU (swrumd 0.70.0).
 *
 * Direct3DCreate9 of Windows' d3d9.dll loads the user-mode driver and calls its OpenAdapter.
 * Instead of a Direct3D 9 DDI (about 100 functions that would only be translated back into
 * the Direct3D 9 API for DXVK), OpenAdapter replaces the methods of IDirect3D9 / IDirect3D9Ex
 * in this process: they go to a DXVK IDirect3D9 made for that object on its first use. Devices
 * and everything below them are then DXVK's own objects.
 *
 * All IDirect3D9 objects of the runtime share one constant function table (checked on Windows
 * 11 x64, 64-bit and 32-bit), so this also covers the object that Direct3DCreate9 is about to
 * return while OpenAdapter runs. The table is found with a second Direct3DCreate9 made from
 * here; the driver refuses the OpenAdapter that this one causes. QueryInterface, AddRef and
 * Release stay the runtime's (Release also drops the DXVK object).
 *
 * If DXVK cannot start, every method goes to the runtime as before and the program gets the
 * same "not available" as without this file. Nothing outside the process is changed. */
#define COBJMACROS
#include <windows.h>
#include <d3d9.h>
#include "d3d9route.h"

#define NMETH 22
#define MAXOBJ 64
typedef IDirect3D9 *(WINAPI *PFN_CREATE9)(UINT);
typedef HRESULT(WINAPI *PFN_CREATE9EX)(UINT, IDirect3D9Ex **);

static D9R_HOST g_h;
static IDirect3D9ExVtbl g_org;       /* the runtime's methods */
static CRITICAL_SECTION g_cs;
static LONG g_state;                 /* 0 not tried, 1 busy, 2 installed, 3 failed */
static struct { IDirect3D9Ex *Rt, *Dx; } g_obj[MAXOBJ];
static PFN_CREATE9 g_dxCreate;
static PFN_CREATE9EX g_dxCreateEx;
static BOOL g_dxTried;

static BOOL DxReady(void)            /* g_cs held */
{
    HMODULE m;
    if (g_dxTried) return g_dxCreate && g_dxCreateEx;
    g_dxTried = TRUE;
    m = g_h.LoadDxvk9();
    if (m) {
        g_dxCreate = (PFN_CREATE9)(void *)GetProcAddress(m, "Direct3DCreate9");
        g_dxCreateEx = (PFN_CREATE9EX)(void *)GetProcAddress(m, "Direct3DCreate9Ex");
    }
    if (!g_dxCreate || !g_dxCreateEx) g_h.Log("d3d9: DXVK's d3d9 is not available: this program stays without the GPU");
    return g_dxCreate && g_dxCreateEx;
}

/* the DXVK object that belongs to a runtime object, or NULL (then the runtime's method runs) */
static IDirect3D9Ex *Dx(IDirect3D9Ex *rt)
{
    IDirect3D9Ex *r = NULL, *ex = NULL;
    int slot = -1;
    EnterCriticalSection(&g_cs);
    for (int i = 0; i < MAXOBJ; i++) {
        if (g_obj[i].Rt == rt) { r = g_obj[i].Dx; goto out; }
        if (slot < 0 && !g_obj[i].Rt) slot = i;
    }
    if (slot < 0 || !DxReady()) goto out;
    g_h.IcdEnv(TRUE);
    if (SUCCEEDED(g_org.QueryInterface(rt, &IID_IDirect3D9Ex, (void **)&ex)) && ex) {
        g_org.Release(ex);
        if (FAILED(g_dxCreateEx(D3D_SDK_VERSION, &r))) r = NULL;
    } else {
        r = (IDirect3D9Ex *)g_dxCreate(D3D_SDK_VERSION);
    }
    g_h.IcdEnv(FALSE);
    if (r && IDirect3D9_GetAdapterCount((IDirect3D9 *)r) == 0) { IDirect3D9_Release((IDirect3D9 *)r); r = NULL; }
    g_h.Log("d3d9: runtime object %p (%s) -> DXVK object %p", (void *)rt, ex ? "Ex" : "9", (void *)r);
    g_obj[slot].Rt = rt;             /* also when it failed: do not try again for this object */
    g_obj[slot].Dx = r;
out:
    LeaveCriticalSection(&g_cs);
    return r;
}

static ULONG WINAPI R_Release(IDirect3D9Ex *t)
{
    IDirect3D9Ex *d = NULL;
    ULONG n;
    EnterCriticalSection(&g_cs);     /* so that a new object at the same address cannot come between */
    n = g_org.Release(t);
    if (n == 0)
        for (int i = 0; i < MAXOBJ; i++)
            if (g_obj[i].Rt == t) { d = g_obj[i].Dx; g_obj[i].Rt = NULL; g_obj[i].Dx = NULL; break; }
    LeaveCriticalSection(&g_cs);
    if (d) IDirect3D9_Release((IDirect3D9 *)d);
    return n;
}

#define FWD(ret, name, args, call)                             \
    static ret WINAPI R_##name args                            \
    {                                                          \
        IDirect3D9Ex *d = Dx(t);                               \
        if (d) { t = d; return d->lpVtbl->name call; }         \
        return g_org.name call;                                \
    }
FWD(HRESULT, RegisterSoftwareDevice, (IDirect3D9Ex *t, void *p), (t, p))
FWD(UINT, GetAdapterCount, (IDirect3D9Ex *t), (t))
FWD(HRESULT, GetAdapterIdentifier, (IDirect3D9Ex *t, UINT a, DWORD f, D3DADAPTER_IDENTIFIER9 *p), (t, a, f, p))
FWD(UINT, GetAdapterModeCount, (IDirect3D9Ex *t, UINT a, D3DFORMAT f), (t, a, f))
FWD(HRESULT, EnumAdapterModes, (IDirect3D9Ex *t, UINT a, D3DFORMAT f, UINT m, D3DDISPLAYMODE *p), (t, a, f, m, p))
FWD(HRESULT, GetAdapterDisplayMode, (IDirect3D9Ex *t, UINT a, D3DDISPLAYMODE *p), (t, a, p))
FWD(HRESULT, CheckDeviceType, (IDirect3D9Ex *t, UINT a, D3DDEVTYPE k, D3DFORMAT f, D3DFORMAT b, WINBOOL w), (t, a, k, f, b, w))
FWD(HRESULT, CheckDeviceFormat, (IDirect3D9Ex *t, UINT a, D3DDEVTYPE k, D3DFORMAT f, DWORD u, D3DRESOURCETYPE r, D3DFORMAT c), (t, a, k, f, u, r, c))
FWD(HRESULT, CheckDeviceMultiSampleType, (IDirect3D9Ex *t, UINT a, D3DDEVTYPE k, D3DFORMAT f, WINBOOL w, D3DMULTISAMPLE_TYPE m, DWORD *q), (t, a, k, f, w, m, q))
FWD(HRESULT, CheckDepthStencilMatch, (IDirect3D9Ex *t, UINT a, D3DDEVTYPE k, D3DFORMAT f, D3DFORMAT r, D3DFORMAT d9), (t, a, k, f, r, d9))
FWD(HRESULT, CheckDeviceFormatConversion, (IDirect3D9Ex *t, UINT a, D3DDEVTYPE k, D3DFORMAT s, D3DFORMAT e), (t, a, k, s, e))
FWD(HRESULT, GetDeviceCaps, (IDirect3D9Ex *t, UINT a, D3DDEVTYPE k, D3DCAPS9 *c), (t, a, k, c))
FWD(HMONITOR, GetAdapterMonitor, (IDirect3D9Ex *t, UINT a), (t, a))
FWD(UINT, GetAdapterModeCountEx, (IDirect3D9Ex *t, UINT a, const D3DDISPLAYMODEFILTER *f), (t, a, f))
FWD(HRESULT, EnumAdapterModesEx, (IDirect3D9Ex *t, UINT a, const D3DDISPLAYMODEFILTER *f, UINT m, D3DDISPLAYMODEEX *p), (t, a, f, m, p))
FWD(HRESULT, GetAdapterDisplayModeEx, (IDirect3D9Ex *t, UINT a, D3DDISPLAYMODEEX *p, D3DDISPLAYROTATION *r), (t, a, p, r))
FWD(HRESULT, GetAdapterLUID, (IDirect3D9Ex *t, UINT a, LUID *l), (t, a, l))

static HRESULT WINAPI R_CreateDevice(IDirect3D9Ex *t, UINT a, D3DDEVTYPE k, HWND w, DWORD f, D3DPRESENT_PARAMETERS *p, IDirect3DDevice9 **o)
{
    IDirect3D9Ex *d = Dx(t);
    HRESULT hr = d ? d->lpVtbl->CreateDevice(d, a, k, w, f, p, o) : g_org.CreateDevice(t, a, k, w, f, p, o);
    g_h.Log("d3d9: CreateDevice type %u flags 0x%lX by %s -> 0x%08lX", (unsigned)k, (unsigned long)f, d ? "DXVK" : "the runtime", (unsigned long)hr);
    return hr;
}
static HRESULT WINAPI R_CreateDeviceEx(IDirect3D9Ex *t, UINT a, D3DDEVTYPE k, HWND w, DWORD f, D3DPRESENT_PARAMETERS *p, D3DDISPLAYMODEEX *m, IDirect3DDevice9Ex **o)
{
    IDirect3D9Ex *d = Dx(t);
    HRESULT hr = d ? d->lpVtbl->CreateDeviceEx(d, a, k, w, f, p, m, o) : g_org.CreateDeviceEx(t, a, k, w, f, p, m, o);
    g_h.Log("d3d9: CreateDeviceEx type %u flags 0x%lX by %s -> 0x%08lX", (unsigned)k, (unsigned long)f, d ? "DXVK" : "the runtime", (unsigned long)hr);
    return hr;
}

static BOOL Patch(IDirect3D9Ex *obj)
{
    void **v = *(void ***)obj;
    DWORD old, tmp;
    void *n[NMETH];
    _Static_assert(sizeof(IDirect3D9ExVtbl) == NMETH * sizeof(void *), "IDirect3D9Ex has 22 methods");
    memcpy(&g_org, v, sizeof(g_org));
    memcpy(n, v, sizeof(n));
    n[2] = (void *)R_Release;
    n[3] = (void *)R_RegisterSoftwareDevice;
    n[4] = (void *)R_GetAdapterCount;
    n[5] = (void *)R_GetAdapterIdentifier;
    n[6] = (void *)R_GetAdapterModeCount;
    n[7] = (void *)R_EnumAdapterModes;
    n[8] = (void *)R_GetAdapterDisplayMode;
    n[9] = (void *)R_CheckDeviceType;
    n[10] = (void *)R_CheckDeviceFormat;
    n[11] = (void *)R_CheckDeviceMultiSampleType;
    n[12] = (void *)R_CheckDepthStencilMatch;
    n[13] = (void *)R_CheckDeviceFormatConversion;
    n[14] = (void *)R_GetDeviceCaps;
    n[15] = (void *)R_GetAdapterMonitor;
    n[16] = (void *)R_CreateDevice;
    n[17] = (void *)R_GetAdapterModeCountEx;
    n[18] = (void *)R_EnumAdapterModesEx;
    n[19] = (void *)R_GetAdapterDisplayModeEx;
    n[20] = (void *)R_CreateDeviceEx;
    n[21] = (void *)R_GetAdapterLUID;
    MEMORY_BASIC_INFORMATION mi;
    BOOL code = VirtualQuery(v, &mi, sizeof(mi)) && (mi.Protect & (PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY));
    /* 32-bit d3d9.dll: the table shares its pages with code, which must stay executable meanwhile */
    if (!VirtualProtect(v, sizeof(n), code ? PAGE_EXECUTE_READWRITE : PAGE_READWRITE, &old)) {
        g_h.Log("d3d9: the function table cannot be changed (error %lu)", GetLastError());
        return FALSE;
    }
    for (int i = 2; i < NMETH; i++) InterlockedExchangePointer(&v[i], n[i]);
    VirtualProtect(v, sizeof(n), old, &tmp);
    return TRUE;
}

/* The export as it is in the file. GetProcAddress can return a wrapper of apphelp.dll (Windows'
 * compatibility layer watches 32-bit programs on their first runs). That wrapper remembers the
 * methods it sees first and puts them back later, so our own call must not go through it. */
static void *RawExport(HMODULE m, const char *name)
{
    const BYTE *b = (const BYTE *)m;
    const IMAGE_NT_HEADERS *nt = (const IMAGE_NT_HEADERS *)(b + ((const IMAGE_DOS_HEADER *)b)->e_lfanew);
    const IMAGE_DATA_DIRECTORY *dd = &nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT];
    const IMAGE_EXPORT_DIRECTORY *e = (const IMAGE_EXPORT_DIRECTORY *)(b + dd->VirtualAddress);
    const DWORD *names, *funcs;
    const WORD *ords;
    if (!dd->VirtualAddress) return NULL;
    names = (const DWORD *)(b + e->AddressOfNames);
    funcs = (const DWORD *)(b + e->AddressOfFunctions);
    ords = (const WORD *)(b + e->AddressOfNameOrdinals);
    for (DWORD i = 0; i < e->NumberOfNames; i++)
        if (strcmp((const char *)b + names[i], name) == 0) {
            DWORD f = funcs[ords[i]];
            return f >= dd->VirtualAddress && f < dd->VirtualAddress + dd->Size ? NULL : (void *)(b + f);
        }
    return NULL;
}

BOOL D9rInstall(const D9R_HOST *host, void *caller)
{
    HMODULE m = NULL;
    char path[MAX_PATH], *base;
    PFN_CREATE9EX create;
    IDirect3D9Ex *o = NULL;
    HRESULT hr;
    LONG s = InterlockedCompareExchange(&g_state, 1, 0);
    if (s != 0) return s == 2;       /* s == 1: the OpenAdapter of our own Direct3DCreate9Ex */
    g_h = *host;
    InitializeCriticalSection(&g_cs);
    if (!GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCSTR)caller, &m) ||
        !GetModuleFileNameA(m, path, sizeof(path))) goto fail;
    base = strrchr(path, '\\');
    base = base ? base + 1 : path;
    create = (PFN_CREATE9EX)RawExport(m, "Direct3DCreate9Ex");
    if (lstrcmpiA(base, "d3d9.dll") != 0 || !create) {
        g_h.Log("d3d9: OpenAdapter called by %s: refused", base);
        InterlockedExchange(&g_state, 0);
        DeleteCriticalSection(&g_cs);
        return FALSE;
    }
    /* 0.70.1: the runtime unloads the driver right after a refused OpenAdapter, and the table would
     * point into nothing (all six test programs crashed on the Switch). Stay loaded. */
    HMODULE self;
    if (!GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN, (LPCSTR)(void *)D9rInstall, &self)) {
        g_h.Log("d3d9: cannot stay loaded (error %lu)", GetLastError());
        goto fail;
    }
    hr = create(D3D_SDK_VERSION, &o);
    if (FAILED(hr) || !o) { g_h.Log("d3d9: second Direct3DCreate9Ex 0x%08lX", (unsigned long)hr); goto fail; }
    if (!Patch(o)) { IDirect3D9_Release((IDirect3D9 *)o); goto fail; }
    g_org.Release(o);
    g_h.Log("d3d9: %s goes to DXVK in this program", path);
    InterlockedExchange(&g_state, 2);
    return TRUE;
fail:
    InterlockedExchange(&g_state, 3);
    return FALSE;
}
