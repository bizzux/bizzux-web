// Bizzux Screen Recorder, Milestone 3 spike: audio capture, mixing and A/V sync measurement.
//   m3 devices
//   m3 capture <seconds> <outdir>   loopback (system audio) + microphone: clock drift, gaps, timestamp-placed
//                                   mix at 48 kHz stereo, AAC in fragmented MP4, read-back check
//   m3 sync <pulses> <outdir>       plays quiet 1 kHz beeps while flashing a window; records them through
//                                   WASAPI loopback and Windows.Graphics.Capture; reports the audio-minus-video
//                                   offset of the recorded timestamps
// Original code written for Bizzux from public Microsoft API documentation.

#include <windows.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <functiondiscoverykeys_devpkey.h>
#include <d3d11.h>
#include <dxgi1_2.h>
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
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <mutex>
#include <numeric>
#include <string>
#include <thread>
#include <vector>

#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "dwmapi.lib")
#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "dxgi.lib")
#pragma comment(lib, "mfplat.lib")
#pragma comment(lib, "mf.lib")
#pragma comment(lib, "mfreadwrite.lib")
#pragma comment(lib, "mfuuid.lib")
#pragma comment(lib, "windowsapp.lib")

using Microsoft::WRL::ComPtr;
namespace wgc = winrt::Windows::Graphics::Capture;
namespace d3dwrt = winrt::Windows::Graphics::DirectX::Direct3D11;

static LONGLONG g_freq = 1;
// Current QPC in 100 ns units (the same timeline as IAudioCaptureClient qpcPosition).
static LONGLONG Qpc100() {
    LARGE_INTEGER c; QueryPerformanceCounter(&c);
    return (c.QuadPart / g_freq) * 10000000LL + (c.QuadPart % g_freq) * 10000000LL / g_freq;
}
static double Ms(LONGLONG t100) { return double(t100) / 10000.0; }
static std::string Narrow(const WCHAR* w) { char b[512]; WideCharToMultiByte(CP_UTF8, 0, w, -1, b, 512, nullptr, nullptr); return b; }
static double Pct(std::vector<double> v, double p) {
    if (v.empty()) return 0; std::sort(v.begin(), v.end());
    return v[std::min(v.size() - 1, size_t(p * (v.size() - 1) + 0.5))];
}

// ================================================================= WASAPI capture stream
struct Pkt { LONGLONG qpc; UINT64 devPos; UINT32 frames; DWORD flags; size_t off; };

struct Stream {
    std::string label, device;
    bool loopback = false;
    ComPtr<IAudioClient> ac; ComPtr<IAudioCaptureClient> cc;
    int rate = 0, ch = 0; bool isFloat = false; int bits = 0;
    HANDLE evt = nullptr; std::thread th; std::atomic<bool> run{false};
    HRESULT openHr = S_OK, startHr = S_OK;
    std::vector<Pkt> pk; std::vector<float> samples;   // interleaved, ch per frame
    int timeouts = 0; std::vector<LONGLONG> timeoutAt;
};

static std::string DeviceName(IMMDevice* d) {
    ComPtr<IPropertyStore> ps; PROPVARIANT v; PropVariantInit(&v); std::string r = "(unnamed)";
    if (SUCCEEDED(d->OpenPropertyStore(STGM_READ, &ps)) && SUCCEEDED(ps->GetValue(PKEY_Device_FriendlyName, &v)) && v.vt == VT_LPWSTR) r = Narrow(v.pwszVal);
    PropVariantClear(&v); return r;
}

static bool IsFloatFmt(const WAVEFORMATEX* w) {
    if (w->wBitsPerSample != 32) return false;
    if (w->wFormatTag == WAVE_FORMAT_IEEE_FLOAT) return true;
    if (w->wFormatTag == WAVE_FORMAT_EXTENSIBLE) return reinterpret_cast<const WAVEFORMATEXTENSIBLE*>(w)->SubFormat.Data1 == WAVE_FORMAT_IEEE_FLOAT;
    return false;
}

