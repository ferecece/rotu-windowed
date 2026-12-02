// rotu-windowed: forces The Incredibles: Rise of the Underminer into a damn window.
// It's a 2005 RenderWare game that really, REALLY wants to be fullscreen. Tough luck, buddy.
//
// We pose as binkw32.dll (the game loads it from its own folder, no questions asked). The real
// one gets renamed to binkw32_orig.dll and every export is forwarded, see binkw32.def.
//
// The whole cursed recipe, learned the hard way at 4am:
//  1. Hook GetProcAddress in the exe's IAT, just to grab Direct3DCreate9 and wrap IDirect3D9.
//  2. Force CreateDevice AND IDirect3DDevice9::Reset to Windowed=TRUE, backbuffer = window size.
//     RenderWare calls Reset(Windowed=FALSE) on literally its first frame, and then d3d9.dll
//     itself turns the window back into a fullscreen popup behind our back. Hooking user32 was
//     a waste of an entire night. Don't do it again.
//  3. On that first Reset (game thread, camera raster already exists, so it's finally safe)
//     give the window a frame, rip off WS_MAXIMIZE (yes, the popup ships MAXIMIZED, of course
//     it does) and center it. Then subclass it so nobody can touch its size or style again.
//  4. Write the game's resolution (HKCU listbox_displayres) = window size, because RenderWare
//     silently fails to create its camera raster if it's bigger than the client area and then
//     dereferences NULL five seconds later. Thanks, RenderWare.
//
// Build: build.bat (MSVC, x86). Ship it. Please.

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d9.h>
#include <share.h>
#include <cstdio>
#include <cstdarg>
#include <cstring>

#ifndef MOD_NOREPEAT
#define MOD_NOREPEAT 0x4000
#endif

static const GUID GUID_IDirect3D9 =
{ 0x81bdcbca, 0x64d4, 0x426d, { 0xae, 0x8d, 0xad, 0x01, 0x47, 0xf4, 0x27, 0x5c } };
static const char* REG_KEY = "Software\\THQ\\The Incredibles Rise of the Underminer";

// ---------------------------------------------------------------- state
static HINSTANCE        g_self = NULL;
static CRITICAL_SECTION g_lock;
static int  g_debug = 0;
static int  g_vsync = 0;  // OFF by default: this game loads one chunk per FRAME, so vsync makes loads ~2x slower. yes really
                          // 2 = vsync everywhere EXCEPT loading screens (see "smart vsync" below)
static int  g_w = 0, g_h = 0;          // client size = backbuffer = game resolution. ALL THREE. ALWAYS. or it crashes.
static HWND g_hwnd = NULL;
static volatile LONG g_styled = 0;

typedef IDirect3D9* (WINAPI *PFN_Create9)(UINT);
typedef HRESULT (WINAPI *PFN_CreateDevice)(IDirect3D9*, UINT, D3DDEVTYPE, HWND, DWORD, D3DPRESENT_PARAMETERS*, IDirect3DDevice9**);
typedef HRESULT (WINAPI *PFN_Reset)(IDirect3DDevice9*, D3DPRESENT_PARAMETERS*);
typedef FARPROC (WINAPI *PFN_GetProcAddress)(HMODULE, LPCSTR);

static PFN_CreateDevice   g_realCreateDevice = NULL;
static PFN_Reset          g_realReset = NULL;
static PFN_GetProcAddress g_realGPA = NULL;

// ---------------------------------------------------------------- logging
// windowed_hook.log only with debug=1 (nobody wants 45 log lines per frame ever again).
// Crashes always go to windowed_crash.log so people can send me something useful.
static void GameDir(char* out, size_t cch)
{
    GetModuleFileNameA(g_self, out, (DWORD)cch);
    char* p = strrchr(out, '\\');
    if (p) *p = 0;
}

static void WriteLine(FILE** f, const char* name, const char* fmt, va_list ap)
{
    EnterCriticalSection(&g_lock);
    if (!*f) {
        char dir[MAX_PATH], path[MAX_PATH];
        GameDir(dir, sizeof(dir));
        _snprintf_s(path, sizeof(path), _TRUNCATE, "%s\\%s", dir, name);
        *f = _fsopen(path, "a", _SH_DENYNO);   // readable while the game runs. "Permission denied" can go to hell
    }
    if (*f) {
        SYSTEMTIME st;
        GetLocalTime(&st);
        fprintf(*f, "[%02d:%02d:%02d.%03d] ", st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);
        vfprintf(*f, fmt, ap);
        fputc('\n', *f);
        fflush(*f);
    }
    LeaveCriticalSection(&g_lock);
}

