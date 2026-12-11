// Bizzux Screen Recorder: streaming mixer test and soak harness.
//   m3b test                              deterministic fake-clock tests of mixer.h (no devices)
//   m3b soak <seconds> <outdir> [--chaos N] [--keep]
//                                         live system-audio loopback + microphone through the streaming
//                                         mixer into AAC/MP4; --chaos N forces each device to close and
//                                         reopen every N seconds to exercise the recovery path
// Original code written for Bizzux from public Microsoft API documentation.

#include <windows.h>
#include <psapi.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mferror.h>
#include <wrl/client.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <map>
#include <mutex>
#include <numeric>
#include <random>
#include <string>
#include <thread>
#include <vector>

#include "mixer.h"

#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "psapi.lib")
#pragma comment(lib, "mfplat.lib")
#pragma comment(lib, "mf.lib")
#pragma comment(lib, "mfreadwrite.lib")
#pragma comment(lib, "mfuuid.lib")

using Microsoft::WRL::ComPtr;

static LONGLONG g_freq = 1;
static std::wstring g_deleteAfterShutdown;
static LONGLONG Qpc100() {
    LARGE_INTEGER c; QueryPerformanceCounter(&c);
    return (c.QuadPart / g_freq) * 10000000LL + (c.QuadPart % g_freq) * 10000000LL / g_freq;
}
static double Pct(std::vector<double> v, double p) {
    if (v.empty()) return 0; std::sort(v.begin(), v.end());
    return v[std::min(v.size() - 1, size_t(p * (v.size() - 1) + 0.5))];
}

// ===================================================================== deterministic tests
struct Scn {
    const char* name; int rate = 44100; int ch = 2; double seconds = 60; double ppm = 0; double jitterMs = 0;
    double gapA = -1, gapB = -1;                 // seconds: no packets delivered (idle device)
    double lateMs = 3;                           // how long after its timestamp a packet reaches the mixer
    double shiftAt = -1, shiftMs = 0;            // timestamp step (device discontinuity) at this time
    double startOffsetMs = 0;
    double maxErrMsAllowed = 0.2;                // pass criterion for click placement
    bool expectAllLate = false; double matchTolMs = 100;
};
struct Res {
    size_t expected = 0, found = 0; double maxErr = 0, meanErr = 0; int resyncs = 0, slips = 0; uint64_t late = 0, lateOfIn = 0; double silenceMs = 0, overlapMs = 0;
    uint64_t blocks = 0, blocksExpected = 0; double gapEnergy = 0; bool ok = false;
};

// Streaming click detector: reports the centroid (in output frames) of each impulse in the left channel.
struct ClickDet {
    std::vector<double> clicks; int64_t idx = 0; int64_t cooldown = 0; int collecting = 0; double sw = 0, siw = 0;
    void Feed(const int16_t* stereo, size_t frames) {
        for (size_t i = 0; i < frames; ++i, ++idx) {
            double v = std::abs(double(stereo[i * 2]));
            if (collecting) { sw += v; siw += v * double(idx); if (--collecting == 0) { clicks.push_back(siw / sw); cooldown = 2400; } continue; }
            if (cooldown > 0) { --cooldown; continue; }
            if (v > 4000) { collecting = 3; sw = v; siw = v * double(idx); }
        }
    }
};