static bool OpenStream(Stream& s, EDataFlow flow, bool loopback, const char* label) {
    s.label = label; s.loopback = loopback;
    ComPtr<IMMDeviceEnumerator> en; ComPtr<IMMDevice> dev;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&en)))) return false;
    HRESULT hr = en->GetDefaultAudioEndpoint(flow, eConsole, &dev);
    if (FAILED(hr)) { s.openHr = hr; return false; }
    s.device = DeviceName(dev.Get());
    hr = dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, &s.ac);
    if (FAILED(hr)) { s.openHr = hr; return false; }
    WAVEFORMATEX* wf = nullptr; hr = s.ac->GetMixFormat(&wf);
    if (FAILED(hr)) { s.openHr = hr; return false; }
    s.rate = int(wf->nSamplesPerSec); s.ch = int(wf->nChannels); s.bits = wf->wBitsPerSample; s.isFloat = IsFloatFmt(wf);
    DWORD flags = AUDCLNT_STREAMFLAGS_EVENTCALLBACK | (loopback ? AUDCLNT_STREAMFLAGS_LOOPBACK : 0);
    hr = s.ac->Initialize(AUDCLNT_SHAREMODE_SHARED, flags, 0, 0, wf, nullptr);
    CoTaskMemFree(wf);
    if (FAILED(hr)) { s.openHr = hr; return false; }
    s.evt = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    s.ac->SetEventHandle(s.evt);
    hr = s.ac->GetService(IID_PPV_ARGS(&s.cc));
    if (FAILED(hr)) { s.openHr = hr; return false; }
    if (!s.isFloat && s.bits != 16) { printf("%s: unsupported sample format (%d bit)\n", label, s.bits); return false; }
    return true;
}

static void CaptureLoop(Stream* s) {
    s->startHr = s->ac->Start();
    if (FAILED(s->startHr)) return;
    while (s->run) {
        DWORD w = WaitForSingleObject(s->evt, 200);
        if (w == WAIT_TIMEOUT) { s->timeouts++; s->timeoutAt.push_back(Qpc100()); continue; }
        UINT32 n = 0;
        while (SUCCEEDED(s->cc->GetNextPacketSize(&n)) && n) {
            BYTE* d = nullptr; UINT32 got = 0; DWORD fl = 0; UINT64 dp = 0, qp = 0;
            if (FAILED(s->cc->GetBuffer(&d, &got, &fl, &dp, &qp))) break;
            Pkt p{LONGLONG(qp), dp, got, fl, s->samples.size()};
            size_t cnt = size_t(got) * s->ch;
            if (fl & AUDCLNT_BUFFERFLAGS_SILENT) s->samples.insert(s->samples.end(), cnt, 0.f);
            else if (s->isFloat) { auto f = reinterpret_cast<float*>(d); s->samples.insert(s->samples.end(), f, f + cnt); }
            else { auto q = reinterpret_cast<int16_t*>(d); for (size_t i = 0; i < cnt; ++i) s->samples.push_back(q[i] / 32768.0f); }
            s->pk.push_back(p);
            s->cc->ReleaseBuffer(got);
        }
    }
    s->ac->Stop();
}

static void StartStream(Stream& s) { s.run = true; s.th = std::thread(CaptureLoop, &s); }
static void StopStream(Stream& s) { s.run = false; if (s.th.joinable()) s.th.join(); }

// ================================================================= analysis
static void Analyse(const Stream& s) {
    printf("\n[%s] %s  %d Hz  %d ch  %s\n", s.label.c_str(), s.device.c_str(), s.rate, s.ch, s.isFloat ? "float32" : "int16");
    if (s.pk.empty()) { printf("  no packets received (timeouts %d)\n", s.timeouts); return; }
    UINT64 frames = 0; int disc = 0, silent = 0, tserr = 0; UINT64 silentFrames = 0;
    std::vector<double> gaps; double maxGap = 0; int gapsOver50 = 0;
    for (size_t i = 0; i < s.pk.size(); ++i) {
        auto& p = s.pk[i]; frames += p.frames;
        if (p.flags & AUDCLNT_BUFFERFLAGS_DATA_DISCONTINUITY) ++disc;
        if (p.flags & AUDCLNT_BUFFERFLAGS_SILENT) { ++silent; silentFrames += p.frames; }
        if (p.flags & AUDCLNT_BUFFERFLAGS_TIMESTAMP_ERROR) ++tserr;
        if (i) { double g = Ms(p.qpc - s.pk[i - 1].qpc); gaps.push_back(g); maxGap = std::max(maxGap, g); if (g > 50) ++gapsOver50; }
    }
    auto& a = s.pk.front(); auto& b = s.pk.back();
    double wall = Ms(b.qpc - a.qpc);                              // QPC span between first and last packet start
    double devFrames = double(b.devPos - a.devPos);               // device position advance over the same span
    double ppm = wall > 0 ? (devFrames / s.rate * 1000.0 / wall - 1.0) * 1e6 : 0;
    printf("  packets %zu, frames %llu (%.1f s of audio), QPC span %.1f s\n", s.pk.size(), frames, double(frames) / s.rate, wall / 1000.0);
    printf("  device clock vs QPC: %+.1f ppm  (positive = device clock runs fast)  [%+.2f ms per minute]\n", ppm, ppm * 60e3 / 1e6);
    printf("  packet interval ms: p50 %.1f p95 %.1f max %.1f; gaps >50 ms: %d; wait timeouts (200 ms): %d\n", Pct(gaps, 0.5), Pct(gaps, 0.95), maxGap, gapsOver50, s.timeouts);
    printf("  flags: discontinuity %d, silent packets %d (%.1f s), timestamp-error %d\n", disc, silent, double(silentFrames) / s.rate, tserr);
    // Peak level
    float pk = 0; for (float v : s.samples) pk = std::max(pk, std::fabs(v));
    printf("  peak level %.3f%s\n", pk, pk < 1e-4f ? "  (digital silence)" : "");
}