static void Log(const char* fmt, ...)
{
    static FILE* f = NULL;
    if (!g_debug) return;
    va_list ap; va_start(ap, fmt); WriteLine(&f, "windowed_hook.log", fmt, ap); va_end(ap);
}

static void CrashLog(const char* fmt, ...)
{
    static FILE* f = NULL;
    va_list ap; va_start(ap, fmt); WriteLine(&f, "windowed_crash.log", fmt, ap); va_end(ap);
}

// ---------------------------------------------------------------- config / size
static const int kSizes[][2] = { {1920,1080}, {1600,900}, {1366,768}, {1280,720}, {1024,576}, {800,450} };

static void LoadConfig()
{
    char dir[MAX_PATH], ini[MAX_PATH];
    GameDir(dir, sizeof(dir));
    _snprintf_s(ini, sizeof(ini), _TRUNCATE, "%s\\windowed.ini", dir);
    g_w     = GetPrivateProfileIntA("windowed", "width",  0, ini);
    g_h     = GetPrivateProfileIntA("windowed", "height", 0, ini);
    g_debug = GetPrivateProfileIntA("windowed", "debug",  0, ini);
    g_vsync = GetPrivateProfileIntA("windowed", "vsync",  0, ini);

    if (g_w <= 0 || g_h <= 0) {
        // largest standard 16:9 that fits WITH the frame. Arbitrary sizes like 1703x958? The game
        // may not even accept them. Not finding out the hard way.
        RECT wa;
        SystemParametersInfoA(SPI_GETWORKAREA, 0, &wa, 0);
        RECT fr = { 0, 0, 0, 0 };
        AdjustWindowRectEx(&fr, WS_OVERLAPPEDWINDOW, FALSE, 0);
        int maxw = (wa.right - wa.left) - (fr.right - fr.left);
        int maxh = (wa.bottom - wa.top) - (fr.bottom - fr.top);
        g_w = 640; g_h = 360;
        for (int i = 0; i < (int)(sizeof(kSizes) / sizeof(kSizes[0])); ++i)
            if (kSizes[i][0] <= maxw && kSizes[i][1] <= maxh) { g_w = kSizes[i][0]; g_h = kSizes[i][1]; break; }
    }
    Log("config: %dx%d vsync=%d debug=%d", g_w, g_h, g_vsync, g_debug);
}

static void SetGameResolution()
{
    HKEY k;
    if (RegCreateKeyExA(HKEY_CURRENT_USER, REG_KEY, 0, NULL, 0, KEY_SET_VALUE, NULL, &k, NULL) != ERROR_SUCCESS)
        return;
    char buf[32];
    _snprintf_s(buf, sizeof(buf), _TRUNCATE, "%dx%d", g_w, g_h);
    RegSetValueExA(k, "listbox_displayres", 0, REG_SZ, (const BYTE*)buf, (DWORD)strlen(buf) + 1);
    RegCloseKey(k);
    Log("game resolution set to %s", buf);
}

// ---------------------------------------------------------------- window
static WNDPROC g_origWndProc = NULL;
static int  g_lockW = 0, g_lockH = 0;
static LONG g_lockStyle = 0;

// Every resize/restyle, whoever does it (the game, RenderWare, d3d9, the ghost of THQ),
// goes through these messages. So we just say no here. Done.
static LRESULT CALLBACK LockWndProc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    if (m == WM_WINDOWPOSCHANGING) {
        WINDOWPOS* wp = (WINDOWPOS*)l;
        if (!(wp->flags & SWP_NOSIZE) && (wp->cx != g_lockW || wp->cy != g_lockH)) {
            wp->cx = g_lockW; wp->cy = g_lockH;
            if (!(wp->flags & SWP_NOMOVE) && wp->x <= 0 && wp->y <= 0) wp->flags |= SWP_NOMOVE;
        }
        wp->flags &= ~SWP_HIDEWINDOW;
    } else if (m == WM_STYLECHANGING && w == (WPARAM)GWL_STYLE) {
        STYLESTRUCT* ss = (STYLESTRUCT*)l;
        ss->styleNew = (ss->styleNew & ~(WS_POPUP | WS_MAXIMIZE)) | (g_lockStyle & WS_OVERLAPPEDWINDOW);
    } else if (m == WM_STYLECHANGING && w == (WPARAM)GWL_EXSTYLE) {
        ((STYLESTRUCT*)l)->styleNew &= ~WS_EX_TOPMOST;
    }
    return CallWindowProcA(g_origWndProc, h, m, w, l);
}

