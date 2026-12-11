// Bizzux Screen Recorder, Milestone 1 capture spike.
// Measures frame delivery of Windows.Graphics.Capture (WGC) and DXGI Desktop Duplication
// on the primary monitor, with a GPU-to-GPU copy per frame (the encoder hand-off cost).
// Usage: m1_capture <wgc|dxgi|both> [seconds=10] [--animate] [--csv file]
// Original code written for Bizzux from public Microsoft API documentation.

#include <windows.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <dwmapi.h>
#include <inspectable.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Graphics.Capture.h>
#include <winrt/Windows.Graphics.DirectX.h>
#include <winrt/Windows.Graphics.DirectX.Direct3D11.h>
#include <windows.graphics.capture.interop.h>
#include <windows.graphics.directx.direct3d11.interop.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "dxgi.lib")
#pragma comment(lib, "dwmapi.lib")
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "windowsapp.lib")

namespace wgc = winrt::Windows::Graphics::Capture;
namespace d3dwrt = winrt::Windows::Graphics::DirectX::Direct3D11;
using winrt::com_ptr;

static double g_qpcFreq = 0;
static double NowMs() {
    LARGE_INTEGER c; QueryPerformanceCounter(&c);
    return double(c.QuadPart) * 1000.0 / g_qpcFreq;
}

struct Stats {
    std::string name;
    std::vector<double> arrivalMs;   // QPC arrival of each real (non mouse-only) frame
    std::vector<double> presentMs;   // source timestamps where the API provides them
    int mouseOnly = 0;
    int timeouts = 0;
    int errors = 0;
    double copyTotalMs = 0, copyMaxMs = 0;
    int width = 0, height = 0;
    double seconds = 0;
};

static double Pct(std::vector<double> v, double p) {
    if (v.empty()) return 0;
    std::sort(v.begin(), v.end());
    size_t i = std::min(v.size() - 1, size_t(p * (v.size() - 1) + 0.5));
    return v[i];
}

static std::vector<double> Deltas(const std::vector<double>& t) {
    std::vector<double> d;
    for (size_t i = 1; i < t.size(); ++i) d.push_back(t[i] - t[i - 1]);
    return d;
}

static void Report(const Stats& s, const char* csv) {
    auto d = Deltas(s.arrivalMs);
    double mean = 0; for (double x : d) mean += x; if (!d.empty()) mean /= d.size();
    double fps = s.seconds > 0 ? s.arrivalMs.size() / s.seconds : 0;
    // A gap larger than 1.5x the median interval counts as a stall.
    double med = Pct(d, 0.5);
    int stalls = 0; for (double x : d) if (med > 0 && x > 1.5 * med) ++stalls;
    printf("\n=== %s  %dx%d  %.1fs ===\n", s.name.c_str(), s.width, s.height, s.seconds);
    printf("frames delivered : %zu (%.1f fps)   mouse-only updates: %d   timeouts: %d   errors: %d\n",
           s.arrivalMs.size(), fps, s.mouseOnly, s.timeouts, s.errors);
    printf("arrival interval : mean %.2f  p50 %.2f  p95 %.2f  p99 %.2f  max %.2f ms\n",
           mean, med, Pct(d, 0.95), Pct(d, 0.99), Pct(d, 1.0));
    if (!s.presentMs.empty()) {
        auto pd = Deltas(s.presentMs);
        printf("source interval  : p50 %.2f  p95 %.2f  p99 %.2f  max %.2f ms (API timestamps)\n",
               Pct(pd, 0.5), Pct(pd, 0.95), Pct(pd, 0.99), Pct(pd, 1.0));
    }
    printf("stalls (>1.5x p50): %d   GPU copy per frame: mean %.3f ms  max %.3f ms (CPU-side submit time)\n",
           stalls, s.arrivalMs.empty() ? 0.0 : s.copyTotalMs / s.arrivalMs.size(), s.copyMaxMs);
    if (csv) {
        FILE* f = nullptr;
        std::string path = std::string(csv) + "." + s.name + ".csv";
        if (!fopen_s(&f, path.c_str(), "w") && f) {
            fprintf(f, "arrival_ms\n");
            for (double t : s.arrivalMs) fprintf(f, "%.4f\n", t);
            fclose(f);
        }
    }
}