static Res RunScenario(const Scn& sc) {
    const int64_t t0 = 500000000000LL;
    StreamingMixer mx(t0);
    int id = mx.AddSource(sc.rate, sc.ch);
    const int P = sc.rate / 100;
    std::mt19937 rng(12345); std::uniform_real_distribution<double> uj(-sc.jitterMs, sc.jitterMs);
    struct Pk { int64_t arrive; int64_t qpc; std::vector<float> d; };
    std::vector<double> expectedFrames;          // expected output index of each click
    std::vector<Pk> packets;
    const double clickEvery = 1.0;
    const int64_t total = int64_t(sc.seconds * 100);
    packets.reserve(size_t(std::min<int64_t>(total, 400000)));
    // Build lazily in chunks to keep memory small for long runs.
    int64_t nextPk = 0;
    auto build = [&](int64_t j, Pk& out) -> bool {
        double real = sc.startOffsetMs / 1000.0 + (double(j) * P / sc.rate) / (1.0 + sc.ppm * 1e-6);
        if (sc.gapA >= 0 && real >= sc.gapA && real <= sc.gapB) return false;
        double stamped = real + ((sc.shiftAt >= 0 && real >= sc.shiftAt) ? sc.shiftMs / 1000.0 : 0.0);
        out.qpc = t0 + int64_t(stamped * 1e7 + (sc.jitterMs > 0 ? uj(rng) * 1e4 : 0));
        out.arrive = t0 + int64_t(real * 1e7 + sc.lateMs * 1e4);
        out.d.assign(size_t(P) * sc.ch, 0.f);
        int64_t f0 = j * P, f1 = f0 + P;
        int64_t c = (f0 + sc.rate - 1) / sc.rate;               // first click frame index >= f0, at multiples of rate
        for (; c * sc.rate < f1; ++c) {
            if (c == 0) continue;
            int64_t fr = c * sc.rate; int off = int(fr - f0);
            for (int k = 0; k < sc.ch; ++k) out.d[size_t(off) * sc.ch + k] = 1.0f;
            double clickReal = stamped + (double(off) / sc.rate) / (1.0 + sc.ppm * 1e-6);
            expectedFrames.push_back(clickReal * StreamingMixer::kRate);
        }
        return true;
    };
    ClickDet det; std::vector<int16_t> out; Pk next; bool haveNext = false;
    int64_t endNow = t0 + int64_t((sc.seconds + 2.0) * 1e7);
    double gapEnergy = 0; int64_t outFrames = 0;
    for (int64_t now = t0; now <= endNow; now += 50000) {          // 5 ms steps
        for (;;) {
            while (!haveNext && nextPk < total) { haveNext = build(nextPk, next); ++nextPk; }   // skips idle-gap packets
            if (!haveNext || next.arrive > now) break;
            mx.Push(id, next.qpc, next.d.data(), uint32_t(P)); haveNext = false;
        }
        out.clear(); size_t n = mx.Pull(now, out);
        if (n) {
            det.Feed(out.data(), n * StreamingMixer::kBlock);
            if (sc.gapA >= 0) for (size_t i = 0; i < n * StreamingMixer::kBlock; ++i) {
                double tsec = double(outFrames + int64_t(i)) / StreamingMixer::kRate;
                if (tsec > sc.gapA + 0.2 && tsec < sc.gapB - 0.2) gapEnergy += std::abs(double(out[i * 2]));
            }
            outFrames += int64_t(n) * StreamingMixer::kBlock;
        }
    }
    Res r; auto st = mx.Stats(id);
    r.expected = expectedFrames.size(); r.resyncs = st.resyncs; r.slips = st.slips; r.late = st.lateFrames; r.lateOfIn = st.framesIn; r.silenceMs = st.silenceMs; r.overlapMs = st.overlapMs;
    r.blocks = mx.Blocks(); r.blocksExpected = uint64_t(std::floor(((sc.seconds + 2.0) - 0.25) * 100.0)); r.gapEnergy = gapEnergy;
    double sum = 0; size_t ei = 0;
    for (double c : det.clicks) {
        while (ei + 1 < expectedFrames.size() && std::abs(expectedFrames[ei + 1] - c) < std::abs(expectedFrames[ei] - c)) ++ei;
        if (ei >= expectedFrames.size()) break;
        double e = (c - expectedFrames[ei]) / StreamingMixer::kRate * 1000.0;
        if (std::abs(e) > sc.matchTolMs) continue;
        ++r.found; sum += std::abs(e); r.maxErr = std::max(r.maxErr, std::abs(e));
    }
    r.meanErr = r.found ? sum / r.found : 0;
    if (sc.expectAllLate) r.ok = r.found == 0 && r.late > 0;
    else r.ok = r.found == r.expected && r.maxErr <= sc.maxErrMsAllowed && (sc.gapA < 0 || r.gapEnergy == 0);
    return r;
}

