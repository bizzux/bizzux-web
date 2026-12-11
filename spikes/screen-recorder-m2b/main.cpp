// Bizzux Screen Recorder, Milestone 2b spike: GPU capture-to-encode path.
//   WGC texture (BGRA) -> D3D11 video processor (BGRA to NV12 on the GPU) -> explicitly chosen
//   hardware H.264/HEVC MFT (async, DXGI device manager) -> Sink Writer in passthrough -> MP4.
// If the encoder lives on a different GPU than the monitor, frames take a CPU staging hop between
// the two devices (hybrid-laptop case) and the cost of that hop is reported.
// Usage: m2b list [h264|hevc]
//        m2b run <h264|hevc> <index> [seconds=10] [out.mp4]   (index from "list")
// Original code written for Bizzux from public Microsoft API documentation.

#include <windows.h>
#include <d3d11.h>
#include <d3d11_4.h>
#include <dxgi1_2.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mferror.h>
#include <codecapi.h>
#include <strmif.h>
#include <inspectable.h>
#include <wrl/client.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Graphics.Capture.h>
#include <winrt/Windows.Graphics.DirectX.h>
#include <winrt/Windows.Graphics.DirectX.Direct3D11.h>
#include <windows.graphics.capture.interop.h>
#include <windows.graphics.directx.direct3d11.interop.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <fstream>
#include <mutex>
#include <numeric>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "dxgi.lib")
#pragma comment(lib, "mfplat.lib")
#pragma comment(lib, "mf.lib")
#pragma comment(lib, "mfreadwrite.lib")
#pragma comment(lib, "mfuuid.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "dwmapi.lib")
#pragma comment(lib, "windowsapp.lib")
#pragma comment(lib, "strmiids.lib")

using Microsoft::WRL::ComPtr;
namespace wgc = winrt::Windows::Graphics::Capture;
namespace d3dwrt = winrt::Windows::Graphics::DirectX::Direct3D11;

static double g_freq = 0;
static double NowMs() { LARGE_INTEGER c; QueryPerformanceCounter(&c); return double(c.QuadPart) * 1000.0 / g_freq; }
static double Pct(std::vector<double> v, double p) {
    if (v.empty()) return 0; std::sort(v.begin(), v.end());
    return v[std::min(v.size() - 1, size_t(p * (v.size() - 1) + 0.5))];
}
#define CHK(x) do { HRESULT _h = (x); if (FAILED(_h)) { printf("FAILED 0x%08lx at line %d: %s\n", _h, __LINE__, #x); return false; } } while (0)

static std::string Narrow(const WCHAR* w) { char b[512]; WideCharToMultiByte(CP_UTF8, 0, w, -1, b, 512, nullptr, nullptr); return b; }
static unsigned long long LuidKey(LUID l) { return (ULONGLONG(l.HighPart) << 32) | l.LowPart; }

// ---------------------------------------------------------------- animation window (as in M1)
#include <dwmapi.h>
static std::atomic<bool> g_animStop{false};
static void AnimateThread() {
    WNDCLASSW wc{}; wc.lpfnWndProc = DefWindowProcW; wc.hInstance = GetModuleHandleW(nullptr); wc.lpszClassName = L"BizzuxM2bAnim";
    RegisterClassW(&wc);
    HWND w = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW, wc.lpszClassName, L"M2b animation", WS_POPUP | WS_VISIBLE, 100, 100, 500, 300, nullptr, nullptr, wc.hInstance, nullptr);
    HDC dc = GetDC(w); HBRUSH b1 = CreateSolidBrush(RGB(20, 20, 60)), b2 = CreateSolidBrush(RGB(240, 180, 40));
    int x = 0, dir = 8;
    while (!g_animStop) {
        RECT all{0, 0, 500, 300}; FillRect(dc, &all, b1); RECT r{x, 100, x + 100, 200}; FillRect(dc, &r, b2);
        x += dir; if (x > 400 || x < 0) dir = -dir;
        MSG m; while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&m);
        DwmFlush();
    }
    ReleaseDC(w, dc); DestroyWindow(w);
}

// ---------------------------------------------------------------- adapters / devices
struct Adapter { ComPtr<IDXGIAdapter1> ad; ComPtr<IDXGIOutput> out; std::wstring name; LUID luid{}; UINT vendor = 0; };

