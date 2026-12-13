// ============================================================================
// main.cpp —— 子弹秒杀控制台（独立 EXE，不注入、不挂 CE）
//
//   窗口   ：Win32 + DX11 + ImGui（ImGui 源码随工程，不依赖 vcpkg）
//   内存   ：全部走 PhysMem 内核通道（R3.lib），程序里没有 OpenProcess
//   线程   ：主线程画界面；worker 线程跑 crs::Instakill::Loop()
//   热键   ：F7 开关 / F5 重扫 / F9 报告（全局，游戏里也生效）
//
// 启动后必须做的一件事：点"加载驱动"（或让它在启动时自动加载）。
// 驱动加载失败一般是权限/签名策略问题，见 README。
// ============================================================================
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <d3d11.h>
#include <shellapi.h>
#include <gdiplus.h>
#include <vector>

#include "imgui/imgui.h"
#include "imgui/backends/imgui_impl_dx11.h"
#include "imgui/backends/imgui_impl_win32.h"

#include "crs/instakill.h"
#include "crs/offsets.h"
#include "crs/esp.h"
#include "crs/aim.h"
#include "crs/weapon.h"
#include "mem/crsed_drv.h"
#include "mem/gdrv.h"
#include "mem/phys_mem.h"
#include "ui/panel.h"
#include "ui/fonts.h"
#include "ui_theme.h"

#include <atomic>
#include <thread>

// ---------------------------------------------------------------- D3D 全局
static ID3D11Device*           g_pd3dDevice           = nullptr;
static ID3D11DeviceContext*    g_pd3dDeviceContext    = nullptr;
static IDXGISwapChain*         g_pSwapChain            = nullptr;
static ID3D11RenderTargetView* g_mainRenderTargetView = nullptr;

// ---------------------------------------------------------------- 界面存图（F12）
// 直接把 swapchain 回读成 PNG：不依赖窗口是否被遮挡，客户报问题时也能自己存图。
static volatile LONG g_shotRequest = 0;
static int g_shotFrames = -1;   // --shot：渲染 N 帧后存图并退出（自动化截图用）

static int GetEncoderClsidPng(CLSID* out) {
    UINT num = 0, size = 0;
    Gdiplus::GetImageEncodersSize(&num, &size);
    if (size == 0) return -1;
    std::vector<BYTE> buf(size);
    Gdiplus::ImageCodecInfo* codecs = (Gdiplus::ImageCodecInfo*)buf.data();
    Gdiplus::GetImageEncoders(num, size, codecs);
    for (UINT i = 0; i < num; ++i) {
        if (wcscmp(codecs[i].MimeType, L"image/png") == 0) { *out = codecs[i].Clsid; return (int)i; }
    }
    return -1;
}

