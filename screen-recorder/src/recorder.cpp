// Bizzux Screen Recorder: recording engine implementation. See recorder.h.
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <timeapi.h>
#include <shlobj.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mferror.h>
#include <wrl/client.h>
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
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <future>
#include <mutex>
#include <thread>

#include "mixer.h"
#include "recorder.h"

#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "dxgi.lib")
#pragma comment(lib, "mfplat.lib")
#pragma comment(lib, "mf.lib")
#pragma comment(lib, "mfreadwrite.lib")
#pragma comment(lib, "mfuuid.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "winmm.lib")
#pragma comment(lib, "windowsapp.lib")
#pragma comment(lib, "shell32.lib")

using Microsoft::WRL::ComPtr;
namespace wgc = winrt::Windows::Graphics::Capture;
namespace d3dwrt = winrt::Windows::Graphics::DirectX::Direct3D11;

namespace bz {

// ------------------------------------------------------------------ small helpers
static LONGLONG g_freq = 0;
static LONGLONG Qpc100() {
    if (!g_freq) { LARGE_INTEGER f; QueryPerformanceFrequency(&f); g_freq = f.QuadPart; }
    LARGE_INTEGER c; QueryPerformanceCounter(&c);
    return (c.QuadPart / g_freq) * 10000000LL + (c.QuadPart % g_freq) * 10000000LL / g_freq;
}

static std::string Hex(HRESULT hr) { char b[32]; snprintf(b, sizeof b, "0x%08lx", static_cast<unsigned long>(hr)); return b; }
static std::string Narrow(const std::wstring& w) {
    if (w.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), int(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(size_t(n), '\0'); WideCharToMultiByte(CP_UTF8, 0, w.c_str(), int(w.size()), s.data(), n, nullptr, nullptr); return s;
}

std::wstring LogDirectory() {
    PWSTR p = nullptr; std::wstring dir;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &p))) { dir = std::wstring(p) + L"\\Bizzux\\ScreenRecorder\\logs"; CoTaskMemFree(p); }
    else dir = L".\\logs";
    std::error_code ec; std::filesystem::create_directories(dir, ec);
    return dir;
}

static std::mutex g_logMu;
void Log(const std::string& line) {
    std::lock_guard<std::mutex> l(g_logMu);
    static std::wstring path = LogDirectory() + L"\\recorder.log";
    try {
        std::error_code ec;
        if (std::filesystem::exists(path, ec) && std::filesystem::file_size(path, ec) > 2 * 1024 * 1024) std::filesystem::rename(path, path + L".old", ec);
        std::ofstream f(path, std::ios::app);
        SYSTEMTIME t; GetLocalTime(&t);
        char ts[48]; snprintf(ts, sizeof ts, "%04d-%02d-%02d %02d:%02d:%02d.%03d ", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond, t.wMilliseconds);
        f << ts << line << "\n";
    } catch (...) {}
}

// ------------------------------------------------------------------ monitors
static BOOL CALLBACK MonProc(HMONITOR h, HDC, LPRECT, LPARAM lp) {
    auto* v = reinterpret_cast<std::vector<MonitorInfo>*>(lp);
    MONITORINFOEXW mi{}; mi.cbSize = sizeof mi;
    if (!GetMonitorInfoW(h, &mi)) return TRUE;
    MonitorInfo m; m.name = mi.szDevice; m.left = mi.rcMonitor.left; m.top = mi.rcMonitor.top;
    m.width = mi.rcMonitor.right - mi.rcMonitor.left; m.height = mi.rcMonitor.bottom - mi.rcMonitor.top;
    m.primary = (mi.dwFlags & MONITORINFOF_PRIMARY) != 0; m.handle = h;
    v->push_back(m); return TRUE;
}
std::vector<MonitorInfo> ListMonitors() {
    std::vector<MonitorInfo> v; EnumDisplayMonitors(nullptr, nullptr, MonProc, reinterpret_cast<LPARAM>(&v));
    std::sort(v.begin(), v.end(), [](const MonitorInfo& a, const MonitorInfo& b) { if (a.primary != b.primary) return a.primary; return a.left < b.left; });
    return v;
}

static bool IsFloatFmt(const WAVEFORMATEX* w) {
    if (w->wBitsPerSample != 32) return false;
    if (w->wFormatTag == WAVE_FORMAT_IEEE_FLOAT) return true;
    if (w->wFormatTag == WAVE_FORMAT_EXTENSIBLE) return reinterpret_cast<const WAVEFORMATEXTENSIBLE*>(w)->SubFormat.Data1 == WAVE_FORMAT_IEEE_FLOAT;
    return false;
}

