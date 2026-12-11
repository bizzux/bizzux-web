# M2b capture-to-encode spike: results

Date: 2026-12-11. Code: `main.cpp` (C++20, MSVC 14.44). Original code from public Microsoft API documentation.

Build (vcvars64 prompt): `cl /nologo /std:c++20 /EHsc /O2 /permissive- /DNOMINMAX /DWIN32_LEAN_AND_MEAN main.cpp /Fe:m2b.exe`
Run: `m2b list [h264|hevc]` then `m2b run <h264|hevc> <index> [seconds] [out.mp4]`.

## What the spike does

```
WGC frame (BGRA D3D11 texture, 1080p)
  -> D3D11 video processor on the GPU: BGRA to NV12 (BT.709, limited range)
  -> hardware encoder MFT picked explicitly with MFTEnumEx (async MFT, DXGI device manager,
     NV12 textures handed over with MFCreateDXGISurfaceBuffer; no CPU copy on the same-GPU path)
  -> Sink Writer in passthrough (encoded samples in, MP4 out; fragmented MP4 for H.264)
```

If the chosen encoder sits on a different GPU than the monitor, the code takes a CPU staging hop between the two D3D11 devices. That branch was never exercised, see below.

## Test conditions

Windows 11 hybrid laptop. Monitor 1920x1080 at 60 Hz on the Intel Iris Xe (driver 32.0.101.7084). NVIDIA GeForce MX450 (driver 610.60) is the second GPU. Test source is the same GDI animation window as M1, so the screen changes every vsync. 10 s per run, 8 Mbps CBR target, 60 fps timebase, GOP 2 s, low-latency mode. One machine, one session.

## Hardware encoders found and whether they work

| Index | Encoder | Result |
|---|---|---|
| H.264 [0] | NVIDIA H.264 Encoder MFT | **Fails to activate**: `ActivateObject` returns `0x8000FFFF` (E_UNEXPECTED). |
| H.264 [1], [2] | Intel Quick Sync H.264 Encoder MFT (two entries) | **Works** end to end. |
| HEVC [0] | NVIDIA HEVC Encoder MFT | **Fails to activate**, same error. |
| HEVC [1], [2] | Intel Hardware H265 Encoder MFT | **Works** (only [1] was run). |

Enumerated does not mean usable. The M2 spike's "hw" setting could have silently landed on Intel; this run shows the NVIDIA MFTs cannot be activated here at all. The NVENC runtime is installed (`nvEncodeAPI64.dll`, `nvcuda.dll`, `nvcuvid.dll`, version 32.0.16.1060) and `nvidia-smi` sees the GPU, so a missing driver is not the cause. Movavi's own log, read in M0, also reported NVENC as not usable on this machine, which matches. Cause not identified.

## Intel Quick Sync, same-GPU path (capture, convert and encode all on the Intel GPU)

| Run | Frames captured / encoded / written | BGRA to NV12 (CPU-side submit, mean / p95) | Capture-to-encoded latency (p50 / p95 / max) | Process CPU | Actual bitrate |
|---|---|---|---|---|---|
| H.264 [1] | 363 / 363 / 363 | 0.80 / 1.00 ms | 24.4 / 31.5 / 33.4 ms | 8.3% of a core | 4.03 Mbps |
| H.264 [1] repeat | 360 / 360 / 360 | 0.79 / 0.96 ms | 24.4 / 31.4 / 37.4 ms | 8.6% | 3.99 Mbps |
| H.264 [2] | 582 / 582 / 582 | 0.86 / 1.26 ms | 24.4 / 32.1 / 43.9 ms | 15.4% | 6.93 Mbps |
| HEVC [1] | 361 / 361 / 361 | 0.78 / 0.94 ms | 24.4 / 32.0 / 38.7 ms | 12.5% | 4.01 Mbps |

- No frame was dropped anywhere in the pipeline (queue drops 0, every captured frame was encoded and written).
- Median capture-to-encoded latency is a steady 24.4 ms in every run. The latency figure includes a poll interval of up to 1 ms in my event loop.
- All four files were read back completely. The H.264 fragmented MP4 files stay playable when truncated to 60% and 30% (about 66% and 41% of frames recovered). The HEVC file is a plain MP4 (the fragmented sink rejects HEVC, see M2) and is unplayable when truncated.

**Unexplained: the number of captured frames varied between 360 and 582 per 10 s run** (36 to 58 fps), even between the two identical Intel H.264 entries. A capture-only run with the M1 tool made just before this check gave 55.2 fps, and nothing in this pipeline dropped frames, so the pipeline did not cause the variation. It is most likely the GDI test window delivering uneven updates (the same suspicion as M1), but this was not proven. It also explains the different bitrates, since bits scale with frame count. Treat the bitrates and CPU percentages as not comparable between runs.

## Does this prove the encode ran on the GPU?

Mostly yes, indirectly. During an Intel H.264 run, Windows' per-engine GPU counters showed peak utilisation on the Intel GPU of 13.2% 3D, 6% video processing (the colour conversion) and 11.6% on the video decode engine. Intel exposes its media engine under that label here, and no engine named "video encode" appeared on any GPU, so I read the 11.6% as the Quick Sync media engine doing the encode. That reading is an inference. It is supported by the process using only 8 to 15% of one CPU core while encoding 1080p, which a software encoder would not do.

## Not verified

- **The cross-GPU hop** (capture on Intel, encode on NVIDIA) never ran, because NVIDIA's encoders would not activate. Its cost is unmeasured. This was the main hybrid-laptop risk named in M0 and it is still open.
- AV1 and the second HEVC entry were not run.
- Real captured content, long recordings, 4K, audio, variable frame rate and quality were not tested. Frames were delivered only when the screen changed, so a static screen produces no frames; a real recorder must duplicate or timestamp around gaps.
- Cause of the NVIDIA activation failure.
- Latency is measured from callback arrival to encoded output, not from the real screen update.

## Conclusions for the architecture

1. The GPU path works as designed for same-GPU Intel: capture, colour conversion and encode stay on the GPU, with about 1 ms of CPU submit cost per frame for conversion.
2. **Hardware encoder probing must activate and test-encode each candidate, not just enumerate it.** An enumerated NVIDIA MFT failed to activate here. This confirms the M0 "capability probe" requirement as a hard need.
3. The Sink Writer is usable as a passthrough muxer for H.264, so a custom fMP4 muxer is only needed for HEVC and AV1.
4. For NVIDIA, plan a direct NVENC SDK path as a fallback, since the Media Foundation wrapper did not work on this machine.

## Next steps

1. Find out why the NVIDIA MFT will not activate, and test NVENC directly through its own API. If it works, that also makes the cross-GPU hop measurable.
2. Replace the GDI test window with a Direct3D swap-chain source (also pending from M1) so the frame count is stable and comparisons between runs mean something.
3. Then M3: audio capture, mixing and A/V sync.