static bool SaveBackbufferToPng(const wchar_t* path) {
    if (!g_pSwapChain || !g_pd3dDevice || !g_pd3dDeviceContext) return false;
    ID3D11Texture2D* back = nullptr;
    if (FAILED(g_pSwapChain->GetBuffer(0, IID_PPV_ARGS(&back))) || !back) return false;

    D3D11_TEXTURE2D_DESC desc = {};
    back->GetDesc(&desc);
    D3D11_TEXTURE2D_DESC sd = desc;
    sd.Usage = D3D11_USAGE_STAGING;
    sd.BindFlags = 0;
    sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    sd.MiscFlags = 0;

    ID3D11Texture2D* staging = nullptr;
    if (FAILED(g_pd3dDevice->CreateTexture2D(&sd, nullptr, &staging))) { back->Release(); return false; }
    g_pd3dDeviceContext->CopyResource(staging, back);

    bool ok = false;
    Gdiplus::GdiplusStartupInput gsi;
    ULONG_PTR token = 0;
    if (Gdiplus::GdiplusStartup(&token, &gsi, nullptr) == Gdiplus::Ok) {
        D3D11_MAPPED_SUBRESOURCE ms = {};
        if (SUCCEEDED(g_pd3dDeviceContext->Map(staging, 0, D3D11_MAP_READ, 0, &ms))) {
            const INT w = (INT)desc.Width, h = (INT)desc.Height;
            Gdiplus::Bitmap bmp(w, h, PixelFormat32bppARGB);
            Gdiplus::BitmapData bd = {};
            Gdiplus::Rect rc(0, 0, w, h);
            if (bmp.LockBits(&rc, Gdiplus::ImageLockModeWrite, PixelFormat32bppARGB, &bd) == Gdiplus::Ok) {
                const bool bgra = (desc.Format == DXGI_FORMAT_B8G8R8A8_UNORM ||
                                   desc.Format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB);
                for (INT y = 0; y < h; ++y) {
                    const BYTE* src = (const BYTE*)ms.pData + (size_t)y * ms.RowPitch;
                    BYTE* dst = (BYTE*)bd.Scan0 + (size_t)y * bd.Stride;
                    if (bgra) {
                        memcpy(dst, src, (size_t)w * 4);
                    } else {
                        for (INT x = 0; x < w; ++x) {
                            dst[x * 4 + 0] = src[x * 4 + 2];
                            dst[x * 4 + 1] = src[x * 4 + 1];
                            dst[x * 4 + 2] = src[x * 4 + 0];
                            dst[x * 4 + 3] = 255;
                        }
                    }
                }
                bmp.UnlockBits(&bd);
                CLSID png = {};
                if (GetEncoderClsidPng(&png) >= 0) ok = (bmp.Save(path, &png, nullptr) == Gdiplus::Ok);
            }
            g_pd3dDeviceContext->Unmap(staging, 0);
        }
        Gdiplus::GdiplusShutdown(token);
    }
    staging->Release();
    back->Release();
    return ok;
}
static UINT                    g_ResizeWidth = 0, g_ResizeHeight = 0;

static crs::Instakill* g_ik = nullptr;

static void CreateRenderTarget() {
    ID3D11Texture2D* backBuffer = nullptr;
    if (FAILED(g_pSwapChain->GetBuffer(0, IID_PPV_ARGS(&backBuffer))) || !backBuffer) return;
    const HRESULT hr = g_pd3dDevice->CreateRenderTargetView(backBuffer, nullptr, &g_mainRenderTargetView);
    backBuffer->Release();
    if (FAILED(hr)) g_mainRenderTargetView = nullptr;   // 后面 Clear 之前会再兜一次
}

static void CleanupRenderTarget() {
    if (g_mainRenderTargetView) { g_mainRenderTargetView->Release(); g_mainRenderTargetView = nullptr; }
}

static bool CreateDeviceD3D(HWND hWnd) {
    DXGI_SWAP_CHAIN_DESC sd = {};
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

    const D3D_FEATURE_LEVEL levels[2] = { D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_0 };
    D3D_FEATURE_LEVEL got = D3D_FEATURE_LEVEL_11_0;

    HRESULT res = D3D11CreateDeviceAndSwapChain(
        nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, levels, 2, D3D11_SDK_VERSION,
        &sd, &g_pSwapChain, &g_pd3dDevice, &got, &g_pd3dDeviceContext);

    if (res == DXGI_ERROR_UNSUPPORTED) {
        res = D3D11CreateDeviceAndSwapChain(
            nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, levels, 2, D3D11_SDK_VERSION,
            &sd, &g_pSwapChain, &g_pd3dDevice, &got, &g_pd3dDeviceContext);
    }
    if (res != S_OK) return false;

    CreateRenderTarget();
    return true;
}

static void CleanupDeviceD3D() {
    CleanupRenderTarget();
    if (g_pSwapChain)        { g_pSwapChain->Release(); g_pSwapChain = nullptr; }
    if (g_pd3dDeviceContext) { g_pd3dDeviceContext->Release(); g_pd3dDeviceContext = nullptr; }
    if (g_pd3dDevice)        { g_pd3dDevice->Release(); g_pd3dDevice = nullptr; }
}

// 注意：这份 imgui_impl_win32.h 把这条声明包在 #if 0 里了（官方是给老版本留的口子），
// 所以必须自己声明一次。IMGUI_IMPL_API 在这里展开为空，链接名与 .cpp 里的一致。
extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