static void StyleWindow()
{
    if (InterlockedExchange(&g_styled, 1) || !g_hwnd || !IsWindow(g_hwnd))
        return;

    // the game creates a MAXIMIZED popup. Un-maximize it or Windows happily re-maximizes it
    // on show and we're back to fullscreen. Cost me an hour to see zoomed=1 in a log.
    if (IsZoomed(g_hwnd) || IsIconic(g_hwnd)) ShowWindow(g_hwnd, SW_RESTORE);

    LONG style = GetWindowLongA(g_hwnd, GWL_STYLE);
    style &= ~(WS_POPUP | WS_MAXIMIZE | WS_MINIMIZE | WS_DLGFRAME | WS_BORDER | WS_THICKFRAME |
               WS_MINIMIZEBOX | WS_MAXIMIZEBOX | WS_SYSMENU | WS_CAPTION);
    style |= WS_OVERLAPPEDWINDOW | WS_VISIBLE;
    LONG ex = (GetWindowLongA(g_hwnd, GWL_EXSTYLE) & ~(WS_EX_TOPMOST | WS_EX_TOOLWINDOW)) | WS_EX_APPWINDOW;
    SetWindowLongA(g_hwnd, GWL_STYLE, style);
    SetWindowLongA(g_hwnd, GWL_EXSTYLE, ex);

    RECT r = { 0, 0, g_w, g_h };
    AdjustWindowRectEx(&r, style, FALSE, ex);
    int ww = r.right - r.left, wh = r.bottom - r.top;
    RECT wa;
    SystemParametersInfoA(SPI_GETWORKAREA, 0, &wa, 0);
    int x = wa.left + ((wa.right - wa.left) - ww) / 2;
    int y = wa.top + ((wa.bottom - wa.top) - wh) / 2;
    if (y < wa.top) y = wa.top;

    SetWindowPos(g_hwnd, HWND_TOP, x, y, ww, wh, SWP_FRAMECHANGED | SWP_NOOWNERZORDER);
    ShowWindow(g_hwnd, SW_SHOWNORMAL);
    SetForegroundWindow(g_hwnd);
    ClipCursor(NULL);

    g_lockW = ww; g_lockH = wh; g_lockStyle = style;
    g_origWndProc = (WNDPROC)SetWindowLongA(g_hwnd, GWL_WNDPROC, (LONG)(LONG_PTR)LockWndProc);
    Log("window: client %dx%d at %d,%d (style 0x%08X)", g_w, g_h, x, y, style);
}

// ---------------------------------------------------------------- D3D9
static void ForceWindowed(D3DPRESENT_PARAMETERS* p)
{
    p->Windowed                   = TRUE;
    p->BackBufferWidth            = (UINT)g_w;
    p->BackBufferHeight           = (UINT)g_h;
    p->BackBufferCount            = p->BackBufferCount ? p->BackBufferCount : 1;
    p->SwapEffect                 = D3DSWAPEFFECT_DISCARD;
    p->FullScreen_RefreshRateInHz = 0;
    p->PresentationInterval       = g_vsync == 1 ? D3DPRESENT_INTERVAL_ONE : D3DPRESENT_INTERVAL_IMMEDIATE;
    if (!p->hDeviceWindow) p->hDeviceWindow = g_hwnd;
}

static D3DPRESENT_PARAMETERS g_lastPP;
static bool SamePP(const D3DPRESENT_PARAMETERS& a, const D3DPRESENT_PARAMETERS& b)
{
    return a.BackBufferWidth == b.BackBufferWidth && a.BackBufferHeight == b.BackBufferHeight &&
           a.BackBufferFormat == b.BackBufferFormat && a.EnableAutoDepthStencil == b.EnableAutoDepthStencil &&
           a.AutoDepthStencilFormat == b.AutoDepthStencilFormat && a.MultiSampleType == b.MultiSampleType &&
           a.Flags == b.Flags;
}