// ------------------------------------------------------------------ live audio source (device capture with automatic reopen)
struct LiveSource {
    std::string label; EDataFlow flow = eRender; bool loopback = false; int id = -1;
    std::atomic<bool> run{true}; std::thread th;
    std::atomic<int> consecutiveFails{0}; std::atomic<bool> everOpened{false}; std::atomic<int> opens{0};
    std::mutex mu; std::string lastProblem;
};

static void LiveLoop(LiveSource* L, StreamingMixer* mx) {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    std::vector<float> tmp; ULONGLONG lastPktTick = 0; int afterGap = 0, traced = 0;
    auto problem = [&](const std::string& s) { std::lock_guard<std::mutex> l(L->mu); L->lastProblem = s; };
    while (L->run) {
        ComPtr<IMMDeviceEnumerator> en; CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&en));
        ComPtr<IMMDevice> dev; HRESULT hr = en ? en->GetDefaultAudioEndpoint(L->flow, eConsole, &dev) : E_FAIL;
        if (FAILED(hr)) { L->consecutiveFails++; problem(L->label + ": no default device (" + Hex(hr) + ")"); Sleep(500); continue; }
        LPWSTR idw = nullptr; dev->GetId(&idw); std::wstring devId = idw ? idw : L""; CoTaskMemFree(idw);
        ComPtr<IAudioClient> ac; hr = dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, &ac);
        WAVEFORMATEX* wf = nullptr; if (SUCCEEDED(hr)) hr = ac->GetMixFormat(&wf);
        if (FAILED(hr)) { L->consecutiveFails++; problem(L->label + ": cannot open device (" + Hex(hr) + ")"); Sleep(500); continue; }
        int rate = int(wf->nSamplesPerSec), ch = int(wf->nChannels); bool isFloat = IsFloatFmt(wf); int bits = wf->wBitsPerSample;
        hr = ac->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_EVENTCALLBACK | (L->loopback ? AUDCLNT_STREAMFLAGS_LOOPBACK : 0), 0, 0, wf, nullptr);
        CoTaskMemFree(wf);
        HANDLE evt = CreateEventW(nullptr, FALSE, FALSE, nullptr); ComPtr<IAudioCaptureClient> cc;
        if (SUCCEEDED(hr)) { ac->SetEventHandle(evt); hr = ac->GetService(IID_PPV_ARGS(&cc)); }
        if (SUCCEEDED(hr) && !isFloat && bits != 16) hr = AUDCLNT_E_UNSUPPORTED_FORMAT;
        if (SUCCEEDED(hr)) hr = ac->Start();
        if (FAILED(hr)) { L->consecutiveFails++; problem(L->label + ": cannot start (" + Hex(hr) + ")"); CloseHandle(evt); Sleep(500); continue; }
        mx->Reconfigure(L->id, rate, ch);
        L->consecutiveFails = 0; L->everOpened = true; L->opens++; problem("");
        Log(L->label + " opened: " + std::to_string(rate) + " Hz, " + std::to_string(ch) + " ch");
        ULONGLONG lastPoll = GetTickCount64(); bool reopen = false;
        while (L->run && !reopen) {
            DWORD w = WaitForSingleObject(evt, 200);
            if (w == WAIT_OBJECT_0) {
                UINT32 n = 0;
                for (;;) {
                    hr = cc->GetNextPacketSize(&n);
                    if (FAILED(hr)) { Log(L->label + ": device error " + Hex(hr) + ", reopening"); reopen = true; break; }
                    if (!n) break;
                    BYTE* d = nullptr; UINT32 got = 0; DWORD fl = 0; UINT64 dp = 0, qp = 0;
                    hr = cc->GetBuffer(&d, &got, &fl, &dp, &qp);
                    if (FAILED(hr)) { Log(L->label + ": GetBuffer " + Hex(hr) + ", reopening"); reopen = true; break; }
                    size_t cnt = size_t(got) * size_t(ch); tmp.resize(cnt);
                    if (fl & AUDCLNT_BUFFERFLAGS_SILENT) std::fill(tmp.begin(), tmp.end(), 0.f);
                    else if (isFloat) memcpy(tmp.data(), d, cnt * 4);
                    else { auto q = reinterpret_cast<int16_t*>(d); for (size_t i = 0; i < cnt; ++i) tmp[i] = q[i] / 32768.0f; }
                    // Evidence for audio that arrives late after the device was idle: log the first packets after any pause in delivery.
                    ULONGLONG tk = GetTickCount64(); if (L->loopback && tk - lastPktTick > 800) afterGap = 3; lastPktTick = tk;
                    if (afterGap > 0 && traced < 40) {
                        auto before = mx->Stats(L->id); mx->Push(L->id, LONGLONG(qp), tmp.data(), got); auto after = mx->Stats(L->id);
                        char b[220]; snprintf(b, sizeof b, "%s resumed, packet %d of 3: %u frames, flags 0x%lx, timestamp age %.1f ms, late frames +%llu, resyncs +%d",
                                              L->label.c_str(), 4 - afterGap, got, static_cast<unsigned long>(fl), double(Qpc100() - LONGLONG(qp)) / 1e4,
                                              static_cast<unsigned long long>(after.lateFrames - before.lateFrames), after.resyncs - before.resyncs);
                        Log(b); ++traced; --afterGap;
                    } else { if (afterGap > 0) --afterGap; mx->Push(L->id, LONGLONG(qp), tmp.data(), got); }
                    cc->ReleaseBuffer(got);
                }
            }
            ULONGLONG now = GetTickCount64();
            if (now - lastPoll > 1000) {
                lastPoll = now;
                ComPtr<IMMDevice> cur;
                if (SUCCEEDED(en->GetDefaultAudioEndpoint(L->flow, eConsole, &cur))) {
                    LPWSTR cid = nullptr; cur->GetId(&cid); if (cid && devId != cid) { Log(L->label + ": default device changed, reopening"); reopen = true; } CoTaskMemFree(cid);
                } else { reopen = true; }
            }
        }
        ac->Stop(); CloseHandle(evt);
    }
}

