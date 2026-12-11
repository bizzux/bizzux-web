// Headless test of the recording engine: rectest <seconds> <out.mp4> [nomic] [nosys] [region]
#include <windows.h>
#include <objbase.h>
#include <cstdio>
#include <string>
#include "../src/recorder.h"
int wmain(int argc, wchar_t** argv) {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    double secs = argc > 1 ? _wtof(argv[1]) : 6; std::wstring out = argc > 2 ? argv[2] : L"rectest.mp4";
    bz::RecordConfig c; c.fps = 30; c.quality = 1; c.outputPath = out;
    for (int i = 3; i < argc; ++i) { std::wstring a = argv[i]; if (a == L"nomic") c.microphone = false; if (a == L"nosys") c.systemAudio = false; if (a == L"region") { c.region = true; c.rx = 100; c.ry = 100; c.rw = 800; c.rh = 450; } }
    auto mons = bz::ListMonitors(); printf("monitors: %zu\n", mons.size());
    bz::Recorder r; std::string err;
    if (!r.Start(c, err)) { printf("START FAILED: %s\n", err.c_str()); return 1; }
    for (int i = 0; i < int(secs * 10); ++i) { Sleep(100); if (i == int(secs * 5)) { r.Pause(); Sleep(1500); r.Resume(); } }
    for (auto& w : r.Warnings()) printf("warning: %s\n", w.c_str());
    bz::RecordStats st; bool ok = r.Stop(err, &st);
    printf("stop ok=%d err=%s\n", ok, err.c_str());
    for (auto& n : st.notes) printf("%s\n", n.c_str());
    printf("size %dx%d\n", st.width, st.height);
    return ok ? 0 : 2;
}
