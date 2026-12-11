// Bizzux Screen Recorder, Milestone 2 encode spike.
// 1) Probes Media Foundation video encoders (hardware and software) for H.264 / HEVC / AV1.
// 2) Encodes synthetic 1080p frames through the MF Sink Writer into a fragmented MP4,
//    once with hardware transforms allowed and once software only.
// 3) Verifies the output with a Source Reader, and checks that a truncated copy of the file
//    (simulating a crash mid-recording) is still playable.
// Usage: m2_encode [probe | run <h264|hevc> <hw|sw> [seconds=10] [fps=60] [mbps=8] [out.mp4]]
// Original code written for Bizzux from public Microsoft API documentation.

#include <windows.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mferror.h>
#include <codecapi.h>
#include <wrl/client.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

#pragma comment(lib, "mfplat.lib")
#pragma comment(lib, "mf.lib")
#pragma comment(lib, "mfreadwrite.lib")
#pragma comment(lib, "mfuuid.lib")
#pragma comment(lib, "ole32.lib")

using Microsoft::WRL::ComPtr;

static double NowMs() {
    using namespace std::chrono;
    return duration<double, std::milli>(steady_clock::now().time_since_epoch()).count();
}
static double Pct(std::vector<double> v, double p) {
    if (v.empty()) return 0;
    std::sort(v.begin(), v.end());
    return v[std::min(v.size() - 1, size_t(p * (v.size() - 1) + 0.5))];
}
#define CHK(x) do { HRESULT _h = (x); if (FAILED(_h)) { printf("FAILED 0x%08lx at line %d: %s\n", _h, __LINE__, #x); return false; } } while (0)

static std::wstring ActivateName(IMFActivate* a) {
    WCHAR* s = nullptr; UINT32 n = 0;
    std::wstring r = L"(unnamed)";
    if (SUCCEEDED(a->GetAllocatedString(MFT_FRIENDLY_NAME_Attribute, &s, &n))) { r = s; CoTaskMemFree(s); }
    return r;
}

static void ProbeOne(const char* label, GUID subtype) {
    struct Cfg { const char* name; UINT32 flags; } cfgs[] = {
        {"hardware", MFT_ENUM_FLAG_HARDWARE | MFT_ENUM_FLAG_SORTANDFILTER},
        {"software", MFT_ENUM_FLAG_SYNCMFT | MFT_ENUM_FLAG_SORTANDFILTER},
    };
    for (auto& c : cfgs) {
        MFT_REGISTER_TYPE_INFO out{MFMediaType_Video, subtype};
        IMFActivate** acts = nullptr; UINT32 n = 0;
        HRESULT hr = MFTEnumEx(MFT_CATEGORY_VIDEO_ENCODER, c.flags, nullptr, &out, &acts, &n);
        printf("  %-5s %-8s : ", label, c.name);
        if (FAILED(hr) || n == 0) { printf("none\n"); if (acts) CoTaskMemFree(acts); continue; }
        for (UINT32 i = 0; i < n; ++i) {
            UINT32 vid = 0; acts[i]->GetUINT32(MFT_ENUM_HARDWARE_VENDOR_ID_Attribute, &vid);
            printf("%s%ls", i ? "; " : "", ActivateName(acts[i]).c_str());
            acts[i]->Release();
        }
        printf("\n");
        CoTaskMemFree(acts);
    }
}

static void Probe() {
    printf("Media Foundation video encoders:\n");
    ProbeOne("H.264", MFVideoFormat_H264);
    ProbeOne("HEVC", MFVideoFormat_HEVC);
#ifdef MFVideoFormat_AV1
    ProbeOne("AV1", MFVideoFormat_AV1);
#else
    static const GUID av1 = {0x31305641, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71}};  // 'AV01'
    ProbeOne("AV1", av1);
#endif
}