// ------------------------------------------------------------------ the recorder
struct Recorder::Impl {
    RecordConfig cfg;
    std::atomic<bool> running{false}, paused{false};
    LONGLONG t0 = 0;
    // pause bookkeeping (QPC 100 ns)
    std::mutex pauseMu; std::vector<std::pair<LONGLONG, LONGLONG>> pauses; LONGLONG pauseStart = 0;
    // output
    ComPtr<IMFSinkWriter> sw; DWORD vStream = 0, aStream = 0; bool haveAudio = false; std::mutex writerMu;
    std::wstring path;
    // video
    int outW = 0, outH = 0, monW = 0, monH = 0, boxL = 0, boxT = 0;
    std::thread videoTh; std::atomic<bool> videoStop{false};
    std::atomic<uint64_t> vFrames{0}, vDropped{0};
    std::atomic<bool> haveFrame{false};
    // audio
    std::unique_ptr<StreamingMixer> mixer; LiveSource sys, mic; bool useSys = false, useMic = false;
    std::thread audioTh; std::atomic<bool> audioStop{false}; std::atomic<uint64_t> aBlocks{0};
    // errors
    std::mutex errMu; std::string asyncError; std::vector<std::string> warnings;
    std::atomic<bool> timerRaised{false};
    std::atomic<LONGLONG> stopQpc{0}; double finalSeconds = 0;

    void SetError(const std::string& e) { std::lock_guard<std::mutex> l(errMu); if (asyncError.empty()) { asyncError = e; Log("ERROR: " + e); } }

    // Maps a QPC time to recorded-time (excluding pauses). Returns false if the time falls inside a pause.
    bool MapTime(LONGLONG q, LONGLONG& stamp) {
        std::lock_guard<std::mutex> l(pauseMu);
        LONGLONG removed = 0;
        for (auto& p : pauses) { if (q >= p.first && q < p.second) return false; if (p.second <= q) removed += p.second - p.first; }
        if (pauseStart && q >= pauseStart) return false;
        stamp = q - t0 - removed; return stamp >= 0;
    }

    bool OpenWriter(bool hw, std::string& err);
    void VideoLoop(std::promise<std::string>* ready);
    void AudioLoop();
};