static HRESULT WINAPI Hook_Reset(IDirect3DDevice9* dev, D3DPRESENT_PARAMETERS* pp)
{
    if (!pp) return g_realReset(dev, pp);
    D3DPRESENT_PARAMETERS p = *pp;
    ForceWindowed(&p);
    HRESULT hr = D3D_OK;
    // RenderWare resets the whole device just to toggle vsync. Why. In windowed mode it
    // changes nothing, so skip it and pretend it worked.
    if (SamePP(p, g_lastPP) && dev->TestCooperativeLevel() == D3D_OK) {
        Log("Reset(windowed=%d %ux%u interval=0x%X): skipped", pp->Windowed, pp->BackBufferWidth, pp->BackBufferHeight, pp->PresentationInterval);
    } else {
        hr = g_realReset(dev, &p);
        if (SUCCEEDED(hr)) g_lastPP = p;
        Log("Reset(windowed=%d %ux%u interval=0x%X) -> 0x%08X", pp->Windowed, pp->BackBufferWidth, pp->BackBufferHeight, pp->PresentationInterval, hr);
    }
    if (SUCCEEDED(hr)) StyleWindow();
    return hr;
}

// ---------------------------------------------------------------- smart vsync (vsync=2)
// Loads are one chunk per frame, so vsync doubles them. Gameplay without vsync tears and runs
// uncapped. Fine, have both: the device runs with NO vsync, and outside of loads we wait for the
// compositor (DwmFlush) after every Present, which is vsync in everything but name.
// "Loading" = 2 MB+ read from .hip/.hop (level packs) in the last ~500 ms. Measured: real loads pull
// 5-12 MB per 250 ms; gameplay keeps streaming the same files in 36 KB sips (occasional 1-2 MB
// burst), and .MST audio/video is read nonstop, so neither counts. No Reset, nothing to rebuild.
typedef HRESULT (WINAPI *PFN_DwmFlush)(void);
typedef HANDLE (WINAPI *PFN_CreateFileA)(LPCSTR, DWORD, DWORD, LPSECURITY_ATTRIBUTES, DWORD, DWORD, HANDLE);
typedef HANDLE (WINAPI *PFN_CreateFileW)(LPCWSTR, DWORD, DWORD, LPSECURITY_ATTRIBUTES, DWORD, DWORD, HANDLE);
typedef BOOL (WINAPI *PFN_ReadFile)(HANDLE, LPVOID, DWORD, LPDWORD, LPOVERLAPPED);
typedef BOOL (WINAPI *PFN_ReadFileEx)(HANDLE, LPVOID, DWORD, LPOVERLAPPED, LPOVERLAPPED_COMPLETION_ROUTINE);
typedef BOOL (WINAPI *PFN_CloseHandle)(HANDLE);
typedef HRESULT (WINAPI *PFN_DevPresent)(IDirect3DDevice9*, const RECT*, const RECT*, HWND, const RGNDATA*);
typedef HRESULT (WINAPI *PFN_ScPresent)(IDirect3DSwapChain9*, const RECT*, const RECT*, HWND, const RGNDATA*, DWORD);

static PFN_DwmFlush    g_dwmFlush = NULL;
static PFN_CreateFileA g_realCreateFileA = NULL;
static PFN_CreateFileW g_realCreateFileW = NULL;
static PFN_ReadFile    g_realReadFile = NULL;
static PFN_ReadFileEx  g_realReadFileEx = NULL;
static PFN_CloseHandle g_realCloseHandle = NULL;
static PFN_DevPresent  g_realDevPresent = NULL;
static PFN_ScPresent   g_realScPresent = NULL;

static PVOID volatile g_levelHandles[64];
static volatile LONG  g_ioBytes = 0;      // .hip/.hop bytes in the current 250 ms bucket
static LONG  g_ioPrev = 0;                // ...and in the previous one
static DWORD g_ioBucket = 0;
static bool g_loading = false;
static DWORD g_loadStart = 0;

