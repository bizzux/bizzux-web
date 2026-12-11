# M2 encode spike: results

Date: 2026-12-10. Code: `main.cpp` (C++20, MSVC 14.44, Media Foundation Sink Writer and Source Reader). Original code from public Microsoft API docs.

Build (from a vcvars64 prompt): `cl /nologo /std:c++20 /EHsc /O2 /permissive- /DNOMINMAX /DWIN32_LEAN_AND_MEAN main.cpp /Fe:m2_encode.exe`

Run: `m2_encode probe` or `m2_encode run <h264|hevc> <hw|sw> [seconds] [fps] [mbps] [out.mp4]`. Set `M2_CONTAINER=mp4` to use a plain (non-fragmented) MP4 instead of fragmented.

## Test conditions

- Windows 11, Intel Iris Xe plus NVIDIA GeForce MX450 (hybrid laptop). One machine.
- Synthetic 1920x1080 BGRA frames (moving gradient, XOR pattern, moving bar), supplied from system memory as RGB32. The Sink Writer converts to the encoder's input format.
- 8 Mbps target, 60 fps, 10 s (H.264) or 5 s (HEVC) of content.
- "hw" means `MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS = TRUE`; "sw" means FALSE.

## Encoder probe (Media Foundation enumeration)

| Codec | Hardware MFTs | Software MFT |
|---|---|---|
| H.264 | NVIDIA H.264 Encoder MFT; Intel Quick Sync H.264 Encoder MFT (listed twice) | Microsoft H264 Encoder MFT |
| HEVC | NVIDIA HEVC Encoder MFT; Intel Hardware H265 Encoder MFT (listed twice) | HEVCVideoExtensionEncoder (Windows HEVC extension) |
| AV1 | Intel Hardware Accelerated AV1 Encoder MFT (listed twice) | none |

So the Windows-native path already offers hardware H.264, HEVC and AV1 on both GPUs of this machine, without shipping any vendor SDK.

## Encode results (all four runs wrote a complete, readable file)

| Codec / mode | Container | Frames written | Submit time per frame (mean, p95, max) | Budget at 60 fps | Whole run vs content | File size (target 8 Mbps) |
|---|---|---|---|---|---|---|
| H.264 hw | fragmented MP4 | 600 of 600 | 2.7, 3.3, 5.0 ms | 16.67 ms | 6.4 s for 10 s | 10.36 MB (8.29 Mbps) |
| H.264 sw | fragmented MP4 | 600 of 600 | 3.1, 5.4, 6.6 ms | 16.67 ms | 5.2 s for 10 s | 10.43 MB (8.35 Mbps) |
| HEVC hw | plain MP4 | 300 of 300 | 2.6, 3.2, 16.6 ms | 16.67 ms | 3.2 s for 5 s | 4.92 MB (7.87 Mbps) |
| HEVC sw | plain MP4 | 300 of 300 | 2.2, 3.1, 6.1 ms | 16.67 ms | 2.4 s for 5 s | 5.04 MB (8.06 Mbps) |

The "whole run" figure includes the time to synthesize each frame on the CPU, so it is an upper bound on encode cost. The encoder kept up with real time in every run, using about 13 to 18% of the per-frame budget for submission.

The earlier first-pass H.264 hardware run (before the harness was changed) gave similar numbers (mean 1.62 ms), so the variation between runs is real and should be averaged in a longer test.

## Crash resilience (file cut to 60% and 30% of its size, then read)

| Container | 60% copy | 30% copy |
|---|---|---|
| Fragmented MP4, H.264 hw | playable, 354 frames (59% of total) | playable, 171 frames (28%) |
| Fragmented MP4, H.264 sw | playable, 339 frames (56%) | playable, 145 frames (24%) |
| Plain MP4, HEVC hw / sw | **not playable** | **not playable** |

This confirms the M0 design choice: fragmented MP4 loses only the last unfinished fragment, while plain MP4 loses the whole recording because its index is written at the end.

## Findings

1. **Fragmented MP4 through the Sink Writer works for H.264** and keeps recordings recoverable.
2. **HEVC is rejected by the fragmented-MP4 sink** (`MF_E_INVALIDMEDIATYPE` at `BeginWriting`). It works in plain MP4 only. Switching the container to plain MP4 was the only change needed, so the fragmented sink does not accept HEVC on this system. For crash-safe HEVC the project needs its own fragmented-MP4 muxer, or a different muxer library.
3. The Windows software H.264 and HEVC encoders handle 1080p60 at 8 Mbps in real time on this machine, so a software fallback is viable at this resolution.
4. Actual bitrate landed within about 4.5% of the 8 Mbps target in all four runs (H.264 3.6 to 4.4% over, HEVC 1.6% under and 0.8% over).

## Not verified

- **Which encoder was actually used.** `IMFSinkWriterEx::GetTransformForStream` returned no transforms, so the encoder name is not reported. A GPU video-encode counter check returned no data. The hw and sw runs differ in file size, final timestamp and timing, which is consistent with different encoders, but it is not proof that the hw run used the GPU.
- AV1 was not encoded (it is enumerated only).
- Frames came from system memory, not from GPU textures. The capture-to-encoder GPU path (D3D11 texture to encoder without CPU copy) is untested, and is the main thing M3 or an M2b should check.
- No audio, no real captured content, no 4K, no long-duration run, no CPU or GPU utilisation numbers, one machine only. Quality (PSNR/VMAF) was not measured.
- Variable-frame-rate input (as WGC can produce) was not exercised.

## Recommended next steps

1. M2b: feed D3D11 textures from the M1 capture straight into the encoder with `MFCreateDXGISurfaceBuffer` and a DXGI device manager. Confirm hardware use by explicit MFT selection (`MFTEnumEx` plus `IMFTransform`) instead of the Sink Writer, which also solves the unreported-encoder problem.
2. Decide the muxer for HEVC/AV1 fragmented output (own fMP4 writer, or an LGPL libavformat build).
3. Then M3 (audio capture, mixing, A/V sync).