bool Recorder::Impl::OpenWriter(bool hw, std::string& err) {
    ComPtr<IMFAttributes> a; MFCreateAttributes(&a, 4);
    a->SetUINT32(MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, hw ? TRUE : FALSE);
    a->SetUINT32(MF_SINK_WRITER_DISABLE_THROTTLING, TRUE);
    a->SetGUID(MF_TRANSCODE_CONTAINERTYPE, MFTranscodeContainerType_FMPEG4);
    sw.Reset();
    HRESULT hr = MFCreateSinkWriterFromURL(path.c_str(), nullptr, a.Get(), &sw);
    if (FAILED(hr)) { err = "Cannot create the output file (" + Hex(hr) + "). Check the folder exists and is writable."; return false; }
    const int fps = cfg.fps;
    static const double bpp[3] = {0.05, 0.08, 0.12};
    double bitrate = double(outW) * outH * fps * bpp[std::clamp(cfg.quality, 0, 2)];
    bitrate = std::clamp(bitrate, 1.5e6, 60e6);
    ComPtr<IMFMediaType> vo; MFCreateMediaType(&vo);
    vo->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video); vo->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_H264);
    vo->SetUINT32(MF_MT_AVG_BITRATE, UINT32(bitrate)); vo->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    MFSetAttributeSize(vo.Get(), MF_MT_FRAME_SIZE, UINT32(outW), UINT32(outH)); MFSetAttributeRatio(vo.Get(), MF_MT_FRAME_RATE, UINT32(fps), 1);
    MFSetAttributeRatio(vo.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1); vo->SetUINT32(MF_MT_MPEG2_PROFILE, 100 /* High */);
    hr = sw->AddStream(vo.Get(), &vStream); if (FAILED(hr)) { err = "Video encoder setup failed (" + Hex(hr) + ")"; return false; }
    ComPtr<IMFMediaType> vi; MFCreateMediaType(&vi);
    vi->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video); vi->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_RGB32);
    vi->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    MFSetAttributeSize(vi.Get(), MF_MT_FRAME_SIZE, UINT32(outW), UINT32(outH)); MFSetAttributeRatio(vi.Get(), MF_MT_FRAME_RATE, UINT32(fps), 1);
    MFSetAttributeRatio(vi.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1); vi->SetUINT32(MF_MT_DEFAULT_STRIDE, UINT32(outW * 4));
    hr = sw->SetInputMediaType(vStream, vi.Get(), nullptr); if (FAILED(hr)) { err = "Video input setup failed (" + Hex(hr) + ")"; return false; }
    if (haveAudio) {
        ComPtr<IMFMediaType> ao; MFCreateMediaType(&ao);
        ao->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio); ao->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_AAC);
        ao->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16); ao->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, 48000); ao->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, 2);
        ao->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, 24000); ao->SetUINT32(MF_MT_AUDIO_BLOCK_ALIGNMENT, 1);
        ao->SetUINT32(MF_MT_AAC_AUDIO_PROFILE_LEVEL_INDICATION, 0x29); ao->SetUINT32(MF_MT_AAC_PAYLOAD_TYPE, 0);
        hr = sw->AddStream(ao.Get(), &aStream); if (FAILED(hr)) { err = "Audio encoder setup failed (" + Hex(hr) + ")"; return false; }
        ComPtr<IMFMediaType> ai; MFCreateMediaType(&ai);
        ai->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio); ai->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_PCM);
        ai->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16); ai->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, 48000); ai->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, 2);
        ai->SetUINT32(MF_MT_AUDIO_BLOCK_ALIGNMENT, 4); ai->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, 192000);
        hr = sw->SetInputMediaType(aStream, ai.Get(), nullptr); if (FAILED(hr)) { err = "Audio input setup failed (" + Hex(hr) + ")"; return false; }
    }
    hr = sw->BeginWriting(); if (FAILED(hr)) { err = "Cannot start writing (" + Hex(hr) + ")"; return false; }
    Log(std::string("Writer ready: ") + std::to_string(outW) + "x" + std::to_string(outH) + " @" + std::to_string(fps) + " fps, " +
        std::to_string(int(bitrate / 1000)) + " kbps, hardware transforms " + (hw ? "allowed" : "off") + (haveAudio ? ", audio AAC 48 kHz stereo" : ", no audio"));
    return true;
}