static int TestMode() {
    std::vector<Scn> list;
    { Scn s{"1  exact timing, 44.1 kHz source"}; s.seconds = 60; s.maxErrMsAllowed = 0.1; list.push_back(s); }
    { Scn s{"2  exact timing, 48 kHz source"}; s.rate = 48000; s.seconds = 60; s.maxErrMsAllowed = 0.1; list.push_back(s); }
    { Scn s{"3  mono 16 kHz source"}; s.rate = 16000; s.ch = 1; s.seconds = 30; s.maxErrMsAllowed = 0.2; list.push_back(s); }
    { Scn s{"4  idle gap 20 s..28 s (loopback silence)"}; s.seconds = 60; s.gapA = 20; s.gapB = 28; s.maxErrMsAllowed = 0.1; list.push_back(s); }
    { Scn s{"5  +200 ppm fast device clock, 120 s"}; s.rate = 48000; s.seconds = 120; s.ppm = 200; s.maxErrMsAllowed = 2.5; list.push_back(s); }
    { Scn s{"6  -150 ppm slow device clock, 120 s"}; s.rate = 44100; s.seconds = 120; s.ppm = -150; s.maxErrMsAllowed = 2.5; list.push_back(s); }
    { Scn s{"7  timestamp jitter +/-3 ms, 60 s"}; s.seconds = 60; s.jitterMs = 3; s.maxErrMsAllowed = 4.5; list.push_back(s); }
    { Scn s{"8  timestamp jump -50 ms at 30 s (overlap)"}; s.seconds = 60; s.shiftAt = 30; s.shiftMs = -50; s.maxErrMsAllowed = 0.2; list.push_back(s); }
    { Scn s{"9  timestamp jump +80 ms at 30 s (gap)"}; s.seconds = 60; s.shiftAt = 30; s.shiftMs = 80; s.maxErrMsAllowed = 0.2; list.push_back(s); }
    { Scn s{"10 packets arrive 150 ms late (inside margin)"}; s.seconds = 30; s.lateMs = 150; s.maxErrMsAllowed = 0.1; list.push_back(s); }
    { Scn s{"11 packets arrive 400 ms late (outside margin)"}; s.seconds = 10; s.lateMs = 400; s.expectAllLate = true; list.push_back(s); }
    { Scn s{"13 timestamp jump -500 ms at 30 s (beyond margin)"}; s.seconds = 60; s.shiftAt = 30; s.shiftMs = -500; s.maxErrMsAllowed = 600; s.matchTolMs = 1000; list.push_back(s); }
    { Scn s{"14 idle gap, then device resumes 14 ms off"}; s.seconds = 60; s.gapA = 20; s.gapB = 28; s.shiftAt = 28; s.shiftMs = 14; s.maxErrMsAllowed = 0.2; list.push_back(s); }
    { Scn s{"15 timestamp step +16.7 ms at 30 s (under resync)"}; s.seconds = 60; s.shiftAt = 30; s.shiftMs = 16.7; s.maxErrMsAllowed = 1.5; list.push_back(s); }
    { Scn s{"16 timestamp step -12 ms at 30 s (under resync)"}; s.seconds = 60; s.shiftAt = 30; s.shiftMs = -12; s.maxErrMsAllowed = 1.5; list.push_back(s); }
    { Scn s{"17 timestamp step +6 ms at 30 s (needs 3 packets to detect)"}; s.seconds = 60; s.shiftAt = 30; s.shiftMs = 6; s.maxErrMsAllowed = 6.5; list.push_back(s); }
    { Scn s{"12 simulated 1 hour, +100 ppm, jitter +/-1 ms"}; s.rate = 48000; s.seconds = 3600; s.ppm = 100; s.jitterMs = 1; s.maxErrMsAllowed = 2.5; list.push_back(s); }
    int fails = 0;
    printf("%-48s %-5s %6s %9s %9s %7s %6s %9s %8s\n", "scenario", "pass", "clicks", "max err", "mean err", "resync", "slips", "late frms", "blocks");
    for (auto& sc : list) {
        auto t = std::chrono::steady_clock::now();
        Res r = RunScenario(sc);
        double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t).count();
        printf("%-48s %-5s %2zu/%-3zu %7.3f ms %7.3f ms %7d %6d %9llu %4llu/%-4llu (%.1fs)\n", sc.name, r.ok ? "PASS" : "FAIL", r.found, r.expected, r.maxErr, r.meanErr, r.resyncs, r.slips,
               (unsigned long long)r.late, (unsigned long long)r.blocks, (unsigned long long)r.blocksExpected, secs);
        if (sc.gapA >= 0) printf("    gap energy in the idle region: %.0f (must be 0)   silence inserted at resync: %.0f ms\n", r.gapEnergy, r.silenceMs);
        if (sc.shiftAt >= 0) printf("    resync silence %.0f ms, overlap dropped %.0f ms\n", r.silenceMs, r.overlapMs);
        if (!r.ok) ++fails;
    }
    printf("\n%d of %zu scenarios failed\n", fails, list.size());
    return fails ? 1 : 0;
}

