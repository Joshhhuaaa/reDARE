/* main.cpp -- Win32 + D3D11 shell for reDAREgui: window, pickers, waveOut playback, title bar. The
 * D3D and message-loop half stays close to Dear ImGui's example_win32_directx11 so it can be re-synced. */
#include "imgui.h"
#include "imgui_impl_win32.h"
#include "imgui_impl_dx11.h"
#include "browser.h"
#include <d3d11.h>
#include <windows.h>
#include <commdlg.h>
#include <mmsystem.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <stdlib.h>
#include <string.h>
#include <atomic>
#include <mutex>
#include <thread>
#include "audio_ring.h"

static ID3D11Device            *g_pd3dDevice = nullptr;
static ID3D11DeviceContext     *g_pd3dDeviceContext = nullptr;
static IDXGISwapChain          *g_pSwapChain = nullptr;
static bool                     g_SwapChainOccluded = false;
static UINT                     g_ResizeWidth = 0, g_ResizeHeight = 0;
static ID3D11RenderTargetView  *g_mainRenderTargetView = nullptr;
static HWND                     g_hwnd;

void redare_set_title(const char *title)
{
    if (g_hwnd && title) ::SetWindowTextA(g_hwnd, title);
}

static bool CreateDeviceD3D(HWND hWnd);
static void CleanupDeviceD3D();
static void CreateRenderTarget();
static void CleanupRenderTarget();
static LRESULT WINAPI WndProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

/* all three pickers are the Vista+ Common Item Dialog, for one look; IFileSaveDialog derives from
 * the same IFileDialog, so one function serves all three */