static bool WriteFile_(const std::wstring& path, bool hw, GUID codec, int w, int h, int fps, int mbps,
                       double seconds, bool verbose, std::string& encoderName,
                       std::vector<double>& perFrameMs, double& wallMs, double& finalizeMs) {
    ComPtr<IMFAttributes> attr;
    CHK(MFCreateAttributes(&attr, 6));
    CHK(attr->SetUINT32(MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, hw ? TRUE : FALSE));
    CHK(attr->SetUINT32(MF_SINK_WRITER_DISABLE_THROTTLING, TRUE));
    { char* e = getenv("M2_CONTAINER"); bool plain = e && std::string(e) == "mp4";
      CHK(attr->SetGUID(MF_TRANSCODE_CONTAINERTYPE, plain ? MFTranscodeContainerType_MPEG4 : MFTranscodeContainerType_FMPEG4)); }
    if (hw) attr->SetUINT32(MF_LOW_LATENCY, TRUE);
    ComPtr<IMFSinkWriter> sw;
    CHK(MFCreateSinkWriterFromURL(path.c_str(), nullptr, attr.Get(), &sw));

    ComPtr<IMFMediaType> outT;
    CHK(MFCreateMediaType(&outT));
    CHK(outT->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video));
    CHK(outT->SetGUID(MF_MT_SUBTYPE, codec));
    CHK(outT->SetUINT32(MF_MT_AVG_BITRATE, UINT32(mbps) * 1000000u));
    CHK(outT->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive));
    CHK(MFSetAttributeSize(outT.Get(), MF_MT_FRAME_SIZE, w, h));
    CHK(MFSetAttributeRatio(outT.Get(), MF_MT_FRAME_RATE, fps, 1));
    CHK(MFSetAttributeRatio(outT.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1));
    if (codec == MFVideoFormat_H264) outT->SetUINT32(MF_MT_MPEG2_PROFILE, eAVEncH264VProfile_High);
    else if (codec == MFVideoFormat_HEVC) outT->SetUINT32(MF_MT_MPEG2_PROFILE, eAVEncH265VProfile_Main_420_8);
    DWORD stream = 0;
    CHK(sw->AddStream(outT.Get(), &stream));

    ComPtr<IMFMediaType> inT;
    CHK(MFCreateMediaType(&inT));
    CHK(inT->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video));
    CHK(inT->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_RGB32));
    CHK(inT->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive));
    CHK(MFSetAttributeSize(inT.Get(), MF_MT_FRAME_SIZE, w, h));
    CHK(MFSetAttributeRatio(inT.Get(), MF_MT_FRAME_RATE, fps, 1));
    CHK(MFSetAttributeRatio(inT.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1));
    CHK(inT->SetUINT32(MF_MT_DEFAULT_STRIDE, UINT32(w * 4)));   // positive = top-down
    CHK(sw->SetInputMediaType(stream, inT.Get(), nullptr));
    CHK(sw->BeginWriting());

    encoderName = "(unknown)";
    ComPtr<IMFSinkWriterEx> swx;
    sw.As(&swx);
    auto lookupEncoder = [&]() {
        if (!swx) return;
        for (DWORD i = 0;; ++i) {
            GUID cat; ComPtr<IMFTransform> t;
            if (FAILED(swx->GetTransformForStream(stream, i, &cat, &t))) break;
            if (!t) continue;
            ComPtr<IMFAttributes> ta;
            if (FAILED(t->GetAttributes(&ta)) || !ta) { printf("  transform %lu: no attributes\n", i); continue; }
            UINT32 len = 0; WCHAR* nm = nullptr;
            if (SUCCEEDED(ta->GetAllocatedString(MFT_FRIENDLY_NAME_Attribute, &nm, &len))) {
                char buf[256]; WideCharToMultiByte(CP_UTF8, 0, nm, -1, buf, 256, nullptr, nullptr);
                printf("  transform %lu: %s\n", i, buf);
                if (encoderName == "(unknown)" || cat == MFT_CATEGORY_VIDEO_ENCODER) encoderName = buf;
                CoTaskMemFree(nm);
            }
        }
    };

    const int frames = int(seconds * fps);
    const UINT32 frameBytes = UINT32(w) * h * 4;
    std::vector<unsigned char> pix(frameBytes);
    const LONGLONG dur = 10000000LL / fps;
    double t0 = NowMs();
    for (int i = 0; i < frames; ++i) {
        // Moving gradient plus bars and noise lines, so the encoder has real work to do.
        for (int y = 0; y < h; ++y) {
            unsigned char* row = &pix[size_t(y) * w * 4];
            for (int x = 0; x < w; ++x) {
                unsigned v = unsigned(x + i * 5) ^ unsigned(y * 2 + i);
                row[x * 4 + 0] = unsigned char(v);
                row[x * 4 + 1] = unsigned char(x * 255 / w);
                row[x * 4 + 2] = unsigned char((y + i * 3) & 255);
                row[x * 4 + 3] = 255;
            }
        }
        int bx = (i * 12) % (w - 300);
        for (int y = 200; y < 500; ++y) memset(&pix[(size_t(y) * w + bx) * 4], (i & 1) ? 255 : 16, 300 * 4);

        double a = NowMs();
        ComPtr<IMFMediaBuffer> buf; ComPtr<IMFSample> smp;
        CHK(MFCreateMemoryBuffer(frameBytes, &buf));
        BYTE* dst = nullptr;
        CHK(buf->Lock(&dst, nullptr, nullptr));
        memcpy(dst, pix.data(), frameBytes);
        buf->Unlock();
        CHK(buf->SetCurrentLength(frameBytes));
        CHK(MFCreateSample(&smp));
        CHK(smp->AddBuffer(buf.Get()));
        CHK(smp->SetSampleTime(LONGLONG(i) * dur));
        CHK(smp->SetSampleDuration(dur));
        CHK(sw->WriteSample(stream, smp.Get()));
        perFrameMs.push_back(NowMs() - a);
        if (i == 2) lookupEncoder();
    }
    double t1 = NowMs();
    CHK(sw->Finalize());
    double t2 = NowMs();
    wallMs = t1 - t0; finalizeMs = t2 - t1;
    (void)verbose;
    return true;
}