void Recorder::Impl::VideoLoop(std::promise<std::string>* ready) {
    // This thread is MTA and owns the capture session for its whole life.
    winrt::init_apartment(winrt::apartment_type::multi_threaded);
    std::string initErr;
    ComPtr<ID3D11Device> dev; ComPtr<ID3D11DeviceContext> ctx; ComPtr<ID3D11Texture2D> latest, staging;
    std::mutex gpuMu;
    wgc::GraphicsCaptureItem item{nullptr}; wgc::Direct3D11CaptureFramePool pool{nullptr}; wgc::GraphicsCaptureSession session{nullptr};
    try {
        if (!wgc::GraphicsCaptureSession::IsSupported()) throw std::runtime_error("Screen capture is not supported on this version of Windows (needs Windows 10 version 1903 or later).");
        auto mons = ListMonitors();
        if (cfg.monitorIndex < 0 || size_t(cfg.monitorIndex) >= mons.size()) throw std::runtime_error("The selected display is no longer available.");
        HMONITOR mon = static_cast<HMONITOR>(mons[size_t(cfg.monitorIndex)].handle);
        // adapter that owns the monitor
        ComPtr<IDXGIFactory1> fac; CreateDXGIFactory1(IID_PPV_ARGS(&fac)); ComPtr<IDXGIAdapter1> ad;
        for (UINT i = 0; !ad; ++i) {
            ComPtr<IDXGIAdapter1> a; if (fac->EnumAdapters1(i, &a) == DXGI_ERROR_NOT_FOUND) break;
            for (UINT o = 0;; ++o) { ComPtr<IDXGIOutput> out; if (a->EnumOutputs(o, &out) == DXGI_ERROR_NOT_FOUND) break; DXGI_OUTPUT_DESC od; out->GetDesc(&od); if (od.Monitor == mon) { ad = a; break; } }
        }
        D3D_FEATURE_LEVEL fl;
        HRESULT hr = D3D11CreateDevice(ad.Get(), ad ? D3D_DRIVER_TYPE_UNKNOWN : D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION, &dev, &fl, &ctx);
        if (FAILED(hr)) throw std::runtime_error("Cannot create a graphics device (" + Hex(hr) + ").");
        auto interop = winrt::get_activation_factory<wgc::GraphicsCaptureItem, IGraphicsCaptureItemInterop>();
        hr = interop->CreateForMonitor(mon, winrt::guid_of<wgc::GraphicsCaptureItem>(), winrt::put_abi(item));
        if (FAILED(hr)) throw std::runtime_error("Cannot capture this display (" + Hex(hr) + ").");
        monW = item.Size().Width; monH = item.Size().Height;
        // output rectangle (even dimensions, inside the monitor)
        int rx = 0, ry = 0, rw = monW, rh = monH;
        if (cfg.region) { rx = std::clamp(cfg.rx, 0, monW - 16); ry = std::clamp(cfg.ry, 0, monH - 16); rw = std::clamp(cfg.rw, 16, monW - rx); rh = std::clamp(cfg.rh, 16, monH - ry); }
        rw &= ~1; rh &= ~1; outW = rw; outH = rh; boxL = rx; boxT = ry;
        D3D11_TEXTURE2D_DESC td{}; td.Width = UINT(monW); td.Height = UINT(monH); td.MipLevels = 1; td.ArraySize = 1; td.Format = DXGI_FORMAT_B8G8R8A8_UNORM; td.SampleDesc.Count = 1; td.Usage = D3D11_USAGE_DEFAULT;
        if (FAILED(dev->CreateTexture2D(&td, nullptr, &latest))) throw std::runtime_error("Out of graphics memory.");
        td.Width = UINT(outW); td.Height = UINT(outH); td.Usage = D3D11_USAGE_STAGING; td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        if (FAILED(dev->CreateTexture2D(&td, nullptr, &staging))) throw std::runtime_error("Out of graphics memory.");
        ComPtr<IDXGIDevice> dxgiDev; dev.As(&dxgiDev);
        winrt::com_ptr<::IInspectable> insp; winrt::check_hresult(CreateDirect3D11DeviceFromDXGIDevice(dxgiDev.Get(), insp.put()));
        pool = wgc::Direct3D11CaptureFramePool::CreateFreeThreaded(insp.as<d3dwrt::IDirect3DDevice>(), winrt::Windows::Graphics::DirectX::DirectXPixelFormat::B8G8R8A8UIntNormalized, 3, item.Size());
        pool.FrameArrived([&](wgc::Direct3D11CaptureFramePool const& p, winrt::Windows::Foundation::IInspectable const&) {
            auto f = p.TryGetNextFrame(); if (!f) return;
            auto acc = f.Surface().as<::Windows::Graphics::DirectX::Direct3D11::IDirect3DDxgiInterfaceAccess>();
            ComPtr<ID3D11Texture2D> src; if (FAILED(acc->GetInterface(IID_PPV_ARGS(src.GetAddressOf())))) return;
            D3D11_TEXTURE2D_DESC sd; src->GetDesc(&sd); if (int(sd.Width) != monW || int(sd.Height) != monH) return;
            std::lock_guard<std::mutex> l(gpuMu); ctx->CopyResource(latest.Get(), src.Get()); haveFrame = true;
        });
        session = pool.CreateCaptureSession(item);
        try { session.IsCursorCaptureEnabled(true); } catch (...) {}
        try { session.IsBorderRequired(false); } catch (...) {}
        // writer needs the final frame size, so it is opened here (still before capture starts)
        std::string werr;
        if (!OpenWriter(true, werr)) { Log("Writer with hardware transforms failed: " + werr + "; retrying software only"); if (!OpenWriter(false, werr)) throw std::runtime_error(werr); }
        t0 = Qpc100();   // the shared timeline starts here, once capture is really running
        session.StartCapture();
    } catch (const winrt::hresult_error& e) {
        initErr = "Screen capture failed: " + Narrow(std::wstring(e.message().c_str())) + " (" + Hex(e.code()) + ")";
    } catch (const std::exception& e) { initErr = e.what(); }
    ready->set_value(initErr);
    if (!initErr.empty()) { winrt::uninit_apartment(); return; }

    // ---- frame pacing loop: constant frame rate, last frame repeated when the screen is static
    const int64_t period = 10000000LL / cfg.fps;
    int64_t nextK = 0; const UINT32 frameBytes = UINT32(outW) * UINT32(outH) * 4;
    D3D11_BOX box{UINT(boxL), UINT(boxT), 0, UINT(boxL + outW), UINT(boxT + outH), 1};
    int64_t lastStampWritten = -1;
    while (!videoStop) {
        if (paused) { Sleep(5); continue; }
        LONGLONG stamp = 0;
        if (!MapTime(Qpc100(), stamp)) { Sleep(2); continue; }
        int64_t k = stamp / period;
        if (k < nextK) { int64_t wait = (nextK * period - stamp) / 10000; if (wait > 2) Sleep(DWORD(wait - 1)); else Sleep(0); continue; }
        if (!haveFrame) { nextK = k + 1; continue; }
        if (k > nextK) vDropped += uint64_t(k - nextK);
        ComPtr<IMFMediaBuffer> mb; if (FAILED(MFCreateMemoryBuffer(frameBytes, &mb))) { SetError("Out of memory."); break; }
        BYTE* dst = nullptr; mb->Lock(&dst, nullptr, nullptr);
        {
            std::lock_guard<std::mutex> l(gpuMu);
            ctx->CopySubresourceRegion(staging.Get(), 0, 0, 0, 0, latest.Get(), 0, &box);
            D3D11_MAPPED_SUBRESOURCE m;
            if (SUCCEEDED(ctx->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &m))) {
                for (int y = 0; y < outH; ++y) memcpy(dst + size_t(y) * outW * 4, static_cast<BYTE*>(m.pData) + size_t(y) * m.RowPitch, size_t(outW) * 4);
                ctx->Unmap(staging.Get(), 0);
            }
        }
        mb->Unlock(); mb->SetCurrentLength(frameBytes);
        ComPtr<IMFSample> s; MFCreateSample(&s); s->AddBuffer(mb.Get());
        LONGLONG st = k * period; if (st <= lastStampWritten) st = lastStampWritten + 1;
        s->SetSampleTime(st); s->SetSampleDuration(period);
        HRESULT hr; { std::lock_guard<std::mutex> l(writerMu); hr = sw ? sw->WriteSample(vStream, s.Get()) : E_FAIL; }
        if (FAILED(hr)) { SetError("Writing video failed (" + Hex(hr) + "). The disk may be full."); break; }
        lastStampWritten = st; ++vFrames; nextK = k + 1;
    }
    try { session.Close(); pool.Close(); } catch (...) {}
    winrt::uninit_apartment();
}