// ===================================================================== live soak
struct AacWriter {
    ComPtr<IMFSinkWriter> sw; DWORD st = 0; std::vector<double> writeMs;
    bool Open(const std::wstring& path) {
        ComPtr<IMFAttributes> a; MFCreateAttributes(&a, 2); a->SetGUID(MF_TRANSCODE_CONTAINERTYPE, MFTranscodeContainerType_FMPEG4);
        if (FAILED(MFCreateSinkWriterFromURL(path.c_str(), nullptr, a.Get(), &sw))) return false;
        ComPtr<IMFMediaType> o; MFCreateMediaType(&o);
        o->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio); o->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_AAC);
        o->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16); o->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, 48000); o->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, 2);
        o->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, 16000); o->SetUINT32(MF_MT_AUDIO_BLOCK_ALIGNMENT, 1);
        o->SetUINT32(MF_MT_AAC_AUDIO_PROFILE_LEVEL_INDICATION, 0x29); o->SetUINT32(MF_MT_AAC_PAYLOAD_TYPE, 0);
        if (FAILED(sw->AddStream(o.Get(), &st))) return false;
        ComPtr<IMFMediaType> in; MFCreateMediaType(&in);
        in->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio); in->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_PCM);
        in->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16); in->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, 48000); in->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, 2);
        in->SetUINT32(MF_MT_AUDIO_BLOCK_ALIGNMENT, 4); in->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, 192000);
        if (FAILED(sw->SetInputMediaType(st, in.Get(), nullptr))) return false;
        return SUCCEEDED(sw->BeginWriting());
    }
    bool Write(const int16_t* pcm, size_t frames, uint64_t startFrame) {
        auto t = std::chrono::steady_clock::now();
        ComPtr<IMFMediaBuffer> b; if (FAILED(MFCreateMemoryBuffer(DWORD(frames * 4), &b))) return false;
        BYTE* d = nullptr; b->Lock(&d, nullptr, nullptr); memcpy(d, pcm, frames * 4); b->Unlock(); b->SetCurrentLength(DWORD(frames * 4));
        ComPtr<IMFSample> s; MFCreateSample(&s); s->AddBuffer(b.Get());
        s->SetSampleTime(LONGLONG(startFrame) * 10000000LL / 48000); s->SetSampleDuration(LONGLONG(frames) * 10000000LL / 48000);
        bool ok = SUCCEEDED(sw->WriteSample(st, s.Get()));
        writeMs.push_back(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t).count());
        return ok;
    }
    bool Finalize() { return SUCCEEDED(sw->Finalize()); }
};

static bool IsFloatFmt(const WAVEFORMATEX* w) {
    if (w->wBitsPerSample != 32) return false;
    if (w->wFormatTag == WAVE_FORMAT_IEEE_FLOAT) return true;
    if (w->wFormatTag == WAVE_FORMAT_EXTENSIBLE) return reinterpret_cast<const WAVEFORMATEXTENSIBLE*>(w)->SubFormat.Data1 == WAVE_FORMAT_IEEE_FLOAT;
    return false;
}

struct Live {
    std::string label; EDataFlow flow = eRender; bool loopback = false; int id = -1;
    std::atomic<bool> run{true}; std::thread th;
    std::atomic<int> opens{0}, openFails{0}, invalidated{0}; std::atomic<uint64_t> pkts{0};
    std::mutex lm; std::vector<std::string> events;
    void Event(const std::string& s) { std::lock_guard<std::mutex> l(lm); events.push_back(s); }
};