// Reads every video sample. Returns frame count and last timestamp in ms.
static bool CountFrames(const std::wstring& path, int& frames, double& lastMs, std::string& codec) {
    ComPtr<IMFSourceReader> sr;
    ComPtr<IMFAttributes> a; MFCreateAttributes(&a, 1);
    HRESULT hr = MFCreateSourceReaderFromURL(path.c_str(), a.Get(), &sr);
    if (FAILED(hr)) { frames = 0; lastMs = 0; codec = "unreadable"; return false; }
    ComPtr<IMFMediaType> nt;
    if (SUCCEEDED(sr->GetNativeMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0, &nt))) {
        GUID st; nt->GetGUID(MF_MT_SUBTYPE, &st);
        codec = (st == MFVideoFormat_H264) ? "H264" : (st == MFVideoFormat_HEVC) ? "HEVC" : "other";
    }
    frames = 0; lastMs = 0;
    for (;;) {
        DWORD flags = 0; LONGLONG ts = 0; ComPtr<IMFSample> s;
        hr = sr->ReadSample(MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0, nullptr, &flags, &ts, &s);
        if (FAILED(hr) || (flags & (MF_SOURCE_READERF_ENDOFSTREAM | MF_SOURCE_READERF_ERROR))) break;
        if (s) { ++frames; lastMs = double(ts) / 10000.0; }
    }
    return frames > 0;
}