static void TagHandle(HANDLE h)
{
    for (int i = 0; i < 64; ++i)
        if (InterlockedCompareExchangePointer(&g_levelHandles[i], h, NULL) == NULL) return;
}
static bool IsTagged(HANDLE h)
{
    for (int i = 0; i < 64; ++i) if (g_levelHandles[i] == h) return true;
    return false;
}
static void NoteRead(HANDLE h, DWORD n)
{
    if (h && IsTagged(h)) InterlockedExchangeAdd(&g_ioBytes, (LONG)n);
}
static bool LevelExtA(const char* n) { const char* e = n ? strrchr(n, '.') : NULL; return e && (!_stricmp(e, ".hip") || !_stricmp(e, ".hop")); }
static bool LevelExtW(const wchar_t* n) { const wchar_t* e = n ? wcsrchr(n, L'.') : NULL; return e && (!_wcsicmp(e, L".hip") || !_wcsicmp(e, L".hop")); }

static HANDLE WINAPI Hook_CreateFileA(LPCSTR n, DWORD a, DWORD sh, LPSECURITY_ATTRIBUTES sa, DWORD cd, DWORD fl, HANDLE t)
{
    HANDLE h = g_realCreateFileA(n, a, sh, sa, cd, fl, t);
    if (h != INVALID_HANDLE_VALUE && LevelExtA(n)) { TagHandle(h); Log("level file: %s", n); }
    return h;
}
static HANDLE WINAPI Hook_CreateFileW(LPCWSTR n, DWORD a, DWORD sh, LPSECURITY_ATTRIBUTES sa, DWORD cd, DWORD fl, HANDLE t)
{
    HANDLE h = g_realCreateFileW(n, a, sh, sa, cd, fl, t);
    if (h != INVALID_HANDLE_VALUE && LevelExtW(n)) { TagHandle(h); Log("level file: %S", n); }
    return h;
}
static BOOL WINAPI Hook_ReadFile(HANDLE h, LPVOID b, DWORD n, LPDWORD r, LPOVERLAPPED o)
{
    NoteRead(h, n);
    return g_realReadFile(h, b, n, r, o);
}
static BOOL WINAPI Hook_ReadFileEx(HANDLE h, LPVOID b, DWORD n, LPOVERLAPPED o, LPOVERLAPPED_COMPLETION_ROUTINE cr)
{
    NoteRead(h, n);
    return g_realReadFileEx(h, b, n, o, cr);
}
static BOOL WINAPI Hook_CloseHandle(HANDLE h)
{
    for (int i = 0; i < 64; ++i)   // handle values get recycled. don't tag some random file forever
        if (g_levelHandles[i] == h) InterlockedCompareExchangePointer(&g_levelHandles[i], NULL, h);
    return g_realCloseHandle(h);
}

static void AfterPresent()
{
    DWORD now = GetTickCount();
    if (now - g_ioBucket >= 250) { g_ioPrev = InterlockedExchange(&g_ioBytes, 0); g_ioBucket = now; }
    bool loading = (g_ioPrev + g_ioBytes) >= 2 * 1024 * 1024;
    if (loading != g_loading) {
        if (loading) g_loadStart = now;
        else Log("load: vsync off for %lu ms", now - g_loadStart);
        g_loading = loading;
    }
    if (!loading && g_dwmFlush) g_dwmFlush();
}
static HRESULT WINAPI Hook_DevPresent(IDirect3DDevice9* d, const RECT* a, const RECT* b, HWND h, const RGNDATA* r)
{
    HRESULT hr = g_realDevPresent(d, a, b, h, r);
    AfterPresent();
    return hr;
}
static HRESULT WINAPI Hook_ScPresent(IDirect3DSwapChain9* sc, const RECT* a, const RECT* b, HWND h, const RGNDATA* r, DWORD f)
{
    HRESULT hr = g_realScPresent(sc, a, b, h, r, f);
    AfterPresent();
    return hr;
}

static void* PatchVtable(void** vt, int i, void* hook)
{
    if (vt[i] == hook) return NULL;
    DWORD old;
    if (!VirtualProtect(&vt[i], sizeof(void*), PAGE_EXECUTE_READWRITE, &old)) return NULL;
    void* prev = vt[i];
    vt[i] = hook;
    VirtualProtect(&vt[i], sizeof(void*), old, &old);
    return prev;
}