// ================================================================= placement + resample + mix (48 kHz stereo)
struct Placed { std::vector<float> buf; int resyncs = 0, slips = 0; double silenceMs = 0, overlapMs = 0; };

static Placed Place(const Stream& s, LONGLONG t0, int outRate, size_t outFrames) {
    Placed r; r.buf.assign(outFrames * 2, 0.f);
    if (s.pk.empty()) return r;
    const double ratio = double(s.rate) / outRate;     // input frames consumed per output frame
    const double resyncThresh = 0.020 * outRate;       // 20 ms: treat as a real gap or overlap
    const double slipThresh = 0.002 * outRate;         // 2 ms: nudge by one sample (drift compensation)
    long long outPos = -1; double t = 0; float prevL = 0, prevR = 0;
    for (auto& p : s.pk) {
        double expected = double(p.qpc - t0) * outRate / 1e7;
        if (outPos < 0) outPos = (long long)std::llround(expected);
        double err = expected - double(outPos);
        if (err > resyncThresh) { r.silenceMs += err * 1000.0 / outRate; outPos = (long long)std::llround(expected); t = 0; prevL = prevR = 0; ++r.resyncs; }
        else if (err < -resyncThresh) { r.overlapMs += -err * 1000.0 / outRate; outPos = (long long)std::llround(expected); t = 0; ++r.resyncs; }
        else if (err > slipThresh) { ++outPos; ++r.slips; }
        else if (err < -slipThresh) { --outPos; ++r.slips; }
        const float* in = &s.samples[p.off];
        auto L = [&](long long i) { return i < 0 ? prevL : in[size_t(i) * s.ch]; };
        auto R = [&](long long i) { return i < 0 ? prevR : in[size_t(i) * s.ch + (s.ch > 1 ? 1 : 0)]; };
        const long long n = p.frames;
        // t is in input frames relative to the frame before this packet (index -1).
        while (t < double(n)) {
            long long i = (long long)std::floor(t) - 1; double f = t - std::floor(t);
            float l = float(L(i) * (1 - f) + L(std::min(i + 1, n - 1)) * f);
            float rr = float(R(i) * (1 - f) + R(std::min(i + 1, n - 1)) * f);
            if (outPos >= 0 && size_t(outPos) < outFrames) { r.buf[size_t(outPos) * 2] = l; r.buf[size_t(outPos) * 2 + 1] = rr; }
            ++outPos; t += ratio;
        }
        t -= double(n); prevL = L(n - 1); prevR = R(n - 1);
    }
    return r;
}