static bool g_trace = false, g_noMic = false;
static void LiveLoop(Live* L, StreamingMixer* mx, LONGLONG t0, int chaosSec) {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    bool first = true; std::vector<float> tmp; ULONGLONG lastPktTick = 0; int traceLeft = 0;
    while (L->run) {
        ComPtr<IMMDeviceEnumerator> en; CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&en));
        ComPtr<IMMDevice> dev; HRESULT hr = en->GetDefaultAudioEndpoint(L->flow, eConsole, &dev);
        if (FAILED(hr)) { L->openFails++; L->Event("no default device"); Sleep(500); continue; }
        LPWSTR idw = nullptr; dev->GetId(&idw); std::wstring devId = idw ? idw : L""; CoTaskMemFree(idw);
        ComPtr<IAudioClient> ac; hr = dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, &ac);
        WAVEFORMATEX* wf = nullptr; if (SUCCEEDED(hr)) hr = ac->GetMixFormat(&wf);
        if (FAILED(hr)) { L->openFails++; char b[64]; snprintf(b, sizeof b, "open failed 0x%08lx", hr); L->Event(b); Sleep(500); continue; }
        int rate = int(wf->nSamplesPerSec), ch = int(wf->nChannels); bool isFloat = IsFloatFmt(wf); int bits = wf->wBitsPerSample;
        hr = ac->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_EVENTCALLBACK | (L->loopback ? AUDCLNT_STREAMFLAGS_LOOPBACK : 0), 0, 0, wf, nullptr);
        CoTaskMemFree(wf);
        HANDLE evt = CreateEventW(nullptr, FALSE, FALSE, nullptr); ComPtr<IAudioCaptureClient> cc;
        if (SUCCEEDED(hr)) { ac->SetEventHandle(evt); hr = ac->GetService(IID_PPV_ARGS(&cc)); }
        if (FAILED(hr) || (!isFloat && bits != 16)) { L->openFails++; char b[64]; snprintf(b, sizeof b, "init failed 0x%08lx", hr); L->Event(b); CloseHandle(evt); Sleep(500); continue; }
        mx->Reconfigure(L->id, rate, ch);
        ac->Start(); L->opens++;
        { char b[96]; snprintf(b, sizeof b, "%s %d Hz %d ch", first ? "started" : "reopened", rate, ch); L->Event(b); }
        first = false;
        ULONGLONG lastPoll = GetTickCount64(), openedAt = lastPoll; bool reopen = false;
        while (L->run && !reopen) {
            DWORD w = WaitForSingleObject(evt, 200);
            if (w == WAIT_OBJECT_0) {
                UINT32 n = 0;
                for (;;) {
                    hr = cc->GetNextPacketSize(&n);
                    if (FAILED(hr)) { L->invalidated++; L->Event("GetNextPacketSize failed (device invalidated?)"); reopen = true; break; }
                    if (!n) break;
                    BYTE* d = nullptr; UINT32 got = 0; DWORD fl = 0; UINT64 dp = 0, qp = 0;
                    hr = cc->GetBuffer(&d, &got, &fl, &dp, &qp);
                    if (FAILED(hr)) { L->invalidated++; L->Event("GetBuffer failed"); reopen = true; break; }
                    size_t cnt = size_t(got) * ch; tmp.resize(cnt);
                    if (fl & AUDCLNT_BUFFERFLAGS_SILENT) std::fill(tmp.begin(), tmp.end(), 0.f);
                    else if (isFloat) memcpy(tmp.data(), d, cnt * 4);
                    else { auto q = reinterpret_cast<int16_t*>(d); for (size_t i = 0; i < cnt; ++i) tmp[i] = q[i] / 32768.0f; }
                    if (g_trace && L->loopback) {
                        ULONGLONG tk = GetTickCount64(); if (tk - lastPktTick > 800) traceLeft = 4;
                        if (traceLeft > 0) {
                            LARGE_INTEGER q, f; QueryPerformanceCounter(&q); QueryPerformanceFrequency(&f); double nowQ = double(q.QuadPart) * 1e7 / double(f.QuadPart);
                            auto before = mx->Stats(L->id);
                            mx->Push(L->id, LONGLONG(qp), tmp.data(), got);
                            auto after = mx->Stats(L->id);
                            printf("[trace] +%.0f ms gap, packet %d: frames %u, flags 0x%lx, qpc age %.1f ms, late +%llu, resyncs +%d\n", double(tk - lastPktTick), 5 - traceLeft, got, fl, (nowQ - double(qp)) / 1e4,
                                   (unsigned long long)(after.lateFrames - before.lateFrames), after.resyncs - before.resyncs); fflush(stdout); --traceLeft;
                        } else mx->Push(L->id, LONGLONG(qp), tmp.data(), got);
                        lastPktTick = tk; L->pkts++; cc->ReleaseBuffer(got); continue;
                    }
                    mx->Push(L->id, LONGLONG(qp), tmp.data(), got); L->pkts++;
                    cc->ReleaseBuffer(got);
                }
            }
            ULONGLONG now = GetTickCount64();
            if (now - lastPoll > 1000) {
                lastPoll = now;
                ComPtr<IMMDevice> cur; if (SUCCEEDED(en->GetDefaultAudioEndpoint(L->flow, eConsole, &cur))) {
                    LPWSTR cid = nullptr; cur->GetId(&cid); if (cid && devId != cid) { L->Event("default device changed"); reopen = true; } CoTaskMemFree(cid);
                } else { L->Event("default device vanished"); reopen = true; }
            }
            if (chaosSec > 0 && now - openedAt > ULONGLONG(chaosSec) * 1000) { L->Event("forced reopen (chaos)"); reopen = true; }
        }
        ac->Stop(); CloseHandle(evt);
    }
    (void)t0;
}