enum { PICK_FILE, PICK_FOLDER, PICK_SAVE, PICK_FILTERED, PICK_SAVE_PROJECT, PICK_OPEN };
static const char *g_filt_desc, *g_filt_pat;   /* PICK_FILTERED: set by the caller for one call */
/* multi: several files at once, path i at multi + i*stride, at most max of them; the count is returned */
static int pick_shell(int mode, char *io_path, int cap, char *multi = nullptr, int stride = 0, int max = 0)
{
    const int folders = (mode == PICK_FOLDER);
    IFileDialog *dlg = nullptr;
    const int saving = (mode == PICK_SAVE || mode == PICK_SAVE_PROJECT);
    HRESULT hr = saving
        ? ::CoCreateInstance(CLSID_FileSaveDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dlg))
        : ::CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dlg));
    if (FAILED(hr) || !dlg)
        return 0;

    DWORD opts = 0;
    if (SUCCEEDED(dlg->GetOptions(&opts))) {
        opts |= FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST | FOS_NOCHANGEDIR;
        if (mode == PICK_FOLDER)     opts |= FOS_PICKFOLDERS;
        else if (saving)             opts |= FOS_OVERWRITEPROMPT;
        else                         opts |= FOS_FILEMUSTEXIST;
        if (multi)                   opts |= FOS_ALLOWMULTISELECT;
        dlg->SetOptions(opts);
    }
    if (mode == PICK_FILTERED) {
        /* one caller-given filter, then everything: the WAV to import, the .SS0 to replace with */
        wchar_t wd[128], wp[256];
        ::MultiByteToWideChar(CP_UTF8, 0, g_filt_desc ? g_filt_desc : "Files", -1, wd, 128);
        ::MultiByteToWideChar(CP_UTF8, 0, g_filt_pat ? g_filt_pat : "*.*", -1, wp, 256);
        const COMDLG_FILTERSPEC filt[] = { { wd, wp }, { L"All files", L"*.*" } };
        dlg->SetFileTypes(2, filt);
    } else if (mode == PICK_SAVE_PROJECT) {
        static const COMDLG_FILTERSPEC filt[] = {
            { L"reDARE project", L"*.redare" },
            { L"All files",      L"*.*" },
        };
        dlg->SetFileTypes(2, filt);
        dlg->SetDefaultExtension(L"redare");
    } else if (mode == PICK_OPEN) {
        static const COMDLG_FILTERSPEC filt[] = {
            { L"DARE containers and projects", L"*.SM0;*.LM0;*.SM1;*.LM1;*.SM2;*.LM2;*.SM3;*.LM3;"
                                               L"*.SM4;*.LM4;*.SM5;*.LM5;*.SM6;*.LM6;*.SM7;*.LM7;*.redare" },
            { L"reDARE projects", L"*.redare" },
            { L"All files",       L"*.*" },
        };
        dlg->SetFileTypes(3, filt);
    } else if (!folders) {
        static const COMDLG_FILTERSPEC filt[] = {
            /* every platform digit tree.c name_is_map accepts: 0 PC, 1 PS2, 2 Xbox, 3 GameCube,
             * 4 Xbox 360 / PSP, 5 3DS, 6 PS3, 7 Wii */
            { L"DARE containers", L"*.SM0;*.LM0;*.SM1;*.LM1;*.SM2;*.LM2;*.SM3;*.LM3;"
                                  L"*.SM4;*.LM4;*.SM5;*.LM5;*.SM6;*.LM6;*.SM7;*.LM7" },
            { L"All files",       L"*.*" },
        };
        dlg->SetFileTypes(2, filt);
    }

    /* seed from the box: for a file that means its folder plus the name, for a folder itself */
    if (io_path && io_path[0]) {
        char dir[1024];
        lstrcpynA(dir, io_path, (int)sizeof dir);
        const char *leaf = nullptr;
        char *a = strrchr(dir, '\\'), *b = strrchr(dir, '/');
        char *cut = b > a ? b : a;
        /* the container box takes either, so a folder pick can be seeded with a file path */
        DWORD at = folders ? ::GetFileAttributesA(dir) : INVALID_FILE_ATTRIBUTES;
        if (folders ? (cut && at != INVALID_FILE_ATTRIBUTES && !(at & FILE_ATTRIBUTE_DIRECTORY))
                    : (cut != nullptr)) {
            *cut = 0;
            if (!folders) leaf = io_path + (cut - dir) + 1;
        }
        wchar_t w[1024];
        if (dir[0] && ::MultiByteToWideChar(CP_ACP, 0, dir, -1, w, 1024)) {
            IShellItem *si = nullptr;
            if (SUCCEEDED(::SHCreateItemFromParsingName(w, nullptr, IID_PPV_ARGS(&si))) && si) {
                dlg->SetFolder(si);
                si->Release();
            }
        }
        if (leaf && *leaf && ::MultiByteToWideChar(CP_ACP, 0, leaf, -1, w, 1024))
            dlg->SetFileName(w);
    }

    int ok = 0;
    if (multi && SUCCEEDED(dlg->Show(::GetActiveWindow()))) {
        IFileOpenDialog *od = nullptr; IShellItemArray *arr = nullptr; DWORD n = 0;
        if (SUCCEEDED(dlg->QueryInterface(IID_PPV_ARGS(&od))) && SUCCEEDED(od->GetResults(&arr)) && SUCCEEDED(arr->GetCount(&n)))
            for (DWORD i = 0; i < n && ok < max; i++) {
                IShellItem *it = nullptr; PWSTR wpath = nullptr;
                if (FAILED(arr->GetItemAt(i, &it)) || !it) continue;
                if (SUCCEEDED(it->GetDisplayName(SIGDN_FILESYSPATH, &wpath)) && wpath) {
                    if (::WideCharToMultiByte(CP_ACP, 0, wpath, -1, multi + (size_t)ok * stride, stride, nullptr, nullptr)) ok++;
                    ::CoTaskMemFree(wpath);
                }
                it->Release();
            }
        if (arr) arr->Release();
        if (od) od->Release();
    } else if (!multi && SUCCEEDED(dlg->Show(::GetActiveWindow()))) {
        IShellItem *res = nullptr;
        if (SUCCEEDED(dlg->GetResult(&res)) && res) {
            PWSTR wpath = nullptr;
            if (SUCCEEDED(res->GetDisplayName(SIGDN_FILESYSPATH, &wpath)) && wpath) {
                if (::WideCharToMultiByte(CP_ACP, 0, wpath, -1, io_path, cap, nullptr, nullptr))
                    ok = 1;
                ::CoTaskMemFree(wpath);
            }
            res->Release();
        }
    }
    dlg->Release();
    return ok;
}