void Recorder::Impl::AudioLoop() {
    std::vector<int16_t> out; uint64_t blockIdx = 0;
    auto flush = [&](std::vector<int16_t>& run, LONGLONG runStamp) {
        if (run.empty()) return;
        UINT32 frames = UINT32(run.size() / 2), bytes = frames * 4;
        ComPtr<IMFMediaBuffer> mb; if (FAILED(MFCreateMemoryBuffer(bytes, &mb))) return;
        BYTE* d = nullptr; mb->Lock(&d, nullptr, nullptr); memcpy(d, run.data(), bytes); mb->Unlock(); mb->SetCurrentLength(bytes);
        ComPtr<IMFSample> s; MFCreateSample(&s); s->AddBuffer(mb.Get());
        s->SetSampleTime(runStamp); s->SetSampleDuration(LONGLONG(frames) * 10000000LL / 48000);
        HRESULT hr; { std::lock_guard<std::mutex> l(writerMu); hr = sw ? sw->WriteSample(aStream, s.Get()) : E_FAIL; }
        if (FAILED(hr)) SetError("Writing audio failed (" + Hex(hr) + ").");
        aBlocks += frames / StreamingMixer::kBlock; run.clear();
    };
    auto pullOnce = [&](LONGLONG now) {
        out.clear(); size_t n = mixer->Pull(now, out);
        std::vector<int16_t> run; LONGLONG runStamp = 0;
        for (size_t b = 0; b < n; ++b, ++blockIdx) {
            LONGLONG tb = t0 + LONGLONG(double(blockIdx) * StreamingMixer::kBlock * 1e7 / StreamingMixer::kRate);
            LONGLONG stamp, sq = stopQpc;
            if ((sq && tb >= sq) || !MapTime(tb, stamp)) { flush(run, runStamp); continue; }
            if (run.empty()) runStamp = stamp;
            run.insert(run.end(), out.begin() + long(b * StreamingMixer::kBlock * 2), out.begin() + long((b + 1) * StreamingMixer::kBlock * 2));
        }
        flush(run, runStamp);
    };
    while (!audioStop) { pullOnce(Qpc100()); Sleep(5); }
    pullOnce(stopQpc + 5000000LL);   // final flush: everything up to the stop time plus the mixer margin
}