// ================================================================= AAC to fragmented MP4 and read-back
static bool EncodeAac(const std::wstring& path, const std::vector<int16_t>& pcm, bool& fragmented) {
    fragmented = true;
    for (int attempt = 0; attempt < 2; ++attempt) {
        ComPtr<IMFAttributes> a; MFCreateAttributes(&a, 2);
        a->SetGUID(MF_TRANSCODE_CONTAINERTYPE, attempt == 0 ? MFTranscodeContainerType_FMPEG4 : MFTranscodeContainerType_MPEG4);
        ComPtr<IMFSinkWriter> sw;
        if (FAILED(MFCreateSinkWriterFromURL(path.c_str(), nullptr, a.Get(), &sw))) continue;
        ComPtr<IMFMediaType> o; MFCreateMediaType(&o);
        o->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio); o->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_AAC);
        o->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16); o->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, 48000); o->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, 2);
        o->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, 16000); o->SetUINT32(MF_MT_AUDIO_BLOCK_ALIGNMENT, 1);
        o->SetUINT32(MF_MT_AAC_AUDIO_PROFILE_LEVEL_INDICATION, 0x29); o->SetUINT32(MF_MT_AAC_PAYLOAD_TYPE, 0);
        DWORD st = 0; if (FAILED(sw->AddStream(o.Get(), &st))) continue;
        ComPtr<IMFMediaType> in; MFCreateMediaType(&in);
        in->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio); in->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_PCM);
        in->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16); in->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, 48000); in->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, 2);
        in->SetUINT32(MF_MT_AUDIO_BLOCK_ALIGNMENT, 4); in->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, 192000);
        if (FAILED(sw->SetInputMediaType(st, in.Get(), nullptr))) continue;
        if (FAILED(sw->BeginWriting())) continue;
        const size_t blk = 480;   // 10 ms
        for (size_t f = 0; f + blk <= pcm.size() / 2; f += blk) {
            ComPtr<IMFMediaBuffer> b; MFCreateMemoryBuffer(DWORD(blk * 4), &b);
            BYTE* d = nullptr; b->Lock(&d, nullptr, nullptr); memcpy(d, &pcm[f * 2], blk * 4); b->Unlock(); b->SetCurrentLength(DWORD(blk * 4));
            ComPtr<IMFSample> sm; MFCreateSample(&sm); sm->AddBuffer(b.Get());
            sm->SetSampleTime(LONGLONG(f) * 10000000LL / 48000); sm->SetSampleDuration(LONGLONG(blk) * 10000000LL / 48000);
            if (FAILED(sw->WriteSample(st, sm.Get()))) { printf("  WriteSample failed\n"); return false; }
        }
        if (FAILED(sw->Finalize())) continue;
        fragmented = (attempt == 0);
        return true;
    }
    return false;
}

static bool ReadBack(const std::wstring& path, double& seconds, int& samples) {
    ComPtr<IMFSourceReader> sr; if (FAILED(MFCreateSourceReaderFromURL(path.c_str(), nullptr, &sr))) return false;
    samples = 0; seconds = 0;
    for (;;) {
        DWORD fl = 0; LONGLONG ts = 0; ComPtr<IMFSample> s;
        HRESULT hr = sr->ReadSample(MF_SOURCE_READER_FIRST_AUDIO_STREAM, 0, nullptr, &fl, &ts, &s);
        if (FAILED(hr) || (fl & (MF_SOURCE_READERF_ENDOFSTREAM | MF_SOURCE_READERF_ERROR))) break;
        if (s) { ++samples; LONGLONG d = 0; s->GetSampleDuration(&d); seconds = double(ts + d) / 1e7; }
    }
    return samples > 0;
}

static bool Truncate(const std::wstring& src, const std::wstring& dst, double frac) {
    std::ifstream in(src, std::ios::binary); if (!in) return false;
    in.seekg(0, std::ios::end); auto sz = size_t(in.tellg()); in.seekg(0);
    std::vector<char> b(size_t(double(sz) * frac)); in.read(b.data(), std::streamsize(b.size()));
    std::ofstream o(dst, std::ios::binary); o.write(b.data(), std::streamsize(b.size())); return true;
}