int redare_pick_folder(char *io_path, int cap) { return pick_shell(PICK_FOLDER, io_path, cap); }
int redare_pick_file  (char *io_path, int cap) { return pick_shell(PICK_FILE,   io_path, cap); }
int redare_pick_save  (char *io_path, int cap) { return pick_shell(PICK_SAVE,   io_path, cap); }
int redare_pick_save_project(char *io_path, int cap){ return pick_shell(PICK_SAVE_PROJECT, io_path, cap); }
int redare_pick_open(char *io_path, int cap)   { return pick_shell(PICK_OPEN,   io_path, cap); }
int redare_pick_file_filtered(char *io_path, int cap, const char *desc, const char *patterns)
{ g_filt_desc = desc; g_filt_pat = patterns; int r = pick_shell(PICK_FILTERED, io_path, cap); g_filt_desc = g_filt_pat = nullptr; return r; }
int redare_pick_files_filtered(char *seed, char *out, int stride, int max, const char *desc, const char *patterns)
{ g_filt_desc = desc; g_filt_pat = patterns; int r = pick_shell(PICK_FILTERED, seed, 0, out, stride, max); g_filt_desc = g_filt_pat = nullptr; return r; }

/* preview playback: waveOut fed a few short buffers by a thread, refilled as each drains
 * (audio_ring.h decides what goes in them); Stop is a reset and nothing restarts it */
enum { NBUF = 4 };
static HWAVEOUT          g_wo;
static WAVEHDR           g_hdr[NBUF];
static bool              g_busy[NBUF];
static int16_t          *g_bufmem[NBUF];
static long              g_bufcap;              /* frames per buffer */
static HANDLE            g_evt;                 /* signaled by the device as a buffer drains */
static std::thread       g_feeder;
static std::atomic<bool> g_quit;
static std::mutex        g_amx;                 /* the ring, the headers and g_busy */
static AudioRing         g_ring;
static int16_t          *g_abuf;                /* the clip, owned here */
static long              g_loopfrom = -1;       /* outlives a clip: the transport's Loop box */
static float             g_vol = 0.5f;

static void apply_volume(void)
{
    if (!g_wo) return;
    DWORD w = (DWORD)(g_vol * 65535.0f + 0.5f);
    ::waveOutSetVolume(g_wo, (w << 16) | w);
}

void redare_audio_volume(float v)
{
    g_vol = v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v);
    apply_volume();
}

/* under g_amx: buffer i refilled and queued, or left idle when the clip has nothing left */
static void queue_buf(int i)
{
    if (g_hdr[i].dwFlags & WHDR_PREPARED) ::waveOutUnprepareHeader(g_wo, &g_hdr[i], sizeof g_hdr[i]);
    long got = g_ring.fill(g_bufmem[i], g_bufcap);
    g_busy[i] = false;
    if (got <= 0) return;
    ZeroMemory(&g_hdr[i], sizeof g_hdr[i]);
    g_hdr[i].lpData = (LPSTR)g_bufmem[i];
    g_hdr[i].dwBufferLength = (DWORD)(got * g_ring.ch * 2);
    if (::waveOutPrepareHeader(g_wo, &g_hdr[i], sizeof g_hdr[i]) != MMSYSERR_NOERROR) return;
    g_busy[i] = ::waveOutWrite(g_wo, &g_hdr[i], sizeof g_hdr[i]) == MMSYSERR_NOERROR;
}

static void feed(void)
{
    while (!g_quit) {
        ::WaitForSingleObject(g_evt, 20);
        if (g_quit) break;
        std::lock_guard<std::mutex> lk(g_amx);
        for (int i = 0; i < NBUF; i++)
            if (g_busy[i] && (g_hdr[i].dwFlags & WHDR_DONE)) queue_buf(i);
    }
}

/* under g_amx: everything queued is dropped and the feed starts again at `frame` */
static void restart_at(long frame)
{
    ::waveOutReset(g_wo);                       /* also zeroes the device's position */
    for (int i = 0; i < NBUF; i++) g_busy[i] = false;
    g_ring.reset(frame);
    for (int i = 0; i < NBUF; i++) queue_buf(i);
}