static std::vector<Adapter> EnumAdapters() {
    std::vector<Adapter> v; ComPtr<IDXGIFactory1> f; CreateDXGIFactory1(IID_PPV_ARGS(&f));
    for (UINT i = 0;; ++i) {
        ComPtr<IDXGIAdapter1> a; if (f->EnumAdapters1(i, &a) == DXGI_ERROR_NOT_FOUND) break;
        DXGI_ADAPTER_DESC1 d; a->GetDesc1(&d); if (d.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) continue;
        Adapter A; A.ad = a; A.name = d.Description; A.luid = d.AdapterLuid; A.vendor = d.VendorId; v.push_back(A);
    }
    return v;
}

static bool MakeDevice(IDXGIAdapter1* a, ComPtr<ID3D11Device>& dev, ComPtr<ID3D11DeviceContext>& ctx) {
    D3D_FEATURE_LEVEL fl;
    HRESULT hr = D3D11CreateDevice(a, D3D_DRIVER_TYPE_UNKNOWN, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_VIDEO_SUPPORT, nullptr, 0, D3D11_SDK_VERSION, &dev, &fl, &ctx);
    if (FAILED(hr)) return false;
    ComPtr<ID3D10Multithread> mt; if (SUCCEEDED(dev.As(&mt))) mt->SetMultithreadProtected(TRUE);
    return true;
}

// ---------------------------------------------------------------- encoder candidates
struct Cand { ComPtr<IMFActivate> act; std::string name, vendor; unsigned long long luid = 0; bool hasLuid = false; };

static std::vector<Cand> EnumHw(GUID codec) {
    std::vector<Cand> r;
    MFT_REGISTER_TYPE_INFO out{MFMediaType_Video, codec};
    IMFActivate** acts = nullptr; UINT32 n = 0;
    if (FAILED(MFTEnumEx(MFT_CATEGORY_VIDEO_ENCODER, MFT_ENUM_FLAG_HARDWARE | MFT_ENUM_FLAG_SORTANDFILTER, nullptr, &out, &acts, &n))) return r;
    for (UINT32 i = 0; i < n; ++i) {
        Cand c; c.act.Attach(acts[i]);
        WCHAR* s = nullptr; UINT32 len = 0;
        if (SUCCEEDED(c.act->GetAllocatedString(MFT_FRIENDLY_NAME_Attribute, &s, &len))) { c.name = Narrow(s); CoTaskMemFree(s); }
        if (SUCCEEDED(c.act->GetAllocatedString(MFT_ENUM_HARDWARE_VENDOR_ID_Attribute, &s, &len))) { c.vendor = Narrow(s); CoTaskMemFree(s); }
        UINT64 l = 0; if (SUCCEEDED(c.act->GetUINT64(MFT_ENUM_ADAPTER_LUID, &l))) { c.luid = l; c.hasLuid = true; }
        r.push_back(std::move(c));
    }
    CoTaskMemFree(acts);
    return r;
}

// ---------------------------------------------------------------- frames moving from capture to encoder
struct Frame { ComPtr<ID3D11Texture2D> nv12; LONGLONG ts = 0; double arriveMs = 0; };

struct Shared {
    std::mutex mu; std::condition_variable cv; std::deque<Frame> q;
    std::unordered_map<LONGLONG, double> arrive;    // sample time -> capture arrival (ms)
    std::atomic<bool> stop{false};
    std::atomic<int> captured{0}, droppedQueue{0};
    std::vector<double> convMs, hopMs;               // BGRA to NV12 conversion, cross-GPU hop
    LONGLONG firstTs = -1;
};