// ================================================================= capture mode
static int CaptureMode(double seconds, const std::wstring& outDir) {
    Stream lb, mic;
    bool lbOk = OpenStream(lb, eRender, true, "system audio (loopback)");
    bool micOk = OpenStream(mic, eCapture, false, "microphone");
    printf("loopback open: %s (hr=0x%08lx)   microphone open: %s (hr=0x%08lx)\n", lbOk ? "ok" : "FAILED", lb.openHr, micOk ? "ok" : "FAILED", mic.openHr);
    if (!lbOk && !micOk) return 3;
    LONGLONG t0 = Qpc100();
    if (lbOk) StartStream(lb);
    if (micOk) StartStream(mic);
    printf("capturing %.0f s ... (nothing is played by this tool; the microphone is being recorded to a local file)\n", seconds);
    Sleep(DWORD(seconds * 1000));
    if (lbOk) StopStream(lb);
    if (micOk) StopStream(mic);
    LONGLONG t1 = Qpc100();
    if (lbOk) Analyse(lb);
    if (micOk) Analyse(mic);
    if (lbOk && micOk && !lb.pk.empty() && !mic.pk.empty())
        printf("\nstart offset between the two streams' first packets: %.1f ms (loopback minus mic)\n", Ms(lb.pk.front().qpc - mic.pk.front().qpc));

    const int outRate = 48000; size_t outFrames = size_t(double(t1 - t0) * outRate / 1e7) + outRate;
    Placed pl, pm; if (lbOk) pl = Place(lb, t0, outRate, outFrames); if (micOk) pm = Place(mic, t0, outRate, outFrames);
    printf("\nmixer (timestamp placement, 20 ms resync, 2 ms one-sample slip):\n");
    if (lbOk) printf("  loopback: resyncs %d, silence inserted %.0f ms, overlap dropped %.0f ms, drift slips %d\n", pl.resyncs, pl.silenceMs, pl.overlapMs, pl.slips);
    if (micOk) printf("  mic     : resyncs %d, silence inserted %.0f ms, overlap dropped %.0f ms, drift slips %d\n", pm.resyncs, pm.silenceMs, pm.overlapMs, pm.slips);
    std::vector<int16_t> pcm(outFrames * 2); int clipped = 0;
    for (size_t i = 0; i < outFrames * 2; ++i) {
        float v = (lbOk ? pl.buf[i] : 0.f) + (micOk ? pm.buf[i] : 0.f);
        if (v > 1.f) { v = 1.f; ++clipped; } if (v < -1.f) { v = -1.f; ++clipped; }
        pcm[i] = int16_t(std::lround(v * 32767.f));
    }
    printf("  mixed %.1f s at 48 kHz stereo, clipped samples %d\n", double(outFrames) / outRate, clipped);

    std::wstring out = outDir + L"\\m3_mix.mp4"; bool frag = true;
    if (!EncodeAac(out, pcm, frag)) { printf("AAC encode FAILED\n"); return 4; }
    std::ifstream f(out, std::ios::binary | std::ios::ate); double sz = double(f.tellg());
    double sec = 0; int n = 0; bool rd = ReadBack(out, sec, n);
    printf("\nAAC %s MP4: %.2f MB (%.0f kbps), read-back %s: %d samples, %.2f s (expected %.2f s)\n", frag ? "fragmented" : "plain", sz / 1e6, sz * 8 / 1e3 / (double(outFrames) / outRate), rd ? "OK" : "FAILED", n, sec, double(outFrames) / outRate);
    std::wstring tr = out + L".trunc.mp4";
    for (double fr : {0.6, 0.3}) { Truncate(out, tr, fr); double s2 = 0; int n2 = 0; bool r2 = ReadBack(tr, s2, n2); printf("  truncated to %.0f%%: %s, %.1f s recovered\n", fr * 100, r2 ? "playable" : "NOT playable", s2); }
    DeleteFileW(tr.c_str());
    return 0;
}

// ================================================================= sync mode: flash + beep
static std::atomic<bool> g_flashStop{false};
static std::atomic<bool> g_flashOn{false}, g_flashReq{false};
static HWND g_flashWnd = nullptr;
static void FlashThread() {
    WNDCLASSW wc{}; wc.lpfnWndProc = DefWindowProcW; wc.hInstance = GetModuleHandleW(nullptr); wc.lpszClassName = L"BizzuxM3Flash"; RegisterClassW(&wc);
    HWND w = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, wc.lpszClassName, L"M3 flash", WS_POPUP | WS_VISIBLE, 100, 100, 300, 300, nullptr, nullptr, wc.hInstance, nullptr);
    g_flashWnd = w; HDC dc = GetDC(w);
    HBRUSH black = CreateSolidBrush(RGB(0, 0, 0)), white = CreateSolidBrush(RGB(255, 255, 255)); RECT r{0, 0, 300, 300};
    FillRect(dc, &r, black);
    bool shown = false;
    while (!g_flashStop) {
        MSG m; while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&m);
        bool want = g_flashOn;
        if (want != shown) { FillRect(dc, &r, want ? white : black); shown = want; }
        Sleep(1);
    }
    ReleaseDC(w, dc); DestroyWindow(w);
}

