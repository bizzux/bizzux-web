# M1 capture spike: results

Date: 2026-12-10. Code: `main.cpp` (C++20, MSVC 14.44, WGC via C++/WinRT and DXGI Desktop Duplication). Original code from public Microsoft API docs.

## Build

Visual Studio 2022 Build Tools (C++ workload) installed with winget. Built from a vcvars64 prompt:

```
cl /nologo /std:c++20 /EHsc /W3 /permissive- /DNOMINMAX /DWIN32_LEAN_AND_MEAN main.cpp /Fe:m1_capture.exe
```

`CMakeLists.txt` is included but was not used for this run.

Run: `m1_capture <wgc|dxgi|both> [seconds] [--animate] [--csv prefix]`

## Test conditions

- Windows 11, 1920x1080 primary monitor at 60 Hz, Intel Iris Xe (the monitor is on the Intel GPU; the machine also has an NVIDIA MX450 that is not in this path).
- A 500x300 test window animating once per compositor frame (`--animate`), so the desktop changes every vsync.
- Per frame: one GPU `CopyResource` into a private texture (stands in for the hand-off to an encoder). No encoding, no audio.
- Other normal desktop apps were running. One machine, one display, no repeated sessions.

## Results (1080p60)

| Run | Method | Frames | fps | p50 ms | p95 ms | p99 ms | max ms | Notes |
|---|---|---|---|---|---|---|---|---|
| 10 s | WGC | 548 | 54.8 | 17.24 | 32.82 | 34.34 | 36.90 | source timestamps show ~10% of vsyncs missed |
| 10 s | DXGI | 619 | 61.9 | 16.09 | 32.14 | 33.47 | 94.29 | one 94 ms stall |
| 30 s | DXGI | 1802 | 60.1 | 16.71 | 30.97 | 31.59 | 38.79 | no missed frames; uneven cadence |
| 30 s | WGC | 1744 | 58.1 | 16.54 | 20.72 | 34.16 | 37.60 | ~3% of vsyncs missed; even cadence |

Copy cost per frame (CPU-side submit time only): 0.01 to 0.02 ms mean, 0.07 to 3.3 ms worst case. GPU execution time was not measured.

## What this shows

- Both APIs can deliver about 60 fps at 1080p on integrated graphics, with no errors, timeouts or lost-access events.
- **DXGI Desktop Duplication** delivered every vsync (60.1 fps over 30 s) but with an uneven cadence: frames arrive in short and long pairs (p95 about 31 ms). A recorder would need to timestamp from the API's present time, not arrival time. One 94 ms stall appeared in the first run and did not repeat.
- **WGC** had a smoother cadence (p95 20.7 ms in the 30 s run) but skipped roughly 3 to 10% of vsyncs, in 33 ms steps. A recorder targeting 60 fps should either duplicate the previous frame at constant-frame-rate output, or record variable frame rate and let the muxer timestamps carry it.
- Copy cost is negligible. The hand-off to an encoder is not the bottleneck at this resolution.

## Limits of these numbers

- One machine and one short session per method. The WGC rate differed noticeably between the two runs (54.8 and 58.1 fps), so treat the WGC and DXGI difference as unproven.
- The animation is drawn with GDI. Some of the 33 ms gaps in the source timestamps may come from the test window, not from the capture APIs. A better source (a Direct3D swap-chain test window or a real video) is needed before drawing conclusions about missed frames.
- Not tested: 4K, multi-monitor, HDR, mixed DPI, window capture, capture while a game runs fullscreen, a monitor on the NVIDIA GPU, or timing under encode load. GPU time was not measured with queries.

## Recommended next step

Before M2: replace the GDI animation with a D3D11 swap-chain window at 60 Hz, repeat on both GPUs (Intel and NVIDIA) and at 1440p/4K, and add GPU timestamp queries. Then decide the WGC and DXGI ordering with more data. The current evidence does not contradict the plan in the M0 report (WGC first, DXGI fallback).