int redare_audio_seek(long frame)
{
    if (!g_wo) return 1;
    std::lock_guard<std::mutex> lk(g_amx);
    if (frame >= g_ring.total) frame = g_ring.total > 0 ? g_ring.total - 1 : 0;
    restart_at(frame);
    return 0;
}

void redare_audio_loop(long from)
{
    std::lock_guard<std::mutex> lk(g_amx);
    g_loopfrom = from;
    g_ring.loopfrom = from;
}

void redare_audio_stop(void)
{
    if (g_feeder.joinable()) { g_quit = true; ::SetEvent(g_evt); g_feeder.join(); }
    if (g_wo) {
        ::waveOutReset(g_wo);
        for (int i = 0; i < NBUF; i++)
            if (g_hdr[i].dwFlags & WHDR_PREPARED) ::waveOutUnprepareHeader(g_wo, &g_hdr[i], sizeof g_hdr[i]);
        ::waveOutClose(g_wo);
        g_wo = nullptr;
    }
    for (int i = 0; i < NBUF; i++) { ZeroMemory(&g_hdr[i], sizeof g_hdr[i]); g_busy[i] = false; free(g_bufmem[i]); g_bufmem[i] = nullptr; }
    if (g_evt) { ::CloseHandle(g_evt); g_evt = nullptr; }
    free(g_abuf); g_abuf = nullptr;
    g_ring = AudioRing();
}

int redare_audio_play(const int16_t *pcm, int nsamp, int ch, int rate)
{
    redare_audio_stop();
    if (!pcm || nsamp <= 0) return 1;
    if (ch < 1) ch = 1;
    if (ch > 2) ch = 2;
    if (rate < 1000) rate = 22050;

    WAVEFORMATEX wf;
    ZeroMemory(&wf, sizeof wf);
    wf.wFormatTag      = WAVE_FORMAT_PCM;
    wf.nChannels       = (WORD)ch;
    wf.nSamplesPerSec  = (DWORD)rate;
    wf.wBitsPerSample  = 16;
    wf.nBlockAlign     = (WORD)(ch * 2);
    wf.nAvgBytesPerSec = (DWORD)rate * wf.nBlockAlign;
    g_evt = ::CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (!g_evt || ::waveOutOpen(&g_wo, WAVE_MAPPER, &wf, (DWORD_PTR)g_evt, 0, CALLBACK_EVENT) != MMSYSERR_NOERROR) {
        g_wo = nullptr; redare_audio_stop();
        return 1;
    }

    g_abuf = (int16_t*)malloc((size_t)nsamp * sizeof(int16_t));
    /* 40 ms a buffer, four queued: Stop and a scrub answer within a frame or two, and the feed has
     * three buffers of slack before the device could run dry */
    g_bufcap = rate / 25 < 512 ? 512 : rate / 25;
    for (int i = 0; i < NBUF; i++) g_bufmem[i] = (int16_t*)malloc((size_t)g_bufcap * ch * sizeof(int16_t));
    if (!g_abuf || !g_bufmem[NBUF - 1]) { redare_audio_stop(); return 1; }
    memcpy(g_abuf, pcm, (size_t)nsamp * sizeof(int16_t));
    apply_volume();
    {
        std::lock_guard<std::mutex> lk(g_amx);
        g_ring.start(g_abuf, nsamp / ch, ch);
        g_ring.loopfrom = g_loopfrom;
        restart_at(0);
    }
    g_quit = false;
    g_feeder = std::thread(feed);
    return 0;
}

int redare_audio_playing(void)
{
    if (!g_wo) return 0;
    std::lock_guard<std::mutex> lk(g_amx);
    for (int i = 0; i < NBUF; i++) if (g_busy[i] && !(g_hdr[i].dwFlags & WHDR_DONE)) return 1;
    return !g_ring.exhausted();
}

long redare_audio_position(void)
{
    if (!g_wo) return 0;
    MMTIME mt;
    ZeroMemory(&mt, sizeof mt);
    mt.wType = TIME_SAMPLES;
    std::lock_guard<std::mutex> lk(g_amx);
    if (::waveOutGetPosition(g_wo, &mt, sizeof mt) != MMSYSERR_NOERROR || mt.wType != TIME_SAMPLES)
        return g_ring.position(0);
    return g_ring.position((unsigned long long)mt.u.sample);
}