// Plays a quiet 1 kHz tone burst on demand through the default render device.
struct Tone {
    ComPtr<IAudioClient> ac; ComPtr<IAudioRenderClient> rc; HANDLE evt = nullptr; int rate = 0, ch = 0; bool isFloat = false, ok = false;
    std::thread th; std::atomic<bool> run{false}; std::atomic<int> burstLeft{0}; double phase = 0; double latencyMs = 0;
    bool Open() {
        ComPtr<IMMDeviceEnumerator> en; ComPtr<IMMDevice> dev;
        if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&en)))) return false;
        if (FAILED(en->GetDefaultAudioEndpoint(eRender, eConsole, &dev))) return false;
        if (FAILED(dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, &ac))) return false;
        WAVEFORMATEX* wf = nullptr; if (FAILED(ac->GetMixFormat(&wf))) return false;
        rate = int(wf->nSamplesPerSec); ch = int(wf->nChannels); isFloat = IsFloatFmt(wf);
        if (!isFloat) { CoTaskMemFree(wf); return false; }
        HRESULT hr = ac->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_EVENTCALLBACK, 0, 0, wf, nullptr); CoTaskMemFree(wf);
        if (FAILED(hr)) return false;
        evt = CreateEventW(nullptr, FALSE, FALSE, nullptr); ac->SetEventHandle(evt);
        if (FAILED(ac->GetService(IID_PPV_ARGS(&rc)))) return false;
        REFERENCE_TIME lat = 0; ac->GetStreamLatency(&lat); latencyMs = double(lat) / 1e4;
        ok = true; return true;
    }
    void Fill() {
        UINT32 bufFrames = 0, pad = 0; ac->GetBufferSize(&bufFrames); ac->GetCurrentPadding(&pad);
        UINT32 n = bufFrames - pad; if (!n) return;
        BYTE* d = nullptr; if (FAILED(rc->GetBuffer(n, &d))) return;
        float* f = reinterpret_cast<float*>(d);
        for (UINT32 i = 0; i < n; ++i) {
            float v = 0;
            if (burstLeft > 0) { v = float(0.15 * std::sin(phase)); phase += 2 * 3.14159265358979 * 1000.0 / rate; --burstLeft; }
            for (int c = 0; c < ch; ++c) f[size_t(i) * ch + c] = v;
        }
        rc->ReleaseBuffer(n, 0);
    }
    void Start() {
        run = true; Fill(); ac->Start();
        th = std::thread([this] { while (run) { if (WaitForSingleObject(evt, 100) == WAIT_OBJECT_0) Fill(); } });
    }
    void Stop() { run = false; if (th.joinable()) th.join(); ac->Stop(); }
};

struct VF { LONGLONG ts; LONGLONG arrive; float lum; };