static void HookPresents(IDirect3DDevice9* dev)
{
    if (g_vsync != 2) return;
    if (!g_dwmFlush) {
        HMODULE dwm = LoadLibraryA("dwmapi.dll");
        g_dwmFlush = dwm ? (PFN_DwmFlush)GetProcAddress(dwm, "DwmFlush") : NULL;
    }
    void* p = PatchVtable(*(void***)dev, 17, (void*)&Hook_DevPresent);
    if (p) g_realDevPresent = (PFN_DevPresent)p;
    // gameplay may present through the swap chain instead of the device. hook that too
    IDirect3DSwapChain9* sc = NULL;
    if (SUCCEEDED(dev->GetSwapChain(0, &sc)) && sc) {
        p = PatchVtable(*(void***)sc, 3, (void*)&Hook_ScPresent);
        if (p) g_realScPresent = (PFN_ScPresent)p;
        sc->Release();
    }
    Log("smart vsync: dwm=%d dev=%d sc=%d", g_dwmFlush != NULL, g_realDevPresent != NULL, g_realScPresent != NULL);
}

static void HookDeviceReset(IDirect3DDevice9* dev)
{
    void** vt = *(void***)dev;
    if (vt[16] == (void*)&Hook_Reset) return;
    DWORD old;
    if (VirtualProtect(&vt[16], sizeof(void*), PAGE_EXECUTE_READWRITE, &old)) {
        g_realReset = (PFN_Reset)vt[16];
        vt[16] = (void*)&Hook_Reset;
        VirtualProtect(&vt[16], sizeof(void*), old, &old);
    }
}

class D3D9Proxy : public IDirect3D9
{
public:
    explicit D3D9Proxy(IDirect3D9* inner_) : inner(inner_), ref(1) {}
    virtual ~D3D9Proxy() {}

    // IUnknown
    HRESULT WINAPI QueryInterface(REFIID riid, void** ppv)
    {
        if (!ppv) return E_POINTER;
        if (IsEqualIID(riid, GUID_IDirect3D9)) {
            *ppv = static_cast<IDirect3D9*>(this);
            AddRef();
            return S_OK;
        }
        return inner->QueryInterface(riid, ppv);
    }
    ULONG WINAPI AddRef()  { return (ULONG)InterlockedIncrement(&ref); }
    ULONG WINAPI Release()
    {
        LONG r = InterlockedDecrement(&ref);
        if (r == 0) {
            inner->Release();
            delete this;
        }
        return (ULONG)r;
    }

    // IDirect3D9
    HRESULT WINAPI RegisterSoftwareDevice(void* fn) { return inner->RegisterSoftwareDevice(fn); }
    UINT    WINAPI GetAdapterCount() { return inner->GetAdapterCount(); }
    HRESULT WINAPI GetAdapterIdentifier(UINT a, DWORD f, D3DADAPTER_IDENTIFIER9* id) { return inner->GetAdapterIdentifier(a, f, id); }
    UINT    WINAPI GetAdapterModeCount(UINT a, D3DFORMAT f) { return inner->GetAdapterModeCount(a, f); }
    HRESULT WINAPI EnumAdapterModes(UINT a, D3DFORMAT f, UINT m, D3DDISPLAYMODE* d) { return inner->EnumAdapterModes(a, f, m, d); }
    HRESULT WINAPI GetAdapterDisplayMode(UINT a, D3DDISPLAYMODE* d) { return inner->GetAdapterDisplayMode(a, d); }
    HRESULT WINAPI CheckDeviceType(UINT a, D3DDEVTYPE t, D3DFORMAT f1, D3DFORMAT f2, BOOL w) { return inner->CheckDeviceType(a, t, f1, f2, w); }
    HRESULT WINAPI CheckDeviceFormat(UINT a, D3DDEVTYPE t, D3DFORMAT f1, DWORD u, D3DRESOURCETYPE r, D3DFORMAT f2) { return inner->CheckDeviceFormat(a, t, f1, u, r, f2); }
    HRESULT WINAPI CheckDeviceMultiSampleType(UINT a, D3DDEVTYPE t, D3DFORMAT f, BOOL w, D3DMULTISAMPLE_TYPE m, DWORD* q) { return inner->CheckDeviceMultiSampleType(a, t, f, w, m, q); }
    HRESULT WINAPI CheckDepthStencilMatch(UINT a, D3DDEVTYPE t, D3DFORMAT f1, D3DFORMAT f2, D3DFORMAT f3) { return inner->CheckDepthStencilMatch(a, t, f1, f2, f3); }
    HRESULT WINAPI CheckDeviceFormatConversion(UINT a, D3DDEVTYPE t, D3DFORMAT f1, D3DFORMAT f2) { return inner->CheckDeviceFormatConversion(a, t, f1, f2); }
    HRESULT WINAPI GetDeviceCaps(UINT a, D3DDEVTYPE t, D3DCAPS9* c) { return inner->GetDeviceCaps(a, t, c); }
    HMONITOR WINAPI GetAdapterMonitor(UINT a) { return inner->GetAdapterMonitor(a); }