// Converts BGRA -> NV12 on a device using the D3D11 video processor.
struct Converter {
    ComPtr<ID3D11Device> dev; ComPtr<ID3D11DeviceContext> ctx;
    ComPtr<ID3D11VideoDevice> vdev; ComPtr<ID3D11VideoContext> vctx;
    ComPtr<ID3D11VideoProcessorEnumerator> en; ComPtr<ID3D11VideoProcessor> vp;
    int w = 0, h = 0;
    bool Init(ID3D11Device* d, ID3D11DeviceContext* c, int W, int H, int fps) {
        dev = d; ctx = c; w = W; h = H;
        if (FAILED(dev.As(&vdev)) || FAILED(ctx.As(&vctx))) return false;
        D3D11_VIDEO_PROCESSOR_CONTENT_DESC cd{}; cd.InputFrameFormat = D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE;
        cd.InputFrameRate = {UINT(fps), 1}; cd.InputWidth = W; cd.InputHeight = H;
        cd.OutputFrameRate = {UINT(fps), 1}; cd.OutputWidth = W; cd.OutputHeight = H; cd.Usage = D3D11_VIDEO_USAGE_PLAYBACK_NORMAL;
        if (FAILED(vdev->CreateVideoProcessorEnumerator(&cd, &en))) return false;
        if (FAILED(vdev->CreateVideoProcessor(en.Get(), 0, &vp))) return false;
        D3D11_VIDEO_PROCESSOR_COLOR_SPACE in{};  in.RGB_Range = 0;                                            // full-range RGB
        D3D11_VIDEO_PROCESSOR_COLOR_SPACE out{}; out.YCbCr_Matrix = 1; out.Nominal_Range = D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_16_235;   // BT.709, limited range
        vctx->VideoProcessorSetStreamColorSpace(vp.Get(), 0, &in);
        vctx->VideoProcessorSetOutputColorSpace(vp.Get(), &out);
        return true;
    }
    ComPtr<ID3D11Texture2D> Convert(ID3D11Texture2D* bgra) {
        D3D11_TEXTURE2D_DESC d{}; d.Width = w; d.Height = h; d.MipLevels = 1; d.ArraySize = 1; d.Format = DXGI_FORMAT_NV12;
        d.SampleDesc.Count = 1; d.Usage = D3D11_USAGE_DEFAULT; d.BindFlags = D3D11_BIND_RENDER_TARGET;
        ComPtr<ID3D11Texture2D> nv; if (FAILED(dev->CreateTexture2D(&d, nullptr, &nv))) return nullptr;
        D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC iv{}; iv.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D;
        ComPtr<ID3D11VideoProcessorInputView> ivw;
        if (FAILED(vdev->CreateVideoProcessorInputView(bgra, en.Get(), &iv, &ivw))) return nullptr;
        D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC ov{}; ov.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D;
        ComPtr<ID3D11VideoProcessorOutputView> ovw;
        if (FAILED(vdev->CreateVideoProcessorOutputView(nv.Get(), en.Get(), &ov, &ovw))) return nullptr;
        D3D11_VIDEO_PROCESSOR_STREAM st{}; st.Enable = TRUE; st.pInputSurface = ivw.Get();
        if (FAILED(vctx->VideoProcessorBlt(vp.Get(), ovw.Get(), 0, 1, &st))) return nullptr;
        return nv;
    }
};

// ---------------------------------------------------------------- H.264 NAL helpers (for the MP4 sequence header)
static std::vector<unsigned char> ExtractParamSets(const unsigned char* d, size_t n, bool hevc) {
    std::vector<unsigned char> out;
    for (size_t i = 0; i + 4 < n;) {
        size_t sc = 0;
        if (d[i] == 0 && d[i + 1] == 0 && d[i + 2] == 1) sc = 3; else if (d[i] == 0 && d[i + 1] == 0 && d[i + 2] == 0 && d[i + 3] == 1) sc = 4;
        if (!sc) { ++i; continue; }
        size_t s = i + sc, e = s;
        while (e + 3 < n && !(d[e] == 0 && d[e + 1] == 0 && (d[e + 2] == 1 || (d[e + 2] == 0 && d[e + 3] == 1)))) ++e;
        if (e + 3 >= n) e = n;
        int type = hevc ? ((d[s] >> 1) & 0x3f) : (d[s] & 0x1f);
        bool keep = hevc ? (type == 32 || type == 33 || type == 34) : (type == 7 || type == 8);
        if (keep) { out.insert(out.end(), {0, 0, 0, 1}); out.insert(out.end(), d + s, d + e); }
        i = e;
    }
    return out;
}

static bool CountFrames(const std::wstring& path, int& frames, double& lastMs) {
    ComPtr<IMFSourceReader> sr; ComPtr<IMFAttributes> a; MFCreateAttributes(&a, 1);
    frames = 0; lastMs = 0;
    if (FAILED(MFCreateSourceReaderFromURL(path.c_str(), a.Get(), &sr))) return false;
    for (;;) {
        DWORD fl = 0; LONGLONG ts = 0; ComPtr<IMFSample> s;
        HRESULT hr = sr->ReadSample(MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0, nullptr, &fl, &ts, &s);
        if (FAILED(hr)) break;
        if (fl & (MF_SOURCE_READERF_ENDOFSTREAM | MF_SOURCE_READERF_ERROR)) break;
        if (s) { ++frames; lastMs = double(ts) / 1e4; }
    }
    return frames > 0;
}

