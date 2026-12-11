# Bizzux Screen Recorder: Milestone 0 Technical Discovery

Subject: Movavi Screen Recorder 24.8.2, installed at `%APPDATA%\Movavi Screen Recorder\` (1,303 files, 330 MB).
Date: 2026-12-10

## 0. Scope, method and limits

**Evidence tags used throughout**

| Tag | Meaning |
|---|---|
| **[V]** | Verified by static inspection of the installed files (PE headers, import tables, version resources, embedded strings, file inventory). |
| **[L]** | Observed in the app's own runtime logs under `%LOCALAPPDATA%\Movavi\Logs`, filtered to hardware and codec lines. |
| **[P]** | From public documentation or public product information, not observed here. |
| **[A]** | Architectural assumption or inference. Not proven. |

**What was done:** read-only metadata inspection only.
- File inventory.
- PE header and import-table parsing of all 361 EXE and DLL files, using a stdlib Python script kept outside the install folder.
- Version-resource reads.
- Printable-string searches for API and library names.
- Reading the FFmpeg build-configuration string that FFmpeg embeds in its own libraries.

**What was not done:**
- No decompilation or disassembly.
- No code or assets copied.
- No application launch.
- No licensing or activation modules were examined. `AppActivation.dll`, `LicenseActivator.exe`, `ActivationWiper.exe` and `PatentActivator.dll` exist, and they were left alone.
- No registry, trial or licence state was touched.
- The expired trial is untouched.

**Legal caveat.** I did not review the Movavi EULA. The user said this work is subject to applicable reverse-engineering permissions, and I have not confirmed that it is. Please have that checked before any further, deeper analysis. Everything below is limited to metadata a vendor ships in the clear. Nothing in it is needed to build a compatible product from public APIs.

---

## 1. Technology stack

| Area | Finding | Tag |
|---|---|---|
| Platform | Windows x64 only. All 361 PEs are `0x8664`. No ARM64 or x86 builds. No .NET/CLR. | V |
| Language / compiler | Native C++. MSVC linker 14.44 (VS 2022, 276 files) and 14.29 (85 files; the third-party prebuilts). MSVC C++ runtime 14.44.35211 shipped side by side, including `vcomp140` (OpenMP) and `concrt140`. | V |
| Build system | FFmpeg was built with the MSVC toolchain inside a Conan 2 environment (the build paths are in its config string). Conan is therefore likely the dependency manager. | V (FFmpeg), A (whole product) |
| Hardening | ASLR and DEP are on in essentially every binary. CFG is on in only 12 of 361 binaries, so it is not systematic. | V |
| UI framework | Qt 5.15.16 (`Qt5Core.dll` 5.15.16.0). Both Qt Widgets and Qt Quick/QML are used, plus Qt Multimedia, WinExtras, Svg and Network. | V |
| UI resources | 441 `.qml` files, 364 compiled `.qm` translation files, 16 `.rcc` resource bundles, 18 `.qmltypes`, themes and sounds under `resources/`. Qt Quick Controls 2 styles (Fusion, Imagine, Material, Universal) are shipped. Qt QML debugger plugins (`qmldbg_*`) are also shipped in the release build. | V |
| Qt Quick renderer | The D3D12 scene-graph backend (`qsgd3d12backend.dll`) and ANGLE (`libEGL`, `libGLESv2`) are shipped. The OpenGL log shows WGL with OpenGL 4.6 compatibility profile. | V, L |
| Modularity | Roughly 300 first-party DLLs with a strong naming scheme: `SC*` (screen-recorder app), `Fnd*` (foundation), `Mqt*` (Qt helpers), `Encoder*`, `Decoder*` and `Capture*`. A `PluginLoader` loads codec plugins by name at startup. The log lists `DecodersFF, EncodersFF, EncoderLossless, EncoderNVENC, DecoderNVDEC, EncoderAMF, EncoderQSV, DecoderMF, EncoderMF, DecoderDX, EncoderDX, CodecPolicy`. | V, L |
| Multi-process | Separate processes: `ScreenRecorder.exe` (main), `RouterApplication.exe` (IPC router), `CoreChecker.exe`, `OpenglSwitcher.exe`, `SentrySessionSender.exe`, `crashpad_handler.exe`, `MovaviLinkHelper.exe`, `uninst.exe`. | V |
| IPC | ZeroMQ (`zmqpp.dll`) with `Router`, `Peer`, `IPC*` modules. | V (library), A (that it carries the app protocol) |
| Crash / telemetry | Crashpad plus Sentry. Many tracker modules (`*Tracker*`, `SessionTracker`, `MSStoreTracking`). | V |
| Update / install | `MSparkle.dll` (Sparkle-style updater), `UpdateChecker`, a Qt-based installer, and a `DistribInstaller` / `DistribProvider` pair. | V |
| Web / networking | libcurl 8.10.1, `cpr` (C++ requests wrapper over curl), WinHTTP, OpenSSL (per the FFmpeg flags). | V |
| Other third parties | Boost (8 libs: chrono, date_time, filesystem, locale, program_options, system, thread, timer), SDL3 3.4.0, GLEW 2.2.0, glog, Xerces-C 3.3.0, QuaZip, libass, Exiv2 (metadata), speexdsp. Licence files also name OpenCV, libdbus, IJG, zlib and "WinML". | V (DLLs, licence files) |

**Reading the licence folder [A]:** OpenCV and WinML licences ship with no matching DLL, so those libraries are probably statically linked. That would suggest image processing and some ML or vision feature such as smart background or object detection. It is unconfirmed.

## 2. Executable and DLL architecture

[V] Layered design, inferred from import graphs:

```
ScreenRecorder.exe
 └─ SCModule*  (feature modules: Capturing, AudioCapturing, WebCameraCapturing,
                Screenshoting, Scrolling, Editing, Launcher, Runner)
     └─ SCService*  (Painting, YouTube, GoogleDrive, Telegram, WhatsApp, MovaviCloud,
                     Email, Tutorial, Converting managers, AreaSelector, DesktopCanvas)
         └─ SCCapture / SCProject / SCScheduler / SCConverter / SCStitcher
             ├─ CaptureFactory → CaptureMethod{DXGI, DX9, GDI}; CaptureDShow (webcam)
             ├─ MovaviAudIO (audio capture and mix)
             └─ Proc* / Filter* / Effect* / Mux* pipeline (ProcCore, FilterFactory,
                 MuxerFactory, StreamReader/Visitors, DataBridge, MediaTypes)
                 ├─ EncoderFF / NVENC / AMF / QSV / MF / DX / Lossless
                 └─ FFmpeg 7.x (avcodec/avformat/avfilter/avutil/swscale/swresample/avdevice)
 Fnd*  (foundation: logging, IO, filesystem, string, hash, crash handler, hooker, time)