    HRESULT WINAPI CreateDevice(UINT adapter, D3DDEVTYPE type, HWND hFocus, DWORD flags,
                                D3DPRESENT_PARAMETERS* pp, IDirect3DDevice9** out)
    {
        if (!pp || !out) return D3DERR_INVALIDCALL;
        if (hFocus && IsWindow(hFocus)) g_hwnd = hFocus;
        D3DPRESENT_PARAMETERS p = *pp;
        ForceWindowed(&p);
        HRESULT hr = g_realCreateDevice(inner, adapter, type, hFocus, flags, &p, out);
        Log("CreateDevice(windowed=%d %ux%u interval=0x%X) -> %ux%u windowed, hr=0x%08X",
            pp->Windowed, pp->BackBufferWidth, pp->BackBufferHeight, pp->PresentationInterval, g_w, g_h, hr);
        if (SUCCEEDED(hr) && *out) { g_lastPP = p; HookDeviceReset(*out); HookPresents(*out); }
        return hr;
    }

private:
    IDirect3D9* inner;
    volatile LONG ref;
};

static IDirect3D9* WINAPI Hook_Direct3DCreate9(UINT sdk)
{
    HMODULE d3d = GetModuleHandleA("d3d9.dll");
    PFN_Create9 real = d3d ? (PFN_Create9)g_realGPA(d3d, "Direct3DCreate9") : NULL;
    IDirect3D9* inner = real ? real(sdk) : NULL;
    if (!inner) return NULL;
    g_realCreateDevice = (PFN_CreateDevice)(*(void***)inner)[16];
    return new D3D9Proxy(inner);
}

// ---------------------------------------------------------------- GetProcAddress IAT hook
static FARPROC WINAPI Stub_GetProcAddress(HMODULE mod, LPCSTR name)
{
    if ((ULONG_PTR)name > 0xFFFF && !_stricmp(name, "Direct3DCreate9"))
        return (FARPROC)&Hook_Direct3DCreate9;
    return g_realGPA(mod, name);
}

static int PatchIATByName(HMODULE mod, const char* dllName, const char* fnName, void* repl)
{
    BYTE* base = (BYTE*)mod;
    IMAGE_DOS_HEADER* dos = (IMAGE_DOS_HEADER*)base;
    if (!dos || dos->e_magic != IMAGE_DOS_SIGNATURE) return 0;
    IMAGE_NT_HEADERS32* nt = (IMAGE_NT_HEADERS32*)(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) return 0;

    DWORD rva = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT].VirtualAddress;
    if (!rva) return 0;

    for (IMAGE_IMPORT_DESCRIPTOR* imp = (IMAGE_IMPORT_DESCRIPTOR*)(base + rva); imp->Name; ++imp) {
        const char* dll = (const char*)(base + imp->Name);
        if (_stricmp(dll, dllName) != 0) continue;

        IMAGE_THUNK_DATA32* oft = (IMAGE_THUNK_DATA32*)(base + (imp->OriginalFirstThunk ? imp->OriginalFirstThunk : imp->FirstThunk));
        IMAGE_THUNK_DATA32* ft = (IMAGE_THUNK_DATA32*)(base + imp->FirstThunk);
        for (; oft->u1.AddressOfData; ++oft, ++ft) {
            if (oft->u1.Ordinal & IMAGE_ORDINAL_FLAG32) continue;
            IMAGE_IMPORT_BY_NAME* ibn = (IMAGE_IMPORT_BY_NAME*)(base + oft->u1.AddressOfData);
            if (_stricmp((const char*)ibn->Name, fnName) != 0) continue;

            DWORD old = 0;
            if (!VirtualProtect(&ft->u1.Function, 4, PAGE_READWRITE, &old)) {
                return 0;
            }
            ft->u1.Function = (DWORD)(DWORD_PTR)repl;
            VirtualProtect(&ft->u1.Function, 4, old, &old);
            return 1;
        }
    }
    return 0;
}