static bool Truncate(const std::wstring& src, const std::wstring& dst, double frac) {
    std::ifstream in(src, std::ios::binary); if (!in) return false;
    in.seekg(0, std::ios::end); auto sz = size_t(in.tellg()); in.seekg(0);
    std::vector<char> b(size_t(double(sz) * frac)); in.read(b.data(), std::streamsize(b.size()));
    std::ofstream o(dst, std::ios::binary); o.write(b.data(), std::streamsize(b.size())); return true;
}

// ---------------------------------------------------------------- main run
static bool Run(GUID codec, bool hevc, Cand& cand, double seconds, const std::wstring& outPath) {
    auto adapters = EnumAdapters();
    // Capture side: adapter that owns the primary monitor.
    HMONITOR mon = MonitorFromPoint({0, 0}, MONITOR_DEFAULTTOPRIMARY);
    Adapter* capAd = nullptr; int W = 0, H = 0;
    {
        ComPtr<IDXGIFactory1> f; CreateDXGIFactory1(IID_PPV_ARGS(&f));
        for (UINT i = 0; !capAd; ++i) {
            ComPtr<IDXGIAdapter1> a; if (f->EnumAdapters1(i, &a) == DXGI_ERROR_NOT_FOUND) break;
            for (UINT o = 0;; ++o) {
                ComPtr<IDXGIOutput> out; if (a->EnumOutputs(o, &out) == DXGI_ERROR_NOT_FOUND) break;
                DXGI_OUTPUT_DESC od; out->GetDesc(&od);
                if (od.Monitor == mon) {
                    DXGI_ADAPTER_DESC1 d; a->GetDesc1(&d);
                    for (auto& A : adapters) if (LuidKey(A.luid) == LuidKey(d.AdapterLuid)) capAd = &A;
                    W = od.DesktopCoordinates.right - od.DesktopCoordinates.left; H = od.DesktopCoordinates.bottom - od.DesktopCoordinates.top; break;
                }
            }
        }
    }
    if (!capAd) { printf("capture adapter not found\n"); return false; }
    // Encode side: adapter that owns the chosen MFT (falls back to capture adapter if unknown).
    Adapter* encAd = capAd;
    if (cand.hasLuid) { for (auto& A : adapters) if (LuidKey(A.luid) == cand.luid) encAd = &A; }
    else if (cand.vendor.size() > 4) { UINT v = UINT(strtoul(cand.vendor.c_str() + 4, nullptr, 16)); for (auto& A : adapters) if (A.vendor == v) { encAd = &A; break; } }
    bool cross = encAd != capAd;
    printf("Encoder   : %s [%s]\nCapture on: %ls\nEncode on : %ls%s\n", cand.name.c_str(), cand.vendor.c_str(), capAd->name.c_str(), encAd->name.c_str(),
           cross ? "   (different GPU: frames take a CPU hop)" : "");

    ComPtr<ID3D11Device> capDev, encDev; ComPtr<ID3D11DeviceContext> capCtx, encCtx;
    if (!MakeDevice(capAd->ad.Get(), capDev, capCtx)) { printf("capture device failed\n"); return false; }
    if (cross) { if (!MakeDevice(encAd->ad.Get(), encDev, encCtx)) { printf("encode device failed\n"); return false; } } else { encDev = capDev; encCtx = capCtx; }

    const int fps = 60;
    Converter conv; if (!conv.Init(encDev.Get(), encCtx.Get(), W, H, fps)) { printf("video processor init failed on encode GPU\n"); return false; }

    // ---- encoder MFT
    ComPtr<IMFTransform> mft;
    CHK(cand.act->ActivateObject(IID_PPV_ARGS(&mft)));
    ComPtr<IMFAttributes> ma; mft->GetAttributes(&ma);
    UINT32 isAsync = 0; if (ma) { ma->GetUINT32(MF_TRANSFORM_ASYNC, &isAsync); if (isAsync) ma->SetUINT32(MF_TRANSFORM_ASYNC_UNLOCK, TRUE); ma->SetUINT32(MF_LOW_LATENCY, TRUE); }
    UINT32 d3dAware = 0; if (ma) ma->GetUINT32(MF_SA_D3D11_AWARE, &d3dAware);
    printf("MFT       : async=%u d3d11-aware=%u\n", isAsync, d3dAware);
    UINT token = 0; ComPtr<IMFDXGIDeviceManager> mgr;
    CHK(MFCreateDXGIDeviceManager(&token, &mgr));
    CHK(mgr->ResetDevice(encDev.Get(), token));
    HRESULT hr = mft->ProcessMessage(MFT_MESSAGE_SET_D3D_MANAGER, ULONG_PTR(mgr.Get()));
    if (FAILED(hr)) { printf("SET_D3D_MANAGER rejected: 0x%08lx\n", hr); return false; }

    ComPtr<ICodecAPI> api;
    if (SUCCEEDED(mft.As(&api))) {
        VARIANT v; VariantInit(&v); v.vt = VT_UI4;
        v.ulVal = eAVEncCommonRateControlMode_CBR; api->SetValue(&CODECAPI_AVEncCommonRateControlMode, &v);
        v.ulVal = 8000000; api->SetValue(&CODECAPI_AVEncCommonMeanBitRate, &v);
        v.ulVal = fps * 2; api->SetValue(&CODECAPI_AVEncMPVGOPSize, &v);
        v.vt = VT_BOOL; v.boolVal = VARIANT_TRUE; api->SetValue(&CODECAPI_AVLowLatencyMode, &v);
    }
    ComPtr<IMFMediaType> outT; CHK(MFCreateMediaType(&outT));
    outT->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video); outT->SetGUID(MF_MT_SUBTYPE, codec);
    outT->SetUINT32(MF_MT_AVG_BITRATE, 8000000); outT->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    MFSetAttributeSize(outT.Get(), MF_MT_FRAME_SIZE, W, H); MFSetAttributeRatio(outT.Get(), MF_MT_FRAME_RATE, fps, 1); MFSetAttributeRatio(outT.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
    if (!hevc) outT->SetUINT32(MF_MT_MPEG2_PROFILE, eAVEncH264VProfile_High); else outT->SetUINT32(MF_MT_MPEG2_PROFILE, eAVEncH265VProfile_Main_420_8);
    CHK(mft->SetOutputType(0, outT.Get(), 0));
    ComPtr<IMFMediaType> inT; CHK(MFCreateMediaType(&inT));
    inT->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video); inT->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12); inT->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    MFSetAttributeSize(inT.Get(), MF_MT_FRAME_SIZE, W, H); MFSetAttributeRatio(inT.Get(), MF_MT_FRAME_RATE, fps, 1); MFSetAttributeRatio(inT.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
    CHK(mft->SetInputType(0, inT.Get(), 0));
    MFT_OUTPUT_STREAM_INFO osi{}; mft->GetOutputStreamInfo(0, &osi);
    bool mftProvides = (osi.dwFlags & (MFT_OUTPUT_STREAM_PROVIDES_SAMPLES | MFT_OUTPUT_STREAM_CAN_PROVIDE_SAMPLES)) != 0;
    ComPtr<IMFMediaEventGenerator> gen; if (isAsync) CHK(mft.As(&gen));
    CHK(mft->ProcessMessage(MFT_MESSAGE_COMMAND_FLUSH, 0));
    CHK(mft->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0));
    CHK(mft->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0));

    // ---- capture
    Shared S;
    LONGLONG dur = 10000000LL / fps;
    auto interop = winrt::get_activation_factory<wgc::GraphicsCaptureItem, IGraphicsCaptureItemInterop>();
    wgc::GraphicsCaptureItem item{nullptr};
    CHK(interop->CreateForMonitor(mon, winrt::guid_of<wgc::GraphicsCaptureItem>(), winrt::put_abi(item)));
    ComPtr<IDXGIDevice> dxgiDev; capDev.As(&dxgiDev);
    winrt::com_ptr<::IInspectable> insp; winrt::check_hresult(CreateDirect3D11DeviceFromDXGIDevice(dxgiDev.Get(), insp.put()));
    auto winrtDev = insp.as<d3dwrt::IDirect3DDevice>();
    auto pool = wgc::Direct3D11CaptureFramePool::CreateFreeThreaded(winrtDev, winrt::Windows::Graphics::DirectX::DirectXPixelFormat::B8G8R8A8UIntNormalized, 3, item.Size());

    ComPtr<ID3D11Texture2D> staging, uploadTex;   // only for the cross-GPU hop
    std::mutex capMu;
    pool.FrameArrived([&](wgc::Direct3D11CaptureFramePool const& p, winrt::Windows::Foundation::IInspectable const&) {
        auto f = p.TryGetNextFrame(); if (!f || S.stop) return;
        std::lock_guard<std::mutex> lk(capMu);
        double arrive = NowMs();
        LONGLONG ts = f.SystemRelativeTime().count();
        if (S.firstTs < 0) S.firstTs = ts;
        ts -= S.firstTs;
        auto acc = f.Surface().as<::Windows::Graphics::DirectX::Direct3D11::IDirect3DDxgiInterfaceAccess>();
        ComPtr<ID3D11Texture2D> src; if (FAILED(acc->GetInterface(IID_PPV_ARGS(src.GetAddressOf())))) return;
        ComPtr<ID3D11Texture2D> forConv = src;
        if (cross) {
            double h0 = NowMs();
            D3D11_TEXTURE2D_DESC d; src->GetDesc(&d);
            if (!staging) { D3D11_TEXTURE2D_DESC sd = d; sd.Usage = D3D11_USAGE_STAGING; sd.BindFlags = 0; sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ; sd.MiscFlags = 0; capDev->CreateTexture2D(&sd, nullptr, &staging);
                D3D11_TEXTURE2D_DESC ud = d; ud.Usage = D3D11_USAGE_DEFAULT; ud.BindFlags = D3D11_BIND_SHADER_RESOURCE; ud.CPUAccessFlags = 0; ud.MiscFlags = 0; encDev->CreateTexture2D(&ud, nullptr, &uploadTex); }
            capCtx->CopyResource(staging.Get(), src.Get());
            D3D11_MAPPED_SUBRESOURCE m; if (FAILED(capCtx->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &m))) return;
            encCtx->UpdateSubresource(uploadTex.Get(), 0, nullptr, m.pData, m.RowPitch, 0);
            capCtx->Unmap(staging.Get(), 0);
            forConv = uploadTex;
            S.hopMs.push_back(NowMs() - h0);
        }
        double c0 = NowMs();
        auto nv = conv.Convert(forConv.Get());
        if (!nv) return;
        S.convMs.push_back(NowMs() - c0);
        S.captured++;
        std::lock_guard<std::mutex> l2(S.mu);
        if (S.q.size() > 8) { S.droppedQueue++; return; }
        S.arrive[ts] = arrive;
        S.q.push_back({nv, ts, arrive});
        S.cv.notify_all();
    });
    auto session = pool.CreateCaptureSession(item);
    try { session.IsCursorCaptureEnabled(true); } catch (...) {}
    try { session.IsBorderRequired(false); } catch (...) {}

    // ---- muxer (created at first encoded sample, once the parameter sets are known)
    ComPtr<IMFSinkWriter> sw; DWORD swStream = 0; bool swReady = false;
    std::vector<double> latency; int outFrames = 0, written = 0; size_t outBytes = 0; bool wroteFirst = false;
    FILETIME c0, c1, k0, k1, u0, u1; GetProcessTimes(GetCurrentProcess(), &c0, &c1, &k0, &u0);
    double tStart = NowMs();
    session.StartCapture();

    auto makeWriter = [&](IMFSample* firstSample) -> bool {
        ComPtr<IMFMediaBuffer> mb; firstSample->ConvertToContiguousBuffer(&mb);
        BYTE* p = nullptr; DWORD len = 0; mb->Lock(&p, nullptr, &len);
        auto ps = ExtractParamSets(p, len, hevc);
        mb->Unlock();
        ComPtr<IMFMediaType> cur; mft->GetOutputCurrentType(0, &cur);
        ComPtr<IMFMediaType> t; MFCreateMediaType(&t); cur->CopyAllItems(t.Get());
        if (!ps.empty()) t->SetBlob(MF_MT_MPEG_SEQUENCE_HEADER, ps.data(), UINT32(ps.size()));
        t->SetUINT32(MF_MT_AVG_BITRATE, 8000000);
        ComPtr<IMFAttributes> wa; MFCreateAttributes(&wa, 3);
        wa->SetUINT32(MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, FALSE);
        wa->SetGUID(MF_TRANSCODE_CONTAINERTYPE, hevc ? MFTranscodeContainerType_MPEG4 : MFTranscodeContainerType_FMPEG4);
        if (FAILED(MFCreateSinkWriterFromURL(outPath.c_str(), nullptr, wa.Get(), &sw))) return false;
        if (FAILED(sw->AddStream(t.Get(), &swStream))) { printf("writer AddStream failed\n"); return false; }
        if (FAILED(sw->SetInputMediaType(swStream, t.Get(), nullptr))) { printf("writer SetInputMediaType failed\n"); return false; }
        if (FAILED(sw->BeginWriting())) { printf("writer BeginWriting failed\n"); return false; }
        return true;
    };

    auto handleOutput = [&]() -> bool {
        MFT_OUTPUT_DATA_BUFFER ob{}; DWORD status = 0;
        ComPtr<IMFSample> own;
        if (!mftProvides) {
            MFCreateSample(&own); ComPtr<IMFMediaBuffer> mb; MFCreateMemoryBuffer(std::max<DWORD>(osi.cbSize, 1 << 20), &mb); own->AddBuffer(mb.Get()); ob.pSample = own.Get();
        }
        HRESULT h = mft->ProcessOutput(0, 1, &ob, &status);
        if (h == MF_E_TRANSFORM_NEED_MORE_INPUT) return true;
        if (h == MF_E_TRANSFORM_STREAM_CHANGE) { return true; }
        if (FAILED(h)) { printf("ProcessOutput failed 0x%08lx\n", h); return false; }
        ComPtr<IMFSample> s; if (mftProvides) s.Attach(ob.pSample); else s = own;
        if (ob.pEvents) ob.pEvents->Release();
        if (!s) return true;
        double now = NowMs(); LONGLONG ts = 0; s->GetSampleTime(&ts);
        { std::lock_guard<std::mutex> l(S.mu); auto it = S.arrive.find(ts); if (it != S.arrive.end()) { latency.push_back(now - it->second); S.arrive.erase(it); } }
        ++outFrames;
        DWORD tl = 0; s->GetTotalLength(&tl); outBytes += tl;
        if (!swReady) { if (!makeWriter(s.Get())) return false; swReady = true; }
        LONGLONG d2 = 0; if (FAILED(s->GetSampleDuration(&d2)) || d2 == 0) s->SetSampleDuration(dur);
        if (SUCCEEDED(sw->WriteSample(swStream, s.Get()))) { ++written; wroteFirst = true; }
        return true;
    };

    bool eosSent = false, drained = false;
    int needInput = 0;
    bool ok = true;
    while (!drained && ok) {
        if (!S.stop && NowMs() - tStart > seconds * 1000.0) { S.stop = true; session.Close(); pool.Close(); }
        ComPtr<IMFMediaEvent> ev; HRESULT eh = gen->GetEvent(MF_EVENT_FLAG_NO_WAIT, &ev);
        if (eh == MF_E_NO_EVENTS_AVAILABLE) {
            // feed pending needs from the capture queue
            while (needInput > 0) {
                Frame fr; { std::lock_guard<std::mutex> l(S.mu); if (S.q.empty()) break; fr = S.q.front(); S.q.pop_front(); }
                ComPtr<IMFMediaBuffer> mb; if (FAILED(MFCreateDXGISurfaceBuffer(__uuidof(ID3D11Texture2D), fr.nv12.Get(), 0, FALSE, &mb))) { printf("MFCreateDXGISurfaceBuffer failed\n"); ok = false; break; }
                DWORD blen = 0; ComPtr<IMF2DBuffer> b2; if (SUCCEEDED(mb.As(&b2))) b2->GetContiguousLength(&blen); mb->SetCurrentLength(blen);
                ComPtr<IMFSample> smp; MFCreateSample(&smp); smp->AddBuffer(mb.Get()); smp->SetSampleTime(fr.ts); smp->SetSampleDuration(dur);
                HRESULT ph = mft->ProcessInput(0, smp.Get(), 0);
                if (FAILED(ph)) { printf("ProcessInput failed 0x%08lx\n", ph); ok = false; break; }
                --needInput;
            }
            if (S.stop && !eosSent) { std::lock_guard<std::mutex> l(S.mu); if (S.q.empty()) { mft->ProcessMessage(MFT_MESSAGE_NOTIFY_END_OF_STREAM, 0); mft->ProcessMessage(MFT_MESSAGE_COMMAND_DRAIN, 0); eosSent = true; } }
            Sleep(1);
            continue;
        }
        if (FAILED(eh)) { printf("GetEvent failed 0x%08lx\n", eh); ok = false; break; }
        MediaEventType type; ev->GetType(&type);
        if (type == METransformNeedInput) ++needInput;
        else if (type == METransformHaveOutput) { if (!handleOutput()) ok = false; }
        else if (type == METransformDrainComplete) drained = true;
        else if (type == METransformMarker || type == METransformInputStreamStateChanged) {}
    }
    double tEnd = NowMs();
    GetProcessTimes(GetCurrentProcess(), &c0, &c1, &k1, &u1);
    auto ft = [](FILETIME a) { return double((ULONGLONG(a.dwHighDateTime) << 32) | a.dwLowDateTime) / 1e4; };
    double cpuMs = (ft(k1) - ft(k0)) + (ft(u1) - ft(u0));
    if (sw) sw->Finalize();
    mft->ProcessMessage(MFT_MESSAGE_NOTIFY_END_STREAMING, 0);
    mft->ProcessMessage(MFT_MESSAGE_SET_D3D_MANAGER, 0);

    printf("\n--- capture -> %s hardware encode, %.1fs ---\n", hevc ? "HEVC" : "H.264", (tEnd - tStart) / 1000.0);
    printf("frames captured %d, dropped at queue %d, encoded %d, written %d\n", S.captured.load(), S.droppedQueue.load(), outFrames, written);
    printf("BGRA->NV12 on GPU (CPU-side time): mean %.2f p95 %.2f max %.2f ms\n", S.convMs.empty() ? 0 : std::accumulate(S.convMs.begin(), S.convMs.end(), 0.0) / S.convMs.size(), Pct(S.convMs, 0.95), Pct(S.convMs, 1.0));
    if (cross) printf("cross-GPU CPU hop per frame        : mean %.2f p95 %.2f max %.2f ms\n", S.hopMs.empty() ? 0 : std::accumulate(S.hopMs.begin(), S.hopMs.end(), 0.0) / S.hopMs.size(), Pct(S.hopMs, 0.95), Pct(S.hopMs, 1.0));
    printf("capture-to-encoded latency         : p50 %.1f p95 %.1f p99 %.1f max %.1f ms\n", Pct(latency, 0.5), Pct(latency, 0.95), Pct(latency, 0.99), Pct(latency, 1.0));
    printf("process CPU                        : %.1f%% of one core over the run\n", 100.0 * cpuMs / (tEnd - tStart));
    printf("encoded bytes %.2f MB (%.2f Mbps)\n", outBytes / 1e6, outBytes * 8 / 1e6 / ((tEnd - tStart) / 1000.0));
    int fr = 0; double last = 0; bool rd = CountFrames(outPath, fr, last);
    printf("verify full file: %s frames=%d last ts=%.0f ms\n", rd ? "OK" : "FAIL", fr, last);
    std::wstring tr = outPath + L".trunc.mp4";
    for (double frac : {0.6, 0.3}) { Truncate(outPath, tr, frac); int f2 = 0; double l2 = 0; bool r2 = CountFrames(tr, f2, l2); printf("verify truncated %2.0f%%: %s frames=%d\n", frac * 100, r2 ? "playable" : "NOT playable", f2); }
    DeleteFileW(tr.c_str());
    return ok && written > 0;
}