```

**Observable architecture patterns:**
- **Factory plus plugin per concern.** CaptureFactory, CodecFactory, MuxerFactory, FilterFactory, EffectFactory, ParserFactory, SettingsFactory, TrackerFactory and FileStorageFactory all exist as DLLs.
- **A codec policy layer.** `CodecPolicy`, `CodecPolicyController` and `SCUtilCodecPolicyHelper` decide which encoder is used, presumably by hardware and patent or licence status. `PatentActivator` hints that some codecs are licence-gated. [A on purpose]
- **A graph-style media pipeline** (`CaptureGraph`, `CaptureGraphBuilder` strings, `StreamVisitors`). [V strings, A design]
- **A GPU data bridge** (`DataBridge`, `CudaOGLInterop`, `DXWrapper`, `DirectXManager`, `OglManager`, `ComputingResourceManager`) for passing frames between D3D, OpenGL and CUDA without CPU readback. [V names, A purpose]
- **Everything is shipped as dynamic DLLs** (no monolithic exe). Total of 351 DLLs.

## 3. Capture technologies

| Capability | Finding | Tag |
|---|---|---|
| Screen capture | `SCCapture.dll` contains `CaptureMethodDXGI`, `CaptureMethodDX9`, `CaptureMethodGDI` (and `AVCaptureMethod*` wrappers) with their own `.cpp` file names. DXGI means Desktop Duplication (`CreateDXGIFactory1`, `IDXGIOutput1`, `DuplicateOutput`, rotation handling). DX9 uses a D3D9 device (it imports `d3d9`). GDI is the last-resort path. There is a helper called `SCUiAutoSwintchCaptureMethodHelper` and log strings "Change capture method on:", which together indicate automatic fallback between methods. | V |
| Windows.Graphics.Capture | Not found. No WGC strings or WinRT capture interop in the capture modules. | V (absence of strings, not of use) |
| Mirror or hook driver | No mirror-driver or injection strings found in the capture module. `FndHooker.dll` exists but its role was not investigated, and its strings look like keyboard hooks. | V (negative), A (role) |
| Window capture | `AVWinWindowCaptureSource`, `EnumWindows`. | V |
| Cursor and input overlays | Cursor drawing, cursor highlight, click highlight, click sounds, and keystroke display, blended in software ("BEFORE/AFTER BLENDING KEYSTROKE" strings). Global hotkeys via `HotkeyManager`. | V |
| Webcam | `CaptureDShow.dll` (DirectShow: `ICaptureGraphBuilder2`, `IAMStreamConfig`). `avdevice.dll` also imports `avicap32`. | V |
| Scrolling capture | `SCModuleScrolling` plus `SCStitcher` (image stitching). | V |
| Screenshots | `SCModuleScreenshoting`, `SCScreenshotTaker`, `SCUtilCaptureOverlays`. | V |
| Drawing while recording | `SCServiceScreenPainting`, `SCServiceDesktopCanvas`, `SCUiGraphicsItems`, PhotoKit shape/text libs. | V |
| Area selection | `SCServiceAreaSelector`. | V |
| Scheduler | `SCScheduler`, `SCUiSchedulerWidgets`. | V |

## 4. Audio capture

| Capability | Finding | Tag |
|---|---|---|
| System audio | `MovaviAudIO.dll` (173 exports) holds the audio-capture logic. WASAPI/loopback-related strings (`IAudioClient`, `IMMDeviceEnumerator`, `loopback`) appear in it. `MovaviAudIO` imports only `ole32`/`oleaut32`, so it reaches WASAPI through COM at runtime, not through link-time imports. | V (strings), A (that it uses WASAPI loopback) |
| Microphone | `DT_MICROPHONE` device-type string in `SCCapture`. | V |
| Qt audio plugins | `qtaudio_wasapi` and `qtaudio_windows` (Qt's own; probably playback or preview). | V |
| SDL3 | `SDL3.dll` 3.4.0 is shipped and imports `setupapi`/`winmm`. Likely used for audio rendering (`AudioRendererSDL`). | V (lib), A (role) |
| Audio component installer | `SCUiAudioComponentInstallHelper` and `SCModuleAudioCapturing` hint at an optional component for system-audio capture. The older Movavi product line was known to install a virtual audio driver. Whether 24.8.2 does is not confirmed. | V (names), A (driver) |
| Processing | `libspeexdsp` licence plus `FiltersSpeex.dll` (noise suppression or echo cancel, by the speex DSP library). | V |
| Codecs | AAC encoding through Media Foundation (see §5), MP3 via libmp3lame, Vorbis via libvorbis. | V |

## 5. Video encoding

**FFmpeg:** libavcodec 61.19.101, libavformat 61.7.100, libavutil 59.39.100 (the FFmpeg 7.1 series), shared build with MSVC. [V]

**Build flags worth noting** [V, from the library's own embedded configuration string]:
- `--enable-gpl --enable-nonfree --enable-version3`. A GPL and non-free build cannot legally be redistributed by third parties, so it should not be used as a model for Bizzux's distribution.
- Enabled: libx264, libvpx, libaom, libsvtav1, libdav1d, libmp3lame, libvorbis, libtheora, libass, libspeex, libvidstab, nvenc/nvdec (ffnvcodec), AMF, libvpl (Intel oneVPL), d3d11va, OpenSSL.
- **Disabled: `hevc_nvenc`, `hevc_amf`, `hevc_qsv`, the native `aac` encoder, libopus, libx265, libwebp.** The first pass of my string search wrongly reported these as present, because FFmpeg lists disabled flags in its configuration string. I rechecked against the configuration string and the table here is the corrected result.

**Hardware encoders:**

| Path | Finding | Tag |
|---|---|---|
| NVIDIA | `EncoderNVENC` plus `NvidiaManager.dll` (28 exports). `NvidiaManager` loads `nvEncodeAPI64.dll`, `nvcuda.dll`, `nvcuvid.dll` and NVAPI at runtime, so there is no link-time dependency on NVIDIA drivers. The log reports GPU and driver capability checks and a NVENC verification step. | V, L |
| AMD | `EncoderAMF` plus `AMFManager.dll`, which probes for an AMD device and skips if none is present. | V, L |
| Intel | `EncoderQSV` plus `QSVWrapper.dll`, which uses the oneVPL/`mfx*` dispatcher types (`mfxImplDescription`, `mfxhw64`) directly. The log reports supported encoders H.264, HEVC and VP9. Since FFmpeg's `hevc_qsv` is disabled, HEVC on Intel is evidently reached through this direct wrapper. | V, L |
| Media Foundation | `EncoderMF` plus `MFWrapper`. The log lists registered MFTs: Microsoft AAC encoder, WMA, H.264 encoder MFT, `HEVCVideoExtensionEncoder` (the Windows HEVC extension), and WMV. So AAC and HEVC fall back to Microsoft's components. | V, L |
| DirectX | `EncoderDX` / `DecoderDX` (probably D3D11 video). Purpose not investigated. | V names, A |
| Lossless | `EncoderLossless`. Probably a lossless intermediate format. | V name, A |
| Software | `EncodersFF` (libx264, libvpx, libaom, SVT-AV1 and others). | V |

**Hardware decode:** NVDEC (`DecoderNVDEC`), Media Foundation (`DecoderMF`) and `DecoderDX`. [V]

**Containers:** FFmpeg `avformat` plus `MuxerFF`, `MuxerFactory` (MP4, MKV, AVI, MOV, WebM and GIF per the app's public positioning [P]). Sample media in `resources/codecSamples` includes mp4, mkv, ac3 and aac test files, likely for codec capability probing at start-up. [V presence, A purpose]

## 6. Hardware acceleration dependencies

| Component | Role | Tag |
|---|---|---|
| Direct3D 11 / 12 / 9, DXGI | Capture (DXGI, DX9), UI renderer, GPU interop. `D3D12Core.dll` 1.618.2 is bundled (an agility SDK). | V |
| OpenGL (GLEW, `opengl32`, `EffectsOgl`, `FiltersOgl`, `VideoRendererOGLQt`) | GPU effects and the preview renderer. `OpenglSwitcher.exe` suggests an automatic OpenGL/ANGLE switch for problem GPUs. | V, A |
| CUDA–OpenGL interop | `CudaOGLInterop`. | V |
| Vendor SDKs | NVENC/NVDEC/NVAPI, AMD AMF, Intel oneVPL. All discovered at runtime. | V |
| Media Foundation | `mfplat`, `mf`, `mfreadwrite`, `evr`, `dxva2` (Qt's `wmfengine`, plus the app's own MF wrappers). | V |
| Capability probing | `ComputingResourceManager`, `CoreChecker.exe` (runs a hardware check before the app starts), `AccelerationTracker`. | V names, A |

## 7. UI framework and resource structure

- Qt Widgets for the shell, dialogs and the recording toolbar (`SCUi*`), and Qt Quick (QML) for the newer or promotional surfaces. A cached "NagsCache" of QML promotion screens is downloaded at runtime from a remote web configuration. [V]
- `resources/`: `locales`, `themes`, `sounds`, `openglEffects`, `D3D12`, `codecSamples`. Translations are compiled `.qm` files (364, so about 20+ languages across modules). [V]
- Theming through `SCUiStyle` plus theme resources. [V]
- Remote configuration through `WebConfig` and `WebConfigLoader`, which also drives in-app promotions. [V]

## 8. Observable application architecture (summary)

A desktop application built as many small native DLLs on Qt 5, with three clearly separate engines:

1. **Capture engine:** a capture method per API, with automatic fallback, plus overlays drawn in software.
2. **Media pipeline:** processing, filtering and effects graph, feeding encoder plugins chosen by a policy layer, with FFmpeg as the common backbone.
3. **Application services:** projects, scheduling, social and cloud sharing, tutorials, activation and tracking, running across several processes coordinated over ZeroMQ.

---

## 9. Feature parity matrix

Priority: **P0** = needed for a credible v1, **P1** = fast follow, **P2** = later or optional.
"Public API basis" lists documented Windows or open APIs that can deliver it, so none of this depends on Movavi's code.

| # | Feature | Movavi evidence | Public API basis for Bizzux | Priority |
|---|---|---|---|---|
| 1 | Full-screen capture | V (DXGI/DX9/GDI) | Windows.Graphics.Capture (primary), DXGI Desktop Duplication (fallback) | P0 |
| 2 | Region capture | V (AreaSelector) | Same sources, crop on GPU | P0 |
| 3 | Single-window capture | V | WGC `CreateForWindow` (works for occluded windows) | P0 |
| 4 | Multi-monitor | V (DXGI rotation handling implies multi-output) | WGC per monitor, DXGI per output | P0 |
| 5 | System audio | V strings, A | WASAPI loopback; per-process loopback (Windows 10 2004+) | P0 |
| 6 | Microphone | V | WASAPI capture | P0 |
| 7 | Audio mixing, noise suppression | V (speexdsp) | Own mixer; RNNoise or speexdsp | P1 |
| 8 | Webcam capture and overlay | V (DirectShow) | Media Foundation source reader (DirectShow only if needed) | P1 |
| 9 | Cursor capture and highlight, click sounds | V | WGC cursor flag, or own overlay | P1 |
| 10 | Keystroke display | V | Low-level keyboard hook (needs user consent and clear indication) | P1 |
| 11 | Global hotkeys | V | `RegisterHotKey` | P0 |
| 12 | H.264 hardware encode (NVIDIA, AMD, Intel) | V, L | Media Foundation hardware MFT first (vendor-neutral), vendor SDKs where needed | P0 |
| 13 | HEVC / AV1 / VP9 | V, L (partial) | MF HEVC, NVENC, AMF, oneVPL AV1 where the GPU supports it | P1 |
| 14 | Software encode fallback | V (x264) | LGPL-friendly options (OpenH264, MF software MFT) | P0 |
| 15 | MP4 / MKV / MOV / WebM / AVI output | P, V | MF sink writer (MP4), or libavformat (LGPL build) | P0 (MP4), P1 (others) |
| 16 | GIF output | P | Own encoder or LGPL FFmpeg | P2 |
| 17 | Screenshot | V | Same capture sources | P0 |
| 18 | Scrolling screenshot | V | UI Automation plus own stitcher | P2 |
| 19 | Drawing / annotation while recording | V | Transparent overlay window | P1 |
| 20 | Scheduled recording | V | In-app scheduler, Task Scheduler for wake-up | P2 |
| 21 | Duration limiter | V | Simple timer | P1 |
| 22 | Basic trim / convert after recording | V (SCModuleEditing, converters) | Re-mux without re-encode (lossless trim), simple re-encode | P1 |
| 23 | Share to YouTube, Drive, Telegram, WhatsApp, email | V (services) | Provider OAuth APIs, opt-in | P2 |
| 24 | Hardware capability probing | V, L | Enumerate GPUs and MFTs, test-encode at start-up | P0 |
| 25 | Automatic capture fallback | V | Own policy: WGC, then DXGI, then GDI | P0 |
| 26 | Crash reporting | V | Crashpad or Sentry with opt-in | P1 |
| 27 | Auto-update | V | Signed updater (WinSparkle or MSIX) | P1 |
| 28 | Localisation | V (364 `.qm`) | Standard i18n catalogues | P1 |
| 29 | Activation / licensing | V (modules present, not examined) | **Out of scope for M0.** Bizzux defines its own model. | n/a |
| 30 | Remote promotional content | V | Not a goal | Not planned |

Not observable because the trial expired, and so taken from public product information [P] only, with no confirmation here: exact per-format quality presets, the behaviour of the editor UI, the exact scheduling UI, social-share flows, and any feature that depends on a download after activation.

---

## 10. Independent architecture proposal: Bizzux Screen Recorder

This is an original design based on documented Windows APIs and the general shape of any screen recorder. It is not a copy of the Movavi structure, and it deliberately differs in several places (no GPL/non-free FFmpeg, WGC first, one pipeline contract).

### 10.1 Principles
1. **Keep frames on the GPU** from capture to encoder (D3D11 textures), copying to the CPU only for the software fallback.
2. **One narrow interface per concern** (capture source, audio source, encoder, muxer), so back-ends can be added or swapped.
3. **Licence-clean by construction.** Do not ship GPL or non-free FFmpeg builds. Prefer OS components and vendor SDKs; use an LGPL FFmpeg only as a dynamic library, and only if needed.
4. **The recording process must be isolated from the UI**, so a UI crash never loses a recording.

### 10.2 Layers

```
┌─────────────────────────────────────────────────────────────┐
│ UI shell (separate process)                                  │
│  settings, source picker, toolbar, library, editor-lite      │
└───────────────▲─────────────────────────────────────────────┘
                │ local IPC (named pipe, versioned messages)