static int SyncMode(int pulses, const std::wstring& outDir) {
    (void)outDir;
    Stream lb; Tone tone;
    if (!OpenStream(lb, eRender, true, "loopback")) { printf("loopback open failed 0x%08lx\n", lb.openHr); return 3; }
    if (!tone.Open()) { printf("tone render open failed\n"); return 3; }
    printf("Output device: %s, %d Hz, render stream latency %.1f ms\n", lb.device.c_str(), lb.rate, tone.latencyMs);

    // D3D11 device + WGC on the primary monitor
    HMONITOR mon = MonitorFromPoint({0, 0}, MONITOR_DEFAULTTOPRIMARY);
    ComPtr<IDXGIFactory1> fac; CreateDXGIFactory1(IID_PPV_ARGS(&fac)); ComPtr<IDXGIAdapter1> ad; int mx = 0, my = 0;
    for (UINT i = 0; !ad; ++i) { ComPtr<IDXGIAdapter1> a; if (fac->EnumAdapters1(i, &a) == DXGI_ERROR_NOT_FOUND) break;
        for (UINT o = 0;; ++o) { ComPtr<IDXGIOutput> out; if (a->EnumOutputs(o, &out) == DXGI_ERROR_NOT_FOUND) break; DXGI_OUTPUT_DESC od; out->GetDesc(&od); if (od.Monitor == mon) { ad = a; mx = od.DesktopCoordinates.left; my = od.DesktopCoordinates.top; } } }
    ComPtr<ID3D11Device> dev; ComPtr<ID3D11DeviceContext> ctx; D3D_FEATURE_LEVEL fl;
    if (FAILED(D3D11CreateDevice(ad.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION, &dev, &fl, &ctx))) return 3;
    auto interop = winrt::get_activation_factory<wgc::GraphicsCaptureItem, IGraphicsCaptureItemInterop>();
    wgc::GraphicsCaptureItem item{nullptr};
    if (FAILED(interop->CreateForMonitor(mon, winrt::guid_of<wgc::GraphicsCaptureItem>(), winrt::put_abi(item)))) return 3;
    ComPtr<IDXGIDevice> dxgiDev; dev.As(&dxgiDev);
    winrt::com_ptr<::IInspectable> insp; winrt::check_hresult(CreateDirect3D11DeviceFromDXGIDevice(dxgiDev.Get(), insp.put()));
    auto pool = wgc::Direct3D11CaptureFramePool::CreateFreeThreaded(insp.as<d3dwrt::IDirect3DDevice>(), winrt::Windows::Graphics::DirectX::DirectXPixelFormat::B8G8R8A8UIntNormalized, 3, item.Size());
    D3D11_TEXTURE2D_DESC sd{}; sd.Width = 1; sd.Height = 1; sd.MipLevels = 1; sd.ArraySize = 1; sd.Format = DXGI_FORMAT_B8G8R8A8_UNORM; sd.SampleDesc.Count = 1; sd.Usage = D3D11_USAGE_STAGING; sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ComPtr<ID3D11Texture2D> stage; dev->CreateTexture2D(&sd, nullptr, &stage);
    std::vector<VF> vf; std::mutex vmu;
    const int px = 250 - mx, py = 250 - my;   // centre of the flash window, in monitor coordinates
    pool.FrameArrived([&](wgc::Direct3D11CaptureFramePool const& p, winrt::Windows::Foundation::IInspectable const&) {
        auto f = p.TryGetNextFrame(); if (!f) return;
        LONGLONG arrive = Qpc100(); LONGLONG ts = f.SystemRelativeTime().count();
        auto acc = f.Surface().as<::Windows::Graphics::DirectX::Direct3D11::IDirect3DDxgiInterfaceAccess>();
        ComPtr<ID3D11Texture2D> src; if (FAILED(acc->GetInterface(IID_PPV_ARGS(src.GetAddressOf())))) return;
        D3D11_BOX box{UINT(px), UINT(py), 0, UINT(px + 1), UINT(py + 1), 1};
        std::lock_guard<std::mutex> l(vmu);
        ctx->CopySubresourceRegion(stage.Get(), 0, 0, 0, 0, src.Get(), 0, &box);
        D3D11_MAPPED_SUBRESOURCE m; if (FAILED(ctx->Map(stage.Get(), 0, D3D11_MAP_READ, 0, &m))) return;
        auto b = reinterpret_cast<unsigned char*>(m.pData); float lum = 0.114f * b[0] + 0.587f * b[1] + 0.299f * b[2]; ctx->Unmap(stage.Get(), 0);
        vf.push_back({ts, arrive, lum});
    });
    std::thread flash(FlashThread); Sleep(500);
    auto session = pool.CreateCaptureSession(item); try { session.IsBorderRequired(false); } catch (...) {} session.StartCapture();
    StartStream(lb); tone.Start();
    Sleep(1500);
    printf("playing %d quiet beeps (about 100 ms each) with a screen flash...\n", pulses);
    std::vector<LONGLONG> trig;
    for (int i = 0; i < pulses; ++i) {
        Sleep(900 + (i * 37) % 200);          // not locked to a 1 s grid, so no phase alignment with vsync
        LONGLONG t = Qpc100(); trig.push_back(t);
        tone.burstLeft = tone.rate / 10;      // 100 ms
        g_flashOn = true;
        Sleep(150); g_flashOn = false;
    }
    Sleep(800);
    tone.Stop(); StopStream(lb); session.Close(); pool.Close(); g_flashStop = true; flash.join();

    // Is SystemRelativeTime on the same timeline as QPC? (arrival minus timestamp should be a small constant)
    std::vector<double> lag; { std::lock_guard<std::mutex> l(vmu); for (auto& v : vf) lag.push_back(Ms(v.arrive - v.ts)); }
    printf("\nvideo frames recorded %zu; timebase check, arrival QPC minus frame SystemRelativeTime: p50 %.2f ms, p95 %.2f ms, spread (max-min) %.2f ms\n",
           vf.size(), Pct(lag, 0.5), Pct(lag, 0.95), lag.empty() ? 0.0 : (*std::max_element(lag.begin(), lag.end()) - *std::min_element(lag.begin(), lag.end())));
    Analyse(lb);

    std::vector<double> dA, dV, off;
    printf("\n pulse | video onset (ms after trigger) | audio onset (ms after trigger) | audio minus video (ms)\n");
    for (size_t i = 0; i < trig.size(); ++i) {
        LONGLONG t = trig[i]; double vOn = -1, aOn = -1;
        for (auto& v : vf) if (v.ts > t && v.ts < t + 800000LL * 10 && v.lum > 128) { vOn = Ms(v.ts - t); break; }
        for (auto& p : lb.pk) {
            if (p.qpc + LONGLONG(p.frames) * 10000000LL / lb.rate < t) continue;
            const float* in = &lb.samples[p.off]; bool found = false;
            for (UINT32 k = 0; k < p.frames; ++k) { if (std::fabs(in[size_t(k) * lb.ch]) > 0.05f) { LONGLONG at = p.qpc + LONGLONG(k) * 10000000LL / lb.rate; if (at >= t) { aOn = Ms(at - t); found = true; break; } } }
            if (found) break;
            if (p.qpc > t + 8000000LL) break;
        }
        if (vOn >= 0 && aOn >= 0) { dV.push_back(vOn); dA.push_back(aOn); off.push_back(aOn - vOn); printf(" %5zu | %30.1f | %30.1f | %+.1f\n", i + 1, vOn, aOn, aOn - vOn); }
        else printf(" %5zu | %30s | %30s | (not detected)\n", i + 1, vOn >= 0 ? "ok" : "missed", aOn >= 0 ? "ok" : "missed");
    }
    if (!off.empty()) {
        double mean = std::accumulate(off.begin(), off.end(), 0.0) / off.size(), var = 0; for (double x : off) var += (x - mean) * (x - mean);
        printf("\nA/V offset in the recorded timestamps over %zu pulses: mean %+.1f ms, sd %.1f ms, min %+.1f, max %+.1f  (positive = sound lands later than picture)\n",
               off.size(), mean, std::sqrt(var / off.size()), *std::min_element(off.begin(), off.end()), *std::max_element(off.begin(), off.end()));
        printf("robust: median offset %+.1f ms; video onset p50 %.1f (min %.1f, max %.1f) ms, audio onset p50 %.1f (min %.1f, max %.1f) ms after the trigger call\n",
               Pct(off, 0.5), Pct(dV, 0.5), *std::min_element(dV.begin(), dV.end()), *std::max_element(dV.begin(), dV.end()), Pct(dA, 0.5), *std::min_element(dA.begin(), dA.end()), *std::max_element(dA.begin(), dA.end()));
        printf("video onset mean %.1f ms, audio onset mean %.1f ms after the trigger call\n", std::accumulate(dV.begin(), dV.end(), 0.0) / dV.size(), std::accumulate(dA.begin(), dA.end(), 0.0) / dA.size());
    }
    return off.empty() ? 5 : 0;
}