// ------------------------------------------------------------------ public API
Recorder::Recorder() : p_(new Impl) {
    MFStartup(MF_VERSION);
}
Recorder::~Recorder() {
    if (p_->running) { std::string e; Stop(e); }
    MFShutdown();
}

bool Recorder::Running() const { return p_->running; }
bool Recorder::Paused() const { return p_->paused; }
std::string Recorder::AsyncError() const { std::lock_guard<std::mutex> l(p_->errMu); return p_->asyncError; }
std::vector<std::string> Recorder::Warnings() const {
    std::vector<std::string> w;
    auto chk = [&](LiveSource& s, const char* what) {
        if (!s.everOpened && s.consecutiveFails >= 3) { std::lock_guard<std::mutex> l(s.mu); w.push_back(std::string(what) + " is not available" + (s.lastProblem.empty() ? "" : " (" + s.lastProblem + ")") + ". Recording continues without it."); }
    };
    if (p_->running) { if (p_->useSys) chk(p_->sys, "System audio"); if (p_->useMic) chk(p_->mic, "The microphone (check Windows Settings > Privacy > Microphone)"); }
    return w;
}
double Recorder::ElapsedSeconds() const {
    if (!p_->running) return p_->finalSeconds;
    LONGLONG now = p_->paused ? 0 : Qpc100();
    LONGLONG stamp = 0;
    if (p_->paused) { std::lock_guard<std::mutex> l(p_->pauseMu); LONGLONG removed = 0; for (auto& q : p_->pauses) removed += q.second - q.first; return double(p_->pauseStart - p_->t0 - removed) / 1e7; }
    if (p_->MapTime(now, stamp)) return double(stamp) / 1e7;
    return 0;
}
int64_t Recorder::FileBytes() const {
    std::error_code ec; auto s = std::filesystem::file_size(p_->path, ec); return ec ? 0 : int64_t(s);
}

void Recorder::Pause() {
    if (!p_->running || p_->paused) return;
    { std::lock_guard<std::mutex> l(p_->pauseMu); p_->pauseStart = Qpc100(); }
    p_->paused = true; Log("Paused");
}
void Recorder::Resume() {
    if (!p_->running || !p_->paused) return;
    { std::lock_guard<std::mutex> l(p_->pauseMu); p_->pauses.emplace_back(p_->pauseStart, Qpc100()); p_->pauseStart = 0; }
    p_->paused = false; Log("Resumed");
}