┌───────────────┴─────────────────────────────────────────────┐
│ Recorder service (native, one process per recording)         │
│  Session controller · Clock/sync · Policy · Telemetry (opt-in)│
│                                                              │
│  VideoSource ──► GPU frame queue ──► (scale/crop/overlay) ─┐ │
│   · WGC (P0)                                                │ │
│   · DXGI DD (fallback)             Encoder ◄────────────────┘ │
│   · GDI (last resort)               · MF HW MFT                │
│  AudioSource ──► mixer ──► AAC ──►  · NVENC / AMF / oneVPL    │
│   · WASAPI loopback / per-process   · software fallback        │
│   · WASAPI mic                      Muxer: MP4 (fragmented)    │
│  Overlay compositor (cursor, clicks, webcam, annotations)      │
└──────────────────────────────────────────────────────────────┘
```

### 10.3 Key decisions

| Topic | Recommendation | Reason |
|---|---|---|
| Capture | WGC primary, DXGI Desktop Duplication fallback, GDI last resort, with an automatic fallback policy. | WGC is the supported modern API. It handles window capture and the yellow border, and avoids some DXGI failure modes. Fallbacks cover older Windows 10 builds. |
| Audio | WASAPI (shared mode loopback, process loopback where available). Own mixer with timestamped buffers on one master clock (QPC). | Avoids a virtual-audio driver. Keeps A/V sync deterministic. |
| Encoding | Detect GPUs at install and first run, test-encode each candidate, and cache the result. Order: vendor-neutral MF hardware MFT, then vendor SDK paths, then software. | Same capability-probing idea Movavi has, with a simpler dependency story. |
| Muxing | Fragmented MP4 written incrementally, so a crash leaves a playable file. | Crash resilience is a visible product quality. |
| Language | C++20 or Rust for the recorder service. UI free to differ. | Needs direct COM/D3D/WASAPI access and predictable latency. |
| UI | **Decided: Qt 6 (LGPL).** Qt Widgets for the recording toolbar, region selector and overlays; Qt Quick (QML) for settings and library. Link Qt dynamically and ship the LGPL notices. Do not use GPL-only Qt modules. | One native codebase, mature Windows support, LGPL fits a closed-source product. |
| IPC | Named pipes with a versioned message schema. No ZeroMQ dependency. | Fewer moving parts. |
| Distribution | Signed installer plus signed updater. | Antivirus trust matters for screen-capture tools. |
| Privacy | No telemetry by default. Crash reports opt-in. Visible recording indicator. | Screen recorders are inherently sensitive. |

### 10.4 Staged delivery

| Milestone | Outcome |
|---|---|
| M1 | Capture spike: WGC and DXGI to a D3D11 texture, measured frame pacing at 30 and 60 fps. |
| M2 | Encode spike: MF H.264 hardware MFT and software fallback to fragmented MP4. Capability probe. |
| M3 | Audio spike: loopback plus microphone, mixing, A/V sync test over a 1-hour recording. |
| M4 | Recorder service with IPC, and a minimal UI to record, pause, stop. |
| M5 | Overlays (cursor, click highlight, webcam), region and window selection, hotkeys. |
| M6 | Vendor encoder back-ends, HEVC/AV1, trim, polish, installer and updater. |

### 10.5 Risks
- **DRM-protected or HDCP content** is blank in every capture API. Document it.
- **Hybrid-GPU laptops** need explicit adapter selection between the capture GPU and the encode GPU. This is the main source of field bugs in this product category.
- **HDR and mixed-DPI multi-monitor** setups need tone mapping and scaling tests early.
- **Anti-virus and anti-cheat** false positives around hooks and overlays.
- **HEVC** on Windows depends on an OS extension or a vendor encoder.
- **Patent and licence exposure** for H.264/HEVC/AAC distribution should be reviewed before commercial release. The OS-provided MFTs shift most of this to Microsoft's licence.

### 10.6 Decision log
- **UI technology: Qt 6 (LGPL)**, chosen by the project owner after this report. WinUI 3 and a WebView2/Tauri front end were the alternatives. Because the recorder service is a separate process behind IPC, this choice does not constrain the capture and encode core.
- **Follow-ups this implies:** dynamic linking only; keep a third-party notices file; avoid Qt modules that are GPL-only; Qt Multimedia is not needed because capture, audio and encode use the native paths above.

---

## 11. Verified findings vs assumptions: quick reference

**Verified [V]:** x64 native C++ on MSVC; Qt 5.15.16 Widgets plus QML; FFmpeg 7.1-series shared build with a GPL and non-free configuration; DXGI, DX9 and GDI capture methods in `SCCapture`; no WGC strings; NVENC/AMF/oneVPL/Media Foundation encoder plugins; NVIDIA libraries loaded at runtime; DirectShow webcam capture; ZeroMQ, Sentry, Crashpad, libcurl, Boost, SDL3, Xerces, speexdsp; the plugin-style module naming and loading list.

**Assumptions [A]:** WASAPI loopback as the system-audio path; whether a virtual audio driver is installed; OpenCV/WinML being statically linked and what they are used for; the role of `FndHooker`, `EncoderDX` and `EncoderLossless`; ZeroMQ carrying the app's internal protocol; Conan as the whole-product dependency manager; the codec-policy layer being licence-driven.

**Not examined by design:** activation, licensing and trial logic.