// ---------------------------------------------------------------- 窗口过程
static LRESULT WINAPI WndProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (ImGui_ImplWin32_WndProcHandler(hWnd, msg, wParam, lParam)) return true;

    switch (msg) {
    case WM_HOTKEY:
        if (g_ik) {
            if (wParam == 1) g_ik->Toggle();
            else if (wParam == 2) g_ik->ForceScan();
            else if (wParam == 3) g_ik->DumpReport();
            else if (wParam == 4) esp::Toggle();          // F8：ESP 总开关
            else if (wParam == 5) weapon::ToggleNoRecoil();   // F6：无后坐力/无扩散
            else if (wParam == 6) esp::PanicHide(5.0f);       // F10：一键隐身 5 秒
            else if (wParam == 7) InterlockedExchange(&g_shotRequest, 1);   // F12：界面存图
            else if (wParam == 8) aim::Toggle();               // F4：自瞄总开关
            else if (wParam == 9) {                            // F3：遮挡采样（找可见性标志位）
                static int visN = 0;
                char vp[64];
                _snprintf_s(vp, sizeof(vp), _TRUNCATE, "vis-%d.txt", ++visN);
                if (esp::DumpVisSample(vp)) g_ik->Log("遮挡样本已存：%s", vp);
                else                        g_ik->Log("遮挡采样失败（没附加/缓存空）");
            }
        }
        return 0;

    case WM_SIZE:
        if (wParam == SIZE_MINIMIZED) return 0;
        g_ResizeWidth  = (UINT)LOWORD(lParam);
        g_ResizeHeight = (UINT)HIWORD(lParam);
        return 0;

    case WM_SYSCOMMAND:
        if ((wParam & 0xfff0) == SC_KEYMENU) return 0;   // 屏蔽 Alt 菜单
        break;

    case WM_CLOSE:
        PostQuitMessage(0);
        return 0;

    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hWnd, msg, wParam, lParam);
}

// ---------------------------------------------------------------- 字体
namespace ui {
ImFont* fSmall = nullptr;
ImFont* fBody  = nullptr;
ImFont* fTitle = nullptr;
}

static void LoadFonts(float dpi) {
    ImGuiIO& io = ImGui::GetIO();
    ImFontConfig cfg;
    cfg.OversampleH = 2;
    cfg.OversampleV = 2;
    cfg.PixelSnapH = true;

    const float k = (dpi > 0.5f ? dpi : 1.0f);
    // MiSans 优先（现代、字距舒服），没有就退微软雅黑/黑体/宋体
    const char* candidates[] = {
        "C:\\Windows\\Fonts\\MiSans-Regular.otf",
        "C:\\Windows\\Fonts\\msyh.ttc",
        "C:\\Windows\\Fonts\\msyh.ttf",
        "C:\\Windows\\Fonts\\simhei.ttf",
        "C:\\Windows\\Fonts\\simsun.ttc",
    };

    // 组件名：ChineseSimplifiedCommon 少了"帧/瞄"等 UI 用字，会渲染成 '?'。
    // 这里把自己 UI 里实际出现的汉字全部加进字形范围，图集仍然很小。
    static const char* kUiChars = u8"一三上下不与且两个中为主之乎也了事亡亮人仍从他代令以们件份伍优会传伤似但位低住体何余依侧保倍倒候值偏做停像先光免兜入全共关其内再写决冷净准几出击函分切列则初删别到制前力功加务动助包化匹区半单卡印即卸压原去参友反发变叠口只可台右号吊同名后向否启告员命和品响哪噪囊回图圆圈在地圾坐垂垃基堆声备复外多大失头套始子字存它安宋完官定实客害容寸对导射小尝就尸尺尾局层屏展工左己已布带帧常干平并序应底度座建开式引张弹强当录影往径很得循微必志快忽态性总恢意感慢戏成我或截户所手才打扩扫找把抖护报拒拟挂按挡捕换授掉排接控推描擎收改放效敌散数整文新方无日早时明易映是显景更最有服未本杀权束条来松板构枪染标栏核框械检模次止正步死残段每求没注活流测淡清渐渲游源滑激点热然片版物状独率环现理生用由画界留略痕的目直看真着瞄瞬知码破础确示离秒移程空窗立端等策签算管箱米类系素紫红级纯线组经结绘给统绪绿缓缺置老而耗背胶胸能自致舒航般色若荐药获菜蓝蔽藏血行补表衬被装要见视角计认让记论设试话请读调败贴资赖走超越跑距路跳身轨轮软载辅辨边过运近还这进远连迹退送选透通速道遮部都配释里重量钮链销锁键闭问间队阻附限除随隐雅零需非面页顶项须题颜驱高黑默鼠";
    static ImVector<ImWchar> ranges;
    static ImFontGlyphRangesBuilder builder;
    builder.AddRanges(io.Fonts->GetGlyphRangesChineseSimplifiedCommon());
    builder.AddText(kUiChars);
    builder.BuildRanges(&ranges);
    const ImWchar* rangesPtr = ranges.Data;

    const float sizes[3] = { 13.0f * k, 15.0f * k, 20.0f * k };   // 小 / 正文 / 标题

    for (int i = 0; i < 5; ++i) {
        if (GetFileAttributesA(candidates[i]) == INVALID_FILE_ATTRIBUTES) continue;
        ui::fSmall = io.Fonts->AddFontFromFileTTF(candidates[i], sizes[0], &cfg, rangesPtr);
        ui::fBody  = io.Fonts->AddFontFromFileTTF(candidates[i], sizes[1], &cfg, rangesPtr);
        ui::fTitle = io.Fonts->AddFontFromFileTTF(candidates[i], sizes[2], &cfg, rangesPtr);
        break;
    }
    if (!ui::fBody) {
        io.Fonts->AddFontDefault();   // 兜底：中文会缺字，但程序能跑
        ui::fBody = io.Fonts->Fonts.empty() ? nullptr : io.Fonts->Fonts[0];
    }
    if (!ui::fSmall) ui::fSmall = ui::fBody;
    if (!ui::fTitle) ui::fTitle = ui::fBody;
    io.FontDefault = ui::fBody;
}