bool Recorder::Start(const RecordConfig& cfg, std::string& error) {
    Impl& s = *p_;
    if (s.running) { error = "Already recording."; return false; }
    s.cfg = cfg; s.cfg.fps = std::clamp(cfg.fps, 10, 60);
    s.path = cfg.outputPath; s.pauses.clear(); s.pauseStart = 0; s.paused = false; s.asyncError.clear(); s.warnings.clear();
    s.stopQpc = 0; s.vFrames = 0; s.vDropped = 0; s.aBlocks = 0; s.haveFrame = false; s.videoStop = false; s.audioStop = false; s.finalSeconds = 0;
    s.useSys = cfg.systemAudio; s.useMic = cfg.microphone; s.haveAudio = s.useSys || s.useMic;
    std::error_code ec; std::filesystem::create_directories(std::filesystem::path(s.path).parent_path(), ec);
    { std::ofstream t(s.path, std::ios::binary | std::ios::app); if (!t) { error = "Cannot write to " + Narrow(s.path) + ". Choose another folder."; return false; } }
    std::filesystem::remove(s.path, ec);
    timeBeginPeriod(1);
    Log("Start: monitor " + std::to_string(cfg.monitorIndex) + (cfg.region ? ", region " + std::to_string(cfg.rw) + "x" + std::to_string(cfg.rh) : ", full screen") + ", " + std::to_string(s.cfg.fps) + " fps, quality " + std::to_string(cfg.quality) +
        ", system audio " + (s.useSys ? "on" : "off") + ", microphone " + (s.useMic ? "on" : "off"));
    std::promise<std::string> ready; auto fut = ready.get_future();
    s.videoTh = std::thread([&s, &ready] { s.VideoLoop(&ready); });
    std::string initErr = fut.get();
    if (!initErr.empty()) { s.videoTh.join(); s.sw.Reset(); timeEndPeriod(1); error = initErr; Log("Start failed: " + initErr); return false; }
    s.running = true;
    if (s.haveAudio) {
        s.mixer = std::make_unique<StreamingMixer>(s.t0);
        if (s.useSys) { s.sys.label = "system audio"; s.sys.flow = eRender; s.sys.loopback = true; s.sys.run = true; s.sys.everOpened = false; s.sys.consecutiveFails = 0; s.sys.id = s.mixer->AddSource(48000, 2); }
        if (s.useMic) { s.mic.label = "microphone"; s.mic.flow = eCapture; s.mic.loopback = false; s.mic.run = true; s.mic.everOpened = false; s.mic.consecutiveFails = 0; s.mic.id = s.mixer->AddSource(48000, 2); }
        // mixer sources created; start the device threads
        if (s.useSys) s.sys.th = std::thread(LiveLoop, &s.sys, s.mixer.get());
        if (s.useMic) s.mic.th = std::thread(LiveLoop, &s.mic, s.mixer.get());
        s.audioTh = std::thread([&s] { s.AudioLoop(); });
    }
    return true;
}

bool Recorder::Stop(std::string& error, RecordStats* stats) {
    Impl& s = *p_;
    if (!s.running) { error = "Not recording."; return false; }
    if (s.paused) Resume();
    s.stopQpc = Qpc100();
    { LONGLONG stamp = 0; s.finalSeconds = s.MapTime(s.stopQpc - 1, stamp) ? double(stamp) / 1e7 : 0; }
    s.videoStop = true; s.videoTh.join();
    if (s.haveAudio) {
        if (s.useSys) s.sys.run = false; if (s.useMic) s.mic.run = false;
        if (s.useSys && s.sys.th.joinable()) s.sys.th.join();
        if (s.useMic && s.mic.th.joinable()) s.mic.th.join();
        s.audioStop = true; s.audioTh.join();
    }
    s.running = false;
    HRESULT hr = S_OK; { std::lock_guard<std::mutex> l(s.writerMu); if (s.sw) { hr = s.sw->Finalize(); s.sw.Reset(); } }
    timeEndPeriod(1);
    RecordStats st; st.seconds = s.finalSeconds; st.videoFrames = s.vFrames; st.videoDropped = s.vDropped; st.audioBlocks = s.aBlocks; st.width = s.outW; st.height = s.outH;
    { std::error_code ec; auto sz = std::filesystem::file_size(s.path, ec); st.fileBytes = ec ? 0 : int64_t(sz); }
    char b[256]; snprintf(b, sizeof b, "Stopped: %.1f s, %llu video frames (%llu dropped), %llu audio blocks, %.2f MB", st.seconds, (unsigned long long)st.videoFrames, (unsigned long long)st.videoDropped, (unsigned long long)st.audioBlocks, double(st.fileBytes) / 1e6);
    st.notes.push_back(b);
    if (s.mixer) for (int i = 0; i < 2; ++i) {
        LiveSource* L = i == 0 ? &s.sys : &s.mic; bool used = i == 0 ? s.useSys : s.useMic; if (!used) continue;
        auto m = s.mixer->Stats(L->id);
        snprintf(b, sizeof b, "%s: %llu packets, %d resyncs, %d slips, %llu late frames, opened %d time(s)", L->label.c_str(), (unsigned long long)m.packets, m.resyncs, m.slips, (unsigned long long)m.lateFrames, L->opens.load());
        st.notes.push_back(b);
    }
    for (auto& n : st.notes) Log(n);
    s.mixer.reset();
    if (stats) *stats = st;
    std::string ae = AsyncError();
    if (FAILED(hr)) { error = "Finishing the file failed (" + Hex(hr) + ")."; Log(error); return false; }
    if (!ae.empty()) { error = ae; return false; }
    return true;
}

} // namespace bz