/* the project links /SUBSYSTEM:WINDOWS with mainCRTStartup, so this is a windowed program that
 * still gets a normal argv -- and stays the upstream example's entry point */
int main(int argc, char **argv)
{
    ::OleInitialize(nullptr);           /* BIF_NEWDIALOGSTYLE needs COM on this thread */
    ImGui_ImplWin32_EnableDpiAwareness();
    float main_scale = ImGui_ImplWin32_GetDpiScaleForMonitor(
        ::MonitorFromPoint(POINT{ 0, 0 }, MONITOR_DEFAULTTOPRIMARY));

    /* 101 is IDI_REDARE in reDAREgui.rc; the resource alone only gets Explorer to show it, the
     * window class is what puts it on the title bar and the taskbar */
    HINSTANCE inst = ::GetModuleHandle(nullptr);
    HICON ico = ::LoadIconW(inst, MAKEINTRESOURCEW(101));
    WNDCLASSEXW wc = { sizeof(wc), CS_CLASSDC, WndProc, 0L, 0L,
                       inst, ico, nullptr, nullptr, nullptr,
                       L"reDAREgui", ico };
    ::RegisterClassExW(&wc);
    HWND hwnd = ::CreateWindowW(wc.lpszClassName, L"reDARE", WS_OVERLAPPEDWINDOW,
                                100, 100, (int)(1280 * main_scale), (int)(800 * main_scale),
                                nullptr, nullptr, wc.hInstance, nullptr);

    g_hwnd = hwnd;
    if (!CreateDeviceD3D(hwnd)) {
        CleanupDeviceD3D();
        ::UnregisterClassW(wc.lpszClassName, wc.hInstance);
        return 1;
    }
    ::ShowWindow(hwnd, SW_SHOWDEFAULT);
    ::UpdateWindow(hwnd);

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO &io = ImGui::GetIO();
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    ImGui::StyleColorsDark();
    ImGuiStyle &style = ImGui::GetStyle();
    redare_browser_apply_theme();   /* olive instead of the dark style's blue (browser.cpp) */
    style.ScaleAllSizes(main_scale);
    style.FontScaleDpi = main_scale;

    ImGui_ImplWin32_Init(hwnd);
    ImGui_ImplDX11_Init(g_pd3dDevice, g_pd3dDeviceContext);

    {   char home[MAX_PATH]; DWORD n = ::GetModuleFileNameA(nullptr, home, MAX_PATH);
        if (n > 0 && n < MAX_PATH) { char *s = strrchr(home, '\\'); if (s) *s = 0; redare_browser_home(home); } }
    if (argc > 1) redare_browser_open(argv[1], argc > 2 ? argv[2] : nullptr);

    const ImVec4 clear_color = ImVec4(0.10f, 0.11f, 0.13f, 1.00f);
    bool done = false;
    while (!done) {
        MSG msg;
        while (::PeekMessage(&msg, nullptr, 0U, 0U, PM_REMOVE)) {
            ::TranslateMessage(&msg);
            ::DispatchMessage(&msg);
            if (msg.message == WM_QUIT) done = true;
        }
        if (done) break;

        if (g_SwapChainOccluded && g_pSwapChain->Present(0, DXGI_PRESENT_TEST) == DXGI_STATUS_OCCLUDED) {
            ::Sleep(10);
            continue;
        }
        g_SwapChainOccluded = false;

        if (g_ResizeWidth != 0 && g_ResizeHeight != 0) {
            CleanupRenderTarget();
            g_pSwapChain->ResizeBuffers(0, g_ResizeWidth, g_ResizeHeight, DXGI_FORMAT_UNKNOWN, 0);
            g_ResizeWidth = g_ResizeHeight = 0;
            CreateRenderTarget();
        }

        ImGui_ImplDX11_NewFrame();
        ImGui_ImplWin32_NewFrame();
        ImGui::NewFrame();

        redare_browser_frame();
        if (redare_browser_quit()) done = true;

        ImGui::Render();
        const float rgba[4] = { clear_color.x * clear_color.w, clear_color.y * clear_color.w,
                                clear_color.z * clear_color.w, clear_color.w };
        g_pd3dDeviceContext->OMSetRenderTargets(1, &g_mainRenderTargetView, nullptr);
        g_pd3dDeviceContext->ClearRenderTargetView(g_mainRenderTargetView, rgba);
        ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());

        HRESULT hr = g_pSwapChain->Present(1, 0);
        g_SwapChainOccluded = (hr == DXGI_STATUS_OCCLUDED);
    }

    redare_browser_shutdown();
    redare_audio_stop();
    ImGui_ImplDX11_Shutdown();
    ImGui_ImplWin32_Shutdown();
    ImGui::DestroyContext();
    CleanupDeviceD3D();
    ::DestroyWindow(hwnd);
    ::UnregisterClassW(wc.lpszClassName, wc.hInstance);
    ::OleUninitialize();
    return 0;
}