int main(int argc, char** argv) {
    SetProcessDPIAware();
    winrt::init_apartment(winrt::apartment_type::multi_threaded);
    LARGE_INTEGER f; QueryPerformanceFrequency(&f); g_freq = double(f.QuadPart);
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (FAILED(MFStartup(MF_VERSION))) return 1;
    std::string cmd = argc > 1 ? argv[1] : "list";
    std::string cs = argc > 2 ? argv[2] : "h264";
    bool hevc = cs == "hevc"; GUID codec = hevc ? MFVideoFormat_HEVC : MFVideoFormat_H264;
    auto cands = EnumHw(codec);
    if (cmd == "list") {
        auto ad = EnumAdapters();
        for (auto& a : ad) printf("GPU: %ls  luid=%llx\n", a.name.c_str(), LuidKey(a.luid));
        for (size_t i = 0; i < cands.size(); ++i) printf("[%zu] %s  vendor=%s  luid=%s%llx\n", i, cands[i].name.c_str(), cands[i].vendor.c_str(), cands[i].hasLuid ? "" : "(none) ", cands[i].luid);
        MFShutdown(); return 0;
    }
    if (cmd == "run" && argc > 3) {
        size_t idx = size_t(atoi(argv[3])); double sec = argc > 4 ? atof(argv[4]) : 10;
        std::string o8 = argc > 5 ? argv[5] : "m2b_out.mp4"; std::wstring out(o8.begin(), o8.end());
        if (idx >= cands.size()) { printf("bad index\n"); return 2; }
        std::thread anim(AnimateThread); Sleep(500);
        bool ok = Run(codec, hevc, cands[idx], sec, out);
        g_animStop = true; anim.join();
        MFShutdown(); return ok ? 0 : 3;
    }
    printf("usage: m2b list [h264|hevc] | run <h264|hevc> <index> [sec] [out]\n");
    return 2;
}