static void MemInfo(double& privMb, double& wsMb) {
    PROCESS_MEMORY_COUNTERS_EX pm{}; pm.cb = sizeof pm; GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pm), sizeof pm);
    privMb = double(pm.PrivateUsage) / 1048576.0; wsMb = double(pm.WorkingSetSize) / 1048576.0;
}
static double CpuMs() {
    FILETIME c, e, k, u; GetProcessTimes(GetCurrentProcess(), &c, &e, &k, &u);
    auto f = [](FILETIME a) { return double((ULONGLONG(a.dwHighDateTime) << 32) | a.dwLowDateTime) / 1e4; };
    return f(k) + f(u);
}

// Alternates between "no render stream" (loopback goes idle) and a silent render stream (loopback becomes active),
// and records what the mixer did to the loopback source around each transition. Plays digital silence only.
struct PulseRec { int n; double activeAt; int dResync, dSlip, dShift; double dSilenceMs, maxEmaMs; };
static void PulseLoop(std::atomic<bool>* run, StreamingMixer* mx, int loopId, int idleSec, int activeSec, std::vector<PulseRec>* recs, std::chrono::steady_clock::time_point wall0) {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    int n = 0;
    auto sleepFor = [&](int sec) { for (int i = 0; i < sec * 10 && *run; ++i) Sleep(100); };
    while (*run) {
        sleepFor(idleSec); if (!*run) break;
        ComPtr<IMMDeviceEnumerator> en; ComPtr<IMMDevice> dev; ComPtr<IAudioClient> ac; ComPtr<IAudioRenderClient> rc; WAVEFORMATEX* wf = nullptr;
        if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&en)))) continue;
        if (FAILED(en->GetDefaultAudioEndpoint(eRender, eConsole, &dev))) continue;
        if (FAILED(dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, &ac)) || FAILED(ac->GetMixFormat(&wf))) continue;
        HRESULT hr = ac->Initialize(AUDCLNT_SHAREMODE_SHARED, 0, 10000000, 0, wf, nullptr); CoTaskMemFree(wf);
        if (FAILED(hr) || FAILED(ac->GetService(IID_PPV_ARGS(&rc)))) continue;
        UINT32 bufFrames = 0; ac->GetBufferSize(&bufFrames);
        auto before = mx->Stats(loopId); double at = std::chrono::duration<double>(std::chrono::steady_clock::now() - wall0).count();
        ac->Start(); ++n;
        for (int i = 0; i < activeSec * 100 && *run; ++i) {
            UINT32 pad = 0; ac->GetCurrentPadding(&pad);
            if (bufFrames > pad) { UINT32 k = bufFrames - pad; BYTE* d = nullptr; if (SUCCEEDED(rc->GetBuffer(k, &d))) rc->ReleaseBuffer(k, AUDCLNT_BUFFERFLAGS_SILENT); }
            Sleep(10);
        }
        auto after = mx->Stats(loopId);
        recs->push_back({n, at, after.resyncs - before.resyncs, after.slips - before.slips, after.shifts - before.shifts, after.silenceMs - before.silenceMs, after.maxAbsEma * 1000.0 / 48000.0});
        ac->Stop();
    }
}