// ---------------------------------------------------------------- crash log / panic key
static LONG WINAPI VehHandler(PEXCEPTION_POINTERS ep)
{
    if (ep->ExceptionRecord->ExceptionCode == 0xC0000005) {
        CrashLog("access violation at 0x%08X (target 0x%08X), window %dx%d",
                 (unsigned)(DWORD_PTR)ep->ExceptionRecord->ExceptionAddress,
                 (unsigned)ep->ExceptionRecord->ExceptionInformation[1], g_w, g_h);
        DWORD* ebp = (DWORD*)(DWORD_PTR)ep->ContextRecord->Ebp;
        for (int i = 0; i < 16 && ebp && !IsBadReadPtr(ebp, 8); ++i) {
            CrashLog("   #%02d 0x%08X", i, (unsigned)ebp[1]);
            if ((DWORD_PTR)ebp[0] <= (DWORD_PTR)ebp) break;
            ebp = (DWORD*)(DWORD_PTR)ebp[0];
        }
    }
    return EXCEPTION_CONTINUE_SEARCH;
}

// Ctrl+Alt+F12 kills the game. Because when it hangs it takes your whole screen hostage.
static DWORD WINAPI HotkeyThread(LPVOID)
{
    if (!RegisterHotKey(NULL, 1, MOD_CONTROL | MOD_ALT | MOD_NOREPEAT, VK_F12))
        return 0;
    MSG msg;
    while (GetMessageA(&msg, NULL, 0, 0))
        if (msg.message == WM_HOTKEY)
            TerminateProcess(GetCurrentProcess(), 0);
    return 0;
}

static DWORD WINAPI InitThread(LPVOID)
{
    // Loading screens block the game's one and only thread for seconds at a time. Without this,
    // Windows ghosts the window and slaps "(Not Responding)" on it every single load. It's
    // loading, Windows, not dead. Shut up.
    DisableProcessWindowsGhosting();
    LoadConfig();
    SetGameResolution();
    Sleep(120); // let the loader finish binding the exe's IAT. yes it's a sleep. no I don't care

    g_realGPA = (PFN_GetProcAddress)GetProcAddress(GetModuleHandleA("kernel32.dll"), "GetProcAddress");
    int ok = PatchIATByName(GetModuleHandleA(NULL), "KERNEL32.dll", "GetProcAddress", (void*)&Stub_GetProcAddress);
    Log("hook loaded (pid %lu), GetProcAddress hook: %s", GetCurrentProcessId(), ok ? "OK" : "FAILED");
    if (g_vsync == 2) {
        HMODULE exe = GetModuleHandleA(NULL), k32 = GetModuleHandleA("kernel32.dll");
        g_realCreateFileA  = (PFN_CreateFileA)GetProcAddress(k32, "CreateFileA");
        g_realCreateFileW  = (PFN_CreateFileW)GetProcAddress(k32, "CreateFileW");
        g_realReadFile     = (PFN_ReadFile)GetProcAddress(k32, "ReadFile");
        g_realReadFileEx   = (PFN_ReadFileEx)GetProcAddress(k32, "ReadFileEx");
        g_realCloseHandle  = (PFN_CloseHandle)GetProcAddress(k32, "CloseHandle");
        int n = PatchIATByName(exe, "KERNEL32.dll", "CreateFileA", (void*)&Hook_CreateFileA)
              + PatchIATByName(exe, "KERNEL32.dll", "CreateFileW", (void*)&Hook_CreateFileW)
              + PatchIATByName(exe, "KERNEL32.dll", "ReadFile",    (void*)&Hook_ReadFile)
              + PatchIATByName(exe, "KERNEL32.dll", "ReadFileEx",  (void*)&Hook_ReadFileEx)
              + PatchIATByName(exe, "KERNEL32.dll", "CloseHandle", (void*)&Hook_CloseHandle);
        Log("smart vsync: %d/5 file hooks", n);
    }

    AddVectoredExceptionHandler(1, VehHandler);
    CreateThread(NULL, 0, HotkeyThread, NULL, 0, NULL);
    return 0;
}

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID)
{
    if (reason == DLL_PROCESS_ATTACH) {
        g_self = inst;
        DisableThreadLibraryCalls(inst);
        InitializeCriticalSection(&g_lock);
        CreateThread(NULL, 0, InitThread, NULL, 0, NULL);
    }
    return TRUE;
}