static bool Truncate(const std::wstring& src, const std::wstring& dst, double frac) {
    std::ifstream in(src, std::ios::binary); if (!in) return false;
    in.seekg(0, std::ios::end); auto sz = size_t(in.tellg()); in.seekg(0);
    std::vector<char> b(size_t(double(sz) * frac)); in.read(b.data(), std::streamsize(b.size()));
    std::ofstream o(dst, std::ios::binary); o.write(b.data(), std::streamsize(b.size()));
    return true;
}

int main(int argc, char** argv) {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (FAILED(MFStartup(MF_VERSION))) { printf("MFStartup failed\n"); return 1; }
    std::string cmd = argc > 1 ? argv[1] : "probe";
    if (cmd == "probe") { Probe(); MFShutdown(); return 0; }
    if (cmd != "run" || argc < 4) { printf("usage: m2_encode probe | run <h264|hevc> <hw|sw> [sec] [fps] [mbps] [out]\n"); return 2; }
    GUID codec = std::string(argv[2]) == "hevc" ? MFVideoFormat_HEVC : MFVideoFormat_H264;
    bool hw = std::string(argv[3]) == "hw";
    double sec = argc > 4 ? atof(argv[4]) : 10; int fps = argc > 5 ? atoi(argv[5]) : 60;
    int mbps = argc > 6 ? atoi(argv[6]) : 8;
    std::string o8 = argc > 7 ? argv[7] : "m2_out.mp4";
    std::wstring out(o8.begin(), o8.end());
    const int w = 1920, h = 1080;

    std::string enc; std::vector<double> per; double wall = 0, fin = 0;
    bool ok = WriteFile_(out, hw, codec, w, h, fps, mbps, sec, false, enc, per, wall, fin);
    if (!ok) { printf("ENCODE FAILED (%s %s)\n", argv[2], argv[3]); MFShutdown(); return 3; }
    double content = sec;
    // Encode time excludes frame synthesis only approximately: wall includes it; per-frame is write-only.
    double writeTotal = 0; for (double v : per) writeTotal += v;
    std::ifstream f(out, std::ios::binary | std::ios::ate); auto size = double(f.tellg());
    printf("\n=== %s %s  %dx%d@%d  %d Mbps target  %.0fs content ===\n", argv[2], argv[3], w, h, fps, mbps, content);
    printf("encoder chosen    : %s\n", enc.c_str());
    printf("WriteSample time  : mean %.2f  p50 %.2f  p95 %.2f  p99 %.2f  max %.2f ms  (budget %.2f ms at %d fps)\n",
           writeTotal / per.size(), Pct(per, 0.5), Pct(per, 0.95), Pct(per, 0.99), Pct(per, 1.0), 1000.0 / fps, fps);
    printf("keeps up?         : submit time %.1f%% of real-time budget on average; whole run (incl. frame synthesis) %.1fs for %.0fs of content; finalize %.0f ms\n",
           100.0 * (writeTotal / per.size()) / (1000.0 / fps), wall / 1000.0, content, fin);
    printf("file size         : %.2f MB  (%.2f Mbps actual)\n", size / 1e6, size * 8 / 1e6 / content);

    int fr = 0; double last = 0; std::string cdc;
    bool rd = CountFrames(out, fr, last, cdc);
    printf("verify full file  : %s  codec=%s frames=%d (expected %zu) last ts=%.0f ms\n", rd ? "OK" : "FAIL", cdc.c_str(), fr, per.size(), last);
    std::wstring tr = out + L".trunc.mp4";
    for (double frac : {0.6, 0.3}) {
        Truncate(out, tr, frac);
        int f2 = 0; double l2 = 0; std::string c2;
        bool r2 = CountFrames(tr, f2, l2, c2);
        printf("verify truncated %2.0f%% : %s  frames=%d (%.0f%% of total) last ts=%.0f ms\n", frac * 100, r2 ? "playable" : "NOT playable", f2, 100.0 * f2 / std::max<size_t>(per.size(), 1), l2);
    }
    DeleteFileW(tr.c_str());
    MFShutdown();
    return 0;
}
