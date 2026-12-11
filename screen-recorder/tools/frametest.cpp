// Decodes a recording: saves the frame nearest N seconds as a BMP and reports brightness and audio level.
// frametest <file.mp4> <seconds> <out.bmp>
#include <windows.h>
#include <objbase.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <wrl/client.h>
#include <cstdio>
#include <cmath>
#include <vector>
#pragma comment(lib, "mfplat.lib")
#pragma comment(lib, "mfreadwrite.lib")
#pragma comment(lib, "mfuuid.lib")
#pragma comment(lib, "ole32.lib")
using Microsoft::WRL::ComPtr;
int wmain(int argc, wchar_t** argv) {
    if (argc < 4) return 1;
    CoInitializeEx(nullptr, COINIT_MULTITHREADED); MFStartup(MF_VERSION);
    double want = _wtof(argv[2]);
    ComPtr<IMFAttributes> a; MFCreateAttributes(&a, 1); a->SetUINT32(MF_SOURCE_READER_ENABLE_VIDEO_PROCESSING, TRUE);
    ComPtr<IMFSourceReader> r; if (FAILED(MFCreateSourceReaderFromURL(argv[1], a.Get(), &r))) { printf("cannot open\n"); return 2; }
    ComPtr<IMFMediaType> vt; MFCreateMediaType(&vt); vt->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video); vt->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_RGB32);
    if (FAILED(r->SetCurrentMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM, nullptr, vt.Get()))) { printf("no video stream\n"); return 3; }
    ComPtr<IMFMediaType> at; MFCreateMediaType(&at); at->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio); at->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_PCM);
    bool haveAudio = SUCCEEDED(r->SetCurrentMediaType(MF_SOURCE_READER_FIRST_AUDIO_STREAM, nullptr, at.Get()));
    ComPtr<IMFMediaType> cur; r->GetCurrentMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM, &cur);
    UINT32 w = 0, h = 0; MFGetAttributeSize(cur.Get(), MF_MT_FRAME_SIZE, &w, &h); LONG stride = (LONG)MFGetAttributeUINT32(cur.Get(), MF_MT_DEFAULT_STRIDE, w * 4);
    printf("video %ux%u, audio stream %s\n", w, h, haveAudio ? "yes" : "no");
    // video: read to the wanted time
    double firstV = -1, lastV = 0; int vframes = 0; std::vector<BYTE> keep; bool saved = false;
    for (;;) {
        DWORD idx, fl; LONGLONG ts; ComPtr<IMFSample> s;
        if (FAILED(r->ReadSample(MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0, &idx, &fl, &ts, &s))) break;
        if (fl & MF_SOURCE_READERF_ENDOFSTREAM) break; if (!s) continue;
        ++vframes; double t = ts / 1e7; if (firstV < 0) firstV = t; lastV = t;
        if (!saved && t >= want) {
            ComPtr<IMFMediaBuffer> b; s->ConvertToContiguousBuffer(&b); BYTE* d = nullptr; DWORD len = 0; b->Lock(&d, nullptr, &len);
            keep.assign(d, d + len); b->Unlock(); saved = true;
        }
    }
    printf("video frames %d, first %.3f s, last %.3f s\n", vframes, firstV, lastV);
    if (saved) {
        size_t row = size_t(w) * 4; bool bottomUp = stride < 0; double sum[3] = {0, 0, 0}; size_t nonblack = 0, n = size_t(w) * h;
        std::vector<BYTE> img(row * h);
        for (UINT32 y = 0; y < h; ++y) { const BYTE* src = keep.data() + size_t(bottomUp ? (h - 1 - y) : y) * row; memcpy(&img[size_t(h - 1 - y) * row], src, row); }  // BMP is bottom-up
        for (size_t i = 0; i < n; ++i) { BYTE* p = &img[i * 4]; sum[0] += p[2]; sum[1] += p[1]; sum[2] += p[0]; if (p[0] + p[1] + p[2] > 24) ++nonblack; }
        printf("frame at ~%.1f s: mean RGB %.0f %.0f %.0f, non-black pixels %.1f%%\n", want, sum[0] / n, sum[1] / n, sum[2] / n, 100.0 * nonblack / n);
        BITMAPFILEHEADER fh{}; BITMAPINFOHEADER ih{}; fh.bfType = 0x4D42; fh.bfOffBits = sizeof fh + sizeof ih; fh.bfSize = DWORD(fh.bfOffBits + img.size());
        ih.biSize = sizeof ih; ih.biWidth = LONG(w); ih.biHeight = LONG(h); ih.biPlanes = 1; ih.biBitCount = 32; ih.biCompression = BI_RGB;
        FILE* f = nullptr; _wfopen_s(&f, argv[3], L"wb"); if (f) { fwrite(&fh, sizeof fh, 1, f); fwrite(&ih, sizeof ih, 1, f); fwrite(img.data(), 1, img.size(), f); fclose(f); }
    }
    if (haveAudio) {
        ComPtr<IMFMediaType> ac; r->GetCurrentMediaType(MF_SOURCE_READER_FIRST_AUDIO_STREAM, &ac);
        r->SetStreamSelection(MF_SOURCE_READER_FIRST_AUDIO_STREAM, TRUE);
        double firstA = -1, lastA = 0, peak = 0, sq = 0; size_t cnt = 0; double dur = 0;
        for (;;) {
            DWORD idx, fl; LONGLONG ts; ComPtr<IMFSample> s;
            if (FAILED(r->ReadSample(MF_SOURCE_READER_FIRST_AUDIO_STREAM, 0, &idx, &fl, &ts, &s))) break;
            if (fl & MF_SOURCE_READERF_ENDOFSTREAM) break; if (!s) continue;
            LONGLONG d = 0; s->GetSampleDuration(&d); double t = ts / 1e7; if (firstA < 0) firstA = t; lastA = t + d / 1e7;
            ComPtr<IMFMediaBuffer> b; s->ConvertToContiguousBuffer(&b); BYTE* p = nullptr; DWORD len = 0; b->Lock(&p, nullptr, &len);
            auto* q = reinterpret_cast<int16_t*>(p); size_t k = len / 2; for (size_t i = 0; i < k; ++i) { double v = q[i] / 32768.0; peak = std::max(peak, std::fabs(v)); sq += v * v; } cnt += k; b->Unlock();
        }
        printf("audio: first %.3f s, end %.3f s, peak %.3f, rms %.4f\n", firstA, lastA, peak, cnt ? std::sqrt(sq / cnt) : 0.0);
    }
    return 0;
}