int main(int argc, char** argv) {
    SetProcessDPIAware();
    winrt::init_apartment(winrt::apartment_type::multi_threaded);
    LARGE_INTEGER f; QueryPerformanceFrequency(&f); g_freq = f.QuadPart;
    MFStartup(MF_VERSION);
    std::string cmd = argc > 1 ? argv[1] : "devices";
    int rc = 2;
    if (cmd == "devices") {
        ComPtr<IMMDeviceEnumerator> en; CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&en));
        for (EDataFlow fl : {eRender, eCapture}) {
            ComPtr<IMMDeviceCollection> col; en->EnumAudioEndpoints(fl, DEVICE_STATE_ACTIVE, &col); UINT n = 0; col->GetCount(&n);
            ComPtr<IMMDevice> def; en->GetDefaultAudioEndpoint(fl, eConsole, &def); LPWSTR defId = nullptr; if (def) def->GetId(&defId);
            printf("%s devices (%u):\n", fl == eRender ? "Playback" : "Recording", n);
            for (UINT i = 0; i < n; ++i) {
                ComPtr<IMMDevice> d; col->Item(i, &d); LPWSTR id = nullptr; d->GetId(&id);
                ComPtr<IAudioClient> ac; WAVEFORMATEX* wf = nullptr; std::string fmt = "?";
                if (SUCCEEDED(d->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, &ac)) && SUCCEEDED(ac->GetMixFormat(&wf))) { char b[96]; snprintf(b, sizeof b, "%lu Hz, %u ch, %u-bit%s", wf->nSamplesPerSec, wf->nChannels, wf->wBitsPerSample, IsFloatFmt(wf) ? " float" : ""); fmt = b; CoTaskMemFree(wf); }
                printf("  %s%s  [%s]\n", DeviceName(d.Get()).c_str(), (defId && id && wcscmp(id, defId) == 0) ? "  (default)" : "", fmt.c_str());
                CoTaskMemFree(id);
            }
            CoTaskMemFree(defId);
        }
        rc = 0;
    } else if (cmd == "capture" && argc > 3) {
        std::string o = argv[3]; rc = CaptureMode(atof(argv[2]), std::wstring(o.begin(), o.end()));
    } else if (cmd == "sync" && argc > 3) {
        std::string o = argv[3]; rc = SyncMode(atoi(argv[2]), std::wstring(o.begin(), o.end()));
    } else printf("usage: m3 devices | capture <sec> <outdir> | sync <pulses> <outdir>\n");
    MFShutdown();
    return rc;
}