// ---------------------------------------------------------------- 入口
int WINAPI wWinMain(HINSTANCE hInstance, HINSTANCE, PWSTR, int) {
    ImGui_ImplWin32_EnableDpiAwareness();

    // ---- 命令行：--dump 只做结构/组件导出然后退出（自动化用）----
    {
        int argc = 0;
        LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
        bool dumped = false;
        for (int i = 1; argv && i < argc; ++i) {
            if (wcscmp(argv[i], L"--shot") == 0) g_shotFrames = 30;
            if (wcscmp(argv[i], L"--page") == 0 && i + 1 < argc) { ui::SetPage(_wtoi(argv[i + 1])); ++i; }
            if (wcscmp(argv[i], L"--dump") == 0) {
                const bool ok = esp::DumpStructure("esp-struct.txt");
                OutputDebugStringA(ok ? "[dump] ok\n" : "[dump] failed\n");
                dumped = true;
            }
        }
        if (argv) LocalFree(argv);
        if (dumped) return 0;
    }

    WNDCLASSEXW wc = {};
    wc.cbSize        = sizeof(wc);
    wc.style         = CS_CLASSDC;
    wc.lpfnWndProc   = WndProc;
    wc.hInstance     = hInstance;
    wc.hCursor       = LoadCursor(nullptr, IDC_ARROW);
    wc.hIcon         = LoadIcon(nullptr, IDI_APPLICATION);
    wc.lpszClassName = L"CRSEDInstaKillConsole";
    RegisterClassExW(&wc);

    HWND hwnd = CreateWindowW(wc.lpszClassName,
                              L"CRSED 助手",
                              WS_OVERLAPPEDWINDOW,
                              120, 80, 1180, 780,
                              nullptr, nullptr, wc.hInstance, nullptr);
    if (!hwnd) {
        UnregisterClassW(wc.lpszClassName, wc.hInstance);
        return 1;
    }

    if (!CreateDeviceD3D(hwnd)) {
        CleanupDeviceD3D();
        DestroyWindow(hwnd);
        UnregisterClassW(wc.lpszClassName, wc.hInstance);
        MessageBoxW(nullptr, L"D3D11 初始化失败", L"crsed-console", MB_ICONERROR);
        return 2;
    }

    ShowWindow(hwnd, SW_SHOWDEFAULT);
    UpdateWindow(hwnd);

    // 反截图：把控制台窗口也从捕获里排除，别人截图看不到这个面板
    // （Win10 2004+ 的 WDA_EXCLUDEFROMCAPTURE；失败就算了，不影响功能）
#ifndef WDA_EXCLUDEFROMCAPTURE
#define WDA_EXCLUDEFROMCAPTURE 0x00000011
#endif
    SetWindowDisplayAffinity(hwnd, WDA_EXCLUDEFROMCAPTURE);

    // ---------------- ImGui ----------------
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = "crsed-console.ini";
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;

    const float dpi = ImGui_ImplWin32_GetDpiScaleForHwnd(hwnd);
    LoadFonts(dpi);

    // 注意：ApplyTheme() 在 ui_theme.h 里是**全局函数**（namespace Theme 在 41 行就结束了），
    // 所以不能写 Theme::ApplyTheme()
    ApplyTheme();
    ImGui::GetStyle().WindowPadding = ImVec2(16, 14);
    ImGui::GetStyle().ItemSpacing = ImVec2(9, 7);

    ImGui_ImplWin32_Init(hwnd);
    ImGui_ImplDX11_Init(g_pd3dDevice, g_pd3dDeviceContext);

    // ---------------- 引擎 ----------------
    crs::Instakill ik;
    g_ik = &ik;

    ik.Log("程序启动");

    // 启动就确保驱动就绪（不依赖游戏是否已经开）：装服务 → 启动 → 开设备。
    // 已经是"运行中"的话这一步只是打开设备，几乎零开销。
    if (crsd::EnsureReady()) {
        ik.Log("驱动就绪：%s", crsd::LastError());
    } else {
        ik.Log("驱动未就绪：%s", crsd::LastError());
        ik.Log("→ 面板「驱动管理」里可以手工安装；下一条会自动退到 gdrv 通道");
    }

    // 启动时不再主动去装老 R3 驱动（PM_Load）：它签名被吊销（代码完整性 3023），
    // 注定失败，而且每次失败都会往 %TEMP% 释放一个 DXC_*.sys 再被系统拒 —— 纯噪声 + 多余痕迹。
    // 我们的驱动（crsd）优先级最高，Attach() 里会先用它；真的全失败了才在下面补试 R3。

    // 不管哪条通道，都试着附加；能不能读由后端决定
    if (!phys::Attached()) {
        if (phys::Attach(crs::kExe)) {
            ik.Log("已附加：%s", phys::LastError());
            if (phys::CurrentBackend() == phys::Backend::Gdrv) {
                const gdrv::Info gi = gdrv::GetInfo();
                ik.Log("gdrv：nt=0x%llX sysCR3=0x%llX procCR3=0x%llX base=0x%llX",
                       (unsigned long long)gi.ntoskrnl, (unsigned long long)gi.sysCr3,
                       (unsigned long long)gi.procCr3, (unsigned long long)gi.imageBase);
            }
        } else {
            ik.Log("附加失败：%s（进图后会自动重连）", phys::LastError());
            // 不再尝试老 R3 驱动：它签名被吊销注定失败，而且每次尝试都会往 %TEMP% 释放
            // 一个 DXC_*.sys 再建 CR3Driver/DirectXCache 两个服务 → 系统里堆垃圾。
            // 现在只有两条路：我们自己的驱动（crsd）→ gdrv 兜底 → 用户态。
        }
    }

    std::atomic<bool> quit{ false };
    std::thread worker([&ik, &quit]() {
        while (!quit.load()) {
            ik.Loop();
            weapon::Tick();     // 无后坐力 / 无扩散补写（内部限流 400ms）
        }
    });

    // MOD_NOREPEAT：按住不放不会连发，否则 F7 会在开/关之间抖，值容易被留在半路
    RegisterHotKey(hwnd, 1, MOD_NOREPEAT, VK_F7);
    RegisterHotKey(hwnd, 2, MOD_NOREPEAT, VK_F5);
    RegisterHotKey(hwnd, 3, MOD_NOREPEAT, VK_F9);
    RegisterHotKey(hwnd, 4, MOD_NOREPEAT, VK_F8);      // ESP 总开关
    RegisterHotKey(hwnd, 5, MOD_NOREPEAT, VK_F6);      // 无后坐力 + 无扩散
    RegisterHotKey(hwnd, 6, MOD_NOREPEAT, VK_F10);     // 一键隐身 5 秒（反截图）
    RegisterHotKey(hwnd, 7, MOD_NOREPEAT, VK_F12);     // 界面存图（写到 exe 同目录）
    RegisterHotKey(hwnd, 8, MOD_NOREPEAT, VK_F4);      // 自瞄总开关
    RegisterHotKey(hwnd, 9, MOD_NOREPEAT, VK_F3);      // 遮挡采样

    // ESP：独立叠层窗口 + 自己的线程（读内存仍走 phys::）
    esp::Start();
    aim::Start();

    // ---------------- 主循环 ----------------
    const ImVec4 clearColor = ImGui::ColorConvertU32ToFloat4(Theme::PrimaryBg);
    float clear[4] = { clearColor.x, clearColor.y, clearColor.z, 1.0f };

    bool done = false;
    while (!done) {
        MSG msg;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
            if (msg.message == WM_QUIT) { done = true; break; }
        }
        if (done) break;

        if (g_ResizeWidth != 0 && g_ResizeHeight != 0) {
            CleanupRenderTarget();
            g_pSwapChain->ResizeBuffers(0, g_ResizeWidth, g_ResizeHeight, DXGI_FORMAT_UNKNOWN, 0);
            g_ResizeWidth = g_ResizeHeight = 0;
            CreateRenderTarget();
        }

        ImGui_ImplDX11_NewFrame();
        ImGui_ImplWin32_NewFrame();
        ImGui::NewFrame();

        ui::DrawPanel(ik);

        ImGui::Render();

        if (!g_mainRenderTargetView) {
            CreateRenderTarget();
            if (!g_mainRenderTargetView) { Sleep(10); continue; }   // 窗口最小化/尺寸为 0
        }

        g_pd3dDeviceContext->OMSetRenderTargets(1, &g_mainRenderTargetView, nullptr);
        g_pd3dDeviceContext->ClearRenderTargetView(g_mainRenderTargetView, clear);
        ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
        g_pSwapChain->Present(1, 0);

        // F12：把这一帧存成 PNG（exe 同目录 ui-shot.png）
        if (g_shotFrames > 0 && --g_shotFrames == 0) {
            wchar_t sp2[MAX_PATH] = {};
            GetModuleFileNameW(nullptr, sp2, MAX_PATH);
            wchar_t* sl2 = wcsrchr(sp2, L'\\');
            if (sl2) sl2[1] = 0;
            wcscat_s(sp2, MAX_PATH, L"ui-shot.png");
            SaveBackbufferToPng(sp2);
            PostQuitMessage(0);
        }
        if (InterlockedExchange(&g_shotRequest, 0)) {
            wchar_t shot[MAX_PATH] = {};
            GetModuleFileNameW(nullptr, shot, MAX_PATH);
            wchar_t* slash = wcsrchr(shot, L'\\');
            if (slash) slash[1] = 0;
            wcscat_s(shot, MAX_PATH, L"ui-shot.png");
            if (SaveBackbufferToPng(shot)) ik.Log("界面已存图：ui-shot.png");
            else                           ik.Log("界面存图失败");
        }
    }

    // ---------------- 收尾：一定要把写的值还回去 ----------------
    quit.store(true);
    if (worker.joinable()) worker.join();

    ik.Stop();          // 关引擎 + 写回原值
    ik.RestoreAll();    // 兜底：Stop 早退时也把残留记录清干净
    weapon::Restore();  // 无后坐力：把改过的后坐力/扩散写回原值
    ik.Log("退出，已恢复原值");

    gdrv::Shutdown();   // 释放页映射缓存；若服务是我们装的会一并删掉

    aim::Stop();        // 关自瞄线程（先停它，免得退出瞬间还在推鼠标）
    esp::Stop();        // 关叠层窗口 + 等 ESP 线程退出

    UnregisterHotKey(hwnd, 1);
    UnregisterHotKey(hwnd, 2);
    UnregisterHotKey(hwnd, 3);
    UnregisterHotKey(hwnd, 4);
    UnregisterHotKey(hwnd, 5);
    UnregisterHotKey(hwnd, 6);

    g_ik = nullptr;

    ImGui_ImplDX11_Shutdown();
    ImGui_ImplWin32_Shutdown();
    ImGui::DestroyContext();

    CleanupDeviceD3D();
    DestroyWindow(hwnd);
    UnregisterClassW(wc.lpszClassName, wc.hInstance);
    return 0;
}