// ---- Animated window so the desktop changes every vsync (static desktops produce few frames) ----
static std::atomic<bool> g_animStop{false};
static void AnimateThread() {
    WNDCLASSW wc{}; wc.lpfnWndProc = DefWindowProcW; wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"BizzuxM1Anim"; RegisterClassW(&wc);
    HWND w = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW, wc.lpszClassName, L"M1 animation",
                             WS_POPUP | WS_VISIBLE, 100, 100, 500, 300, nullptr, nullptr, wc.hInstance, nullptr);
    HDC dc = GetDC(w);
    HBRUSH b1 = CreateSolidBrush(RGB(20, 20, 60)), b2 = CreateSolidBrush(RGB(240, 180, 40));
    int x = 0, dir = 8;
    while (!g_animStop) {
        RECT all{0, 0, 500, 300}; FillRect(dc, &all, b1);
        RECT r{x, 100, x + 100, 200}; FillRect(dc, &r, b2);
        x += dir; if (x > 400 || x < 0) dir = -dir;
        MSG m; while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&m);
        DwmFlush();   // one update per compositor frame
    }
    ReleaseDC(w, dc); DestroyWindow(w);
}

// ---- Shared D3D11 setup on the adapter that owns the primary monitor ----
struct Gfx {
    com_ptr<IDXGIAdapter1> adapter;
    com_ptr<IDXGIOutput> output;
    com_ptr<ID3D11Device> dev;
    com_ptr<ID3D11DeviceContext> ctx;
    HMONITOR mon = nullptr;
    int w = 0, h = 0;
    std::wstring adapterName;
};

static bool InitGfx(Gfx& g) {
    g.mon = MonitorFromPoint({0, 0}, MONITOR_DEFAULTTOPRIMARY);
    com_ptr<IDXGIFactory1> fac;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(fac.put())))) return false;
    for (UINT a = 0;; ++a) {
        com_ptr<IDXGIAdapter1> ad;
        if (fac->EnumAdapters1(a, ad.put()) == DXGI_ERROR_NOT_FOUND) break;
        for (UINT o = 0;; ++o) {
            com_ptr<IDXGIOutput> out;
            if (ad->EnumOutputs(o, out.put()) == DXGI_ERROR_NOT_FOUND) break;
            DXGI_OUTPUT_DESC od; out->GetDesc(&od);
            if (od.Monitor == g.mon) {
                g.adapter = ad; g.output = out;
                g.w = od.DesktopCoordinates.right - od.DesktopCoordinates.left;
                g.h = od.DesktopCoordinates.bottom - od.DesktopCoordinates.top;
                DXGI_ADAPTER_DESC1 dd; ad->GetDesc1(&dd); g.adapterName = dd.Description;
            }
        }
    }
    if (!g.adapter) return false;
    D3D_FEATURE_LEVEL fl;
    HRESULT hr = D3D11CreateDevice(g.adapter.get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr,
                                   D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION,
                                   g.dev.put(), &fl, g.ctx.put());
    return SUCCEEDED(hr);
}

static com_ptr<ID3D11Texture2D> MakeSink(Gfx& g, UINT w, UINT h) {
    D3D11_TEXTURE2D_DESC d{}; d.Width = w; d.Height = h; d.MipLevels = 1; d.ArraySize = 1;
    d.Format = DXGI_FORMAT_B8G8R8A8_UNORM; d.SampleDesc.Count = 1; d.Usage = D3D11_USAGE_DEFAULT;
    com_ptr<ID3D11Texture2D> t; g.dev->CreateTexture2D(&d, nullptr, t.put());
    return t;
}

// ---- DXGI Desktop Duplication ----
static Stats RunDxgi(Gfx& g, double seconds) {
    Stats s; s.name = "dxgi"; s.width = g.w; s.height = g.h; s.seconds = seconds;
    com_ptr<IDXGIOutput1> o1 = g.output.as<IDXGIOutput1>();
    com_ptr<IDXGIOutputDuplication> dup;
    HRESULT hr = o1->DuplicateOutput(g.dev.get(), dup.put());
    if (FAILED(hr)) { printf("DuplicateOutput failed 0x%08lx\n", hr); s.errors++; return s; }
    auto sink = MakeSink(g, g.w, g.h);
    double start = NowMs();
    while (NowMs() - start < seconds * 1000.0) {
        DXGI_OUTDUPL_FRAME_INFO info{}; com_ptr<IDXGIResource> res;
        hr = dup->AcquireNextFrame(100, &info, res.put());
        if (hr == DXGI_ERROR_WAIT_TIMEOUT) { s.timeouts++; continue; }
        if (FAILED(hr)) { s.errors++; if (hr == DXGI_ERROR_ACCESS_LOST) break; continue; }
        double t = NowMs();
        if (info.LastPresentTime.QuadPart == 0) { s.mouseOnly++; dup->ReleaseFrame(); continue; }
        auto tex = res.as<ID3D11Texture2D>();
        double c0 = NowMs();
        g.ctx->CopyResource(sink.get(), tex.get());
        double c1 = NowMs() - c0;
        s.copyTotalMs += c1; s.copyMaxMs = std::max(s.copyMaxMs, c1);
        s.arrivalMs.push_back(t);
        s.presentMs.push_back(double(info.LastPresentTime.QuadPart) * 1000.0 / g_qpcFreq);
        dup->ReleaseFrame();
    }
    return s;
}