static int SoakMode(double seconds, const std::wstring& outDir, int chaosSec, bool keep, int pulseIdle, int pulseActive) {
    LONGLONG t0 = Qpc100();
    StreamingMixer mx(t0);
    Live lb, mic; lb.label = "loopback"; lb.flow = eRender; lb.loopback = true; mic.label = "microphone"; mic.flow = eCapture; mic.loopback = false;
    lb.id = mx.AddSource(48000, 2); mic.id = mx.AddSource(48000, 2);
    AacWriter aac; std::wstring path = outDir + L"\\m3b_soak.mp4";
    if (!aac.Open(path)) { printf("AAC writer open failed\n"); return 3; }
    std::atomic<bool> stop{false}; uint64_t written = 0; std::vector<double> pullLag;
    std::thread pull([&] {
        std::vector<int16_t> out;
        while (!stop) {
            out.clear(); size_t n = mx.Pull(Qpc100(), out);
            if (n) { aac.Write(out.data(), n * StreamingMixer::kBlock, written); written += n * StreamingMixer::kBlock; }
            Sleep(5);
        }
    });
    lb.th = std::thread(LiveLoop, &lb, &mx, t0, chaosSec); if (!g_noMic) mic.th = std::thread(LiveLoop, &mic, &mx, t0, chaosSec);
    std::atomic<bool> pulseRun{true}; std::vector<PulseRec> pulses; std::thread pulseTh; auto pulseWall0 = std::chrono::steady_clock::now();
    if (pulseIdle > 0) { pulseTh = std::thread(PulseLoop, &pulseRun, &mx, lb.id, pulseIdle, pulseActive, &pulses, pulseWall0); printf("pulse mode: %d s with no output stream, then %d s with a silent one, repeating (nothing audible)\n", pulseIdle, pulseActive); }
    printf("soak %.0f s%s; microphone and system audio are being recorded to a local file%s\n", seconds, chaosSec ? " with forced device reopen" : "", keep ? "" : " that will be deleted afterwards");
    double cpu0 = CpuMs(); auto wall0 = std::chrono::steady_clock::now();
    double priv0 = 0, ws0 = 0; bool baseTaken = false; double privMax = 0;
    int lastReport = 0;
    while (true) {
        Sleep(1000);
        double el = std::chrono::duration<double>(std::chrono::steady_clock::now() - wall0).count();
        double pr, ws; MemInfo(pr, ws); privMax = std::max(privMax, pr);
        if (!baseTaken && el >= 10) { priv0 = pr; ws0 = ws; baseTaken = true; }
        int rep = int(el / 60);
        int step = seconds <= 180 ? 30 : 60; rep = int(el / step);
        if (rep > lastReport) {
            lastReport = rep;
            auto a = mx.Stats(lb.id), b = mx.Stats(mic.id);
            printf("[%4.0fs] blocks %llu | loop: pk %llu resync %d slip %d late %llu | mic: pk %llu resync %d slip %d late %llu | reopens %d/%d | private %.1f MB\n", el, (unsigned long long)mx.Blocks(),
                   (unsigned long long)a.packets, a.resyncs, a.slips, (unsigned long long)a.lateFrames, (unsigned long long)b.packets, b.resyncs, b.slips, (unsigned long long)b.lateFrames, lb.opens.load() - 1, mic.opens.load() - 1, pr);
        }
        if (el >= seconds) break;
    }
    double el = std::chrono::duration<double>(std::chrono::steady_clock::now() - wall0).count();
    double cpu1 = CpuMs();
    pulseRun = false; if (pulseTh.joinable()) pulseTh.join();
    lb.run = false; mic.run = false; lb.th.join(); if (mic.th.joinable()) mic.th.join();
    Sleep(200); stop = true; pull.join();
    { std::vector<int16_t> out; size_t n = mx.Pull(Qpc100() + 10000000LL, out); if (n) { aac.Write(out.data(), n * StreamingMixer::kBlock, written); written += n * StreamingMixer::kBlock; } }
    bool fin = aac.Finalize();
    double pr1, ws1; MemInfo(pr1, ws1);
    auto lag = mx.TakeLagSamples();
    printf("\n=== soak summary (%.1f s wall) ===\n", el);
    printf("blocks emitted %llu = %.2f s of audio; written to file %.2f s; wall elapsed %.2f s\n", (unsigned long long)mx.Blocks(), double(mx.Blocks()) * 0.01, double(written) / 48000.0, el);
    for (Live* L : {&lb, &mic}) {
        auto s = mx.Stats(L->id);
        printf("%-10s packets %llu, frames in %llu, resyncs %d (silence %.0f ms, overlap %.0f ms), slips %d, late frames %llu, reconfigs %d, device opens %d, open failures %d, invalidations %d\n",
               L->label.c_str(), (unsigned long long)s.packets, (unsigned long long)s.framesIn, s.resyncs, s.silenceMs, s.overlapMs, s.slips, (unsigned long long)s.lateFrames, s.reconfigs, L->opens.load(), L->openFails.load(), L->invalidated.load());
        if (s.slips) printf("    slips happened between packet #%llu and #%llu of %llu; largest smoothed timing error %.2f ms\n", (unsigned long long)s.firstSlipPkt, (unsigned long long)s.lastSlipPkt, (unsigned long long)s.packets, s.maxAbsEma * 1000.0 / 48000.0);
        std::lock_guard<std::mutex> l(L->lm); for (size_t i = 0; i < L->events.size() && i < 12; ++i) printf("    event: %s\n", L->events[i].c_str());
        if (L->events.size() > 12) printf("    ... %zu events total\n", L->events.size());
    }
    if (!pulses.empty()) {
        int tr = 0, tsl = 0, tsh = 0; double tsil = 0;
        printf("loopback idle-to-active transitions: %zu\n  #   at(s)  resyncs  slips  shifts  silence(ms)  largest smoothed error so far (ms)\n", pulses.size());
        for (auto& r : pulses) { printf(" %3d %7.0f %8d %6d %7d %12.0f %12.2f\n", r.n, r.activeAt, r.dResync, r.dSlip, r.dShift, r.dSilenceMs, r.maxEmaMs); tr += r.dResync; tsl += r.dSlip; tsh += r.dShift; tsil += r.dSilenceMs; }
        printf("  total during active phases: resyncs %d, slips %d, shifts %d, silence inserted %.0f ms\n", tr, tsl, tsh, tsil);
    }
    printf("pull lag (time a block was emitted after it was due), ms: p50 %.1f p99 %.1f max %.1f over %zu pulls\n", Pct(lag, 0.5), Pct(lag, 0.99), Pct(lag, 1.0), lag.size());
    printf("AAC WriteSample ms: p50 %.2f p99 %.2f max %.2f\n", Pct(aac.writeMs, 0.5), Pct(aac.writeMs, 0.99), Pct(aac.writeMs, 1.0));
    printf("process CPU %.1f%% of one core; private memory at 10 s %.1f MB, at end %.1f MB, peak %.1f MB (growth %.1f MB)\n", 100.0 * (cpu1 - cpu0) / (el * 1000.0), priv0, pr1, privMax, pr1 - priv0);
    printf("output peak level %.3f\n", mx.Peak());
    (void)ws0; (void)ws1;
    // read-back
    ComPtr<IMFSourceReader> sr; int samples = 0; double dur = 0;
    if (fin && SUCCEEDED(MFCreateSourceReaderFromURL(path.c_str(), nullptr, &sr))) {
        for (;;) { DWORD fl = 0; LONGLONG ts = 0; ComPtr<IMFSample> s; HRESULT hr = sr->ReadSample(MF_SOURCE_READER_FIRST_AUDIO_STREAM, 0, nullptr, &fl, &ts, &s);
            if (FAILED(hr) || (fl & (MF_SOURCE_READERF_ENDOFSTREAM | MF_SOURCE_READERF_ERROR))) break; if (s) { ++samples; LONGLONG d = 0; s->GetSampleDuration(&d); dur = double(ts + d) / 1e7; } }
    }
    std::ifstream f(path, std::ios::binary | std::ios::ate); double sz = double(f.tellg());
    printf("file: %.2f MB, read-back %s, %d samples, %.2f s (mixer %.2f s)\n", sz / 1e6, samples > 0 ? "OK" : "FAILED", samples, dur, double(written) / 48000.0);
    sr.Reset(); aac.sw.Reset();   // release the read-back reader AND the sink writer (it keeps the file open after Finalize), otherwise the delete below fails
    if (!keep) g_deleteAfterShutdown = path;   // Media Foundation keeps the file open until MFShutdown, so main() deletes it
    return 0;
}