static bool CreateDeviceD3D(HWND hWnd)
{
    DXGI_SWAP_CHAIN_DESC sd;
    ZeroMemory(&sd, sizeof(sd));
    sd.BufferCount = 2;
    sd.BufferDesc.Width = 0;
    sd.BufferDesc.Height = 0;
    sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.BufferDesc.RefreshRate.Numerator = 60;
    sd.BufferDesc.RefreshRate.Denominator = 1;
    sd.Flags = DXGI_SWAP_CHAIN_FLAG_ALLOW_MODE_SWITCH;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.OutputWindow = hWnd;
    sd.SampleDesc.Count = 1;
    sd.SampleDesc.Quality = 0;
    sd.Windowed = TRUE;
    sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;

    UINT createDeviceFlags = 0;
    D3D_FEATURE_LEVEL featureLevel;
    const D3D_FEATURE_LEVEL featureLevelArray[2] = { D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_0 };
    HRESULT res = D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
        createDeviceFlags, featureLevelArray, 2, D3D11_SDK_VERSION, &sd, &g_pSwapChain,
        &g_pd3dDevice, &featureLevel, &g_pd3dDeviceContext);
    if (res == DXGI_ERROR_UNSUPPORTED)
        res = D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_WARP, nullptr,
            createDeviceFlags, featureLevelArray, 2, D3D11_SDK_VERSION, &sd, &g_pSwapChain,
            &g_pd3dDevice, &featureLevel, &g_pd3dDeviceContext);
    if (res != S_OK) return false;

    CreateRenderTarget();
    return true;
}

static void CleanupDeviceD3D()
{
    CleanupRenderTarget();
    if (g_pSwapChain)        { g_pSwapChain->Release();        g_pSwapChain = nullptr; }
    if (g_pd3dDeviceContext) { g_pd3dDeviceContext->Release(); g_pd3dDeviceContext = nullptr; }
    if (g_pd3dDevice)        { g_pd3dDevice->Release();        g_pd3dDevice = nullptr; }
}

static void CreateRenderTarget()
{
    ID3D11Texture2D *pBackBuffer;
    g_pSwapChain->GetBuffer(0, IID_PPV_ARGS(&pBackBuffer));
    g_pd3dDevice->CreateRenderTargetView(pBackBuffer, nullptr, &g_mainRenderTargetView);
    pBackBuffer->Release();
}

static void CleanupRenderTarget()
{
    if (g_mainRenderTargetView) { g_mainRenderTargetView->Release(); g_mainRenderTargetView = nullptr; }
}

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

static LRESULT WINAPI WndProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam)
{
    if (ImGui_ImplWin32_WndProcHandler(hWnd, msg, wParam, lParam))
        return true;

    switch (msg) {
    case WM_SIZE:
        if (wParam == SIZE_MINIMIZED) return 0;
        g_ResizeWidth  = (UINT)LOWORD(lParam);
        g_ResizeHeight = (UINT)HIWORD(lParam);
        return 0;
    case WM_SYSCOMMAND:
        if ((wParam & 0xfff0) == SC_KEYMENU) return 0;
        break;
    case WM_CLOSE:
        if (!redare_browser_can_close()) return 0;
        break;
    case WM_DESTROY:
        ::PostQuitMessage(0);
        return 0;
    }
    return ::DefWindowProcW(hWnd, msg, wParam, lParam);
}