// ---- Windows.Graphics.Capture ----
static Stats RunWgc(Gfx& g, double seconds) {
    Stats s; s.name = "wgc"; s.width = g.w; s.height = g.h; s.seconds = seconds;
    if (!wgc::GraphicsCaptureSession::IsSupported()) { printf("WGC not supported\n"); s.errors++; return s; }
    auto interop = winrt::get_activation_factory<wgc::GraphicsCaptureItem, IGraphicsCaptureItemInterop>();
    wgc::GraphicsCaptureItem item{nullptr};
    if (FAILED(interop->CreateForMonitor(g.mon, winrt::guid_of<wgc::GraphicsCaptureItem>(),
                                         winrt::put_abi(item)))) { s.errors++; return s; }
    auto dxgiDev = g.dev.as<IDXGIDevice>();
    winrt::com_ptr<::IInspectable> insp;
    winrt::check_hresult(CreateDirect3D11DeviceFromDXGIDevice(dxgiDev.get(), insp.put()));
    auto winrtDev = insp.as<d3dwrt::IDirect3DDevice>();

    auto pool = wgc::Direct3D11CaptureFramePool::CreateFreeThreaded(
        winrtDev, winrt::Windows::Graphics::DirectX::DirectXPixelFormat::B8G8R8A8UIntNormalized, 3, item.Size());
    auto sink = MakeSink(g, item.Size().Width, item.Size().Height);
    std::mutex mu;
    pool.FrameArrived([&](wgc::Direct3D11CaptureFramePool const& p, winrt::Windows::Foundation::IInspectable const&) {
        auto f = p.TryGetNextFrame();
        if (!f) return;
        double t = NowMs();
        auto access = f.Surface().as<::Windows::Graphics::DirectX::Direct3D11::IDirect3DDxgiInterfaceAccess>();
        com_ptr<ID3D11Texture2D> tex;
        if (FAILED(access->GetInterface(IID_PPV_ARGS(tex.put())))) { std::lock_guard<std::mutex> l(mu); s.errors++; return; }
        double c0 = NowMs();
        g.ctx->CopyResource(sink.get(), tex.get());
        double c1 = NowMs() - c0;
        std::lock_guard<std::mutex> l(mu);
        s.copyTotalMs += c1; s.copyMaxMs = std::max(s.copyMaxMs, c1);
        s.arrivalMs.push_back(t);
        s.presentMs.push_back(double(f.SystemRelativeTime().count()) / 10000.0);  // 100 ns ticks to ms
    });
    auto session = pool.CreateCaptureSession(item);
    try { session.IsCursorCaptureEnabled(true); } catch (...) {}
    try { session.IsBorderRequired(false); } catch (...) {}   // Windows 11 only; ignore if unavailable
    session.StartCapture();
    std::this_thread::sleep_for(std::chrono::milliseconds(int(seconds * 1000)));
    session.Close(); pool.Close();
    std::lock_guard<std::mutex> l(mu);
    return s;
}

int main(int argc, char** argv) {
    SetProcessDPIAware();
    winrt::init_apartment(winrt::apartment_type::multi_threaded);
    LARGE_INTEGER f; QueryPerformanceFrequency(&f); g_qpcFreq = double(f.QuadPart);
    std::string mode = argc > 1 ? argv[1] : "both";
    double seconds = argc > 2 ? atof(argv[2]) : 10.0;
    bool animate = false; const char* csv = nullptr;
    for (int i = 3; i < argc; ++i) {
        if (std::string(argv[i]) == "--animate") animate = true;
        else if (std::string(argv[i]) == "--csv" && i + 1 < argc) csv = argv[++i];
    }
    Gfx g; if (!InitGfx(g)) { printf("graphics init failed\n"); return 1; }
    printf("Adapter: %ls   Primary monitor: %dx%d\n", g.adapterName.c_str(), g.w, g.h);
    std::thread anim; if (animate) anim = std::thread(AnimateThread);
    std::this_thread::sleep_for(std::chrono::milliseconds(500));
    if (mode == "wgc" || mode == "both") Report(RunWgc(g, seconds), csv);
    if (mode == "dxgi" || mode == "both") Report(RunDxgi(g, seconds), csv);
    g_animStop = true; if (anim.joinable()) anim.join();
    return 0;
}