int main(int argc, char** argv) {
    LARGE_INTEGER f; QueryPerformanceFrequency(&f); g_freq = f.QuadPart;
    std::string cmd = argc > 1 ? argv[1] : "test";
    if (cmd == "test") return TestMode();
    CoInitializeEx(nullptr, COINIT_MULTITHREADED); MFStartup(MF_VERSION);
    if (cmd == "soak" && argc > 3) {
        int chaos = 0, pIdle = 0, pAct = 0; bool keep = false;
        for (int i = 4; i < argc; ++i) { if (std::string(argv[i]) == "--chaos" && i + 1 < argc) chaos = atoi(argv[++i]); else if (std::string(argv[i]) == "--keep") keep = true; else if (std::string(argv[i]) == "--trace") g_trace = true; else if (std::string(argv[i]) == "--nomic") g_noMic = true; else if (std::string(argv[i]) == "--pulse" && i + 2 < argc) { pIdle = atoi(argv[++i]); pAct = atoi(argv[++i]); } }
        std::string o = argv[3]; int rc = SoakMode(atof(argv[2]), std::wstring(o.begin(), o.end()), chaos, keep, pIdle, pAct); MFShutdown();
        if (!g_deleteAfterShutdown.empty()) {
            bool gone = false; DWORD err = 0;
            for (int i = 0; i < 10 && !gone; ++i) { gone = DeleteFileW(g_deleteAfterShutdown.c_str()) != 0; if (!gone) { err = GetLastError(); Sleep(200); } }
            if (gone) printf("temporary recording deleted\n"); else printf("WARNING: could not delete %ls (error %lu)\n", g_deleteAfterShutdown.c_str(), err);
        }
        return rc;
    }
    printf("usage: m3b test | soak <seconds> <outdir> [--chaos N] [--keep]\n");
    return 2;
}
