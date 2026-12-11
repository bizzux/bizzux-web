# M3 audio capture and A/V sync spike: results

Date: 2026-12-11. Code: `main.cpp` (C++20, MSVC 14.44; WASAPI, Media Foundation, Windows.Graphics.Capture). Original code from public Microsoft API documentation.

Build (vcvars64 prompt): `cl /nologo /std:c++20 /EHsc /O2 /permissive- /DNOMINMAX /DWIN32_LEAN_AND_MEAN main.cpp /Fe:m3.exe`
Run: `m3 devices`, `m3 capture <seconds> <outdir>`, `m3 sync <pulses> <outdir>`.

## What the spike does

- **Capture:** one event-driven WASAPI shared-mode stream for system audio (loopback of the default playback device) and one for the default microphone. Every packet keeps its QPC timestamp (`qpcPosition`), device position and flags.
- **Mixer:** each stream is placed on one 48 kHz stereo timeline by packet timestamp, resampled (linear) from its own rate. A gap or overlap over 20 ms causes a resync (silence inserted or overlap dropped). A drift of over 2 ms is corrected by nudging one sample at a time. Streams are summed and clipped to 16-bit.
- **Output:** AAC 128 kbps in fragmented MP4 through the Media Foundation Sink Writer, read back with the Source Reader, plus a truncation test.
- **A/V sync test:** plays quiet 1 kHz beeps and flashes a window at the same instant. The beeps are recorded through loopback and the flash through WGC (one pixel read back per frame). It reports when each appears in the recorded timestamps.

## Test conditions

Windows 11 hybrid laptop. Default playback device: Trueno U500 headset (44.1 kHz stereo float). Default microphone: Intel Smart Sound microphone array (48 kHz stereo float). The headset's recording endpoint is 16 kHz mono and was not used. One machine, one session, normal desktop use, so some other system sounds were present.

## Capture, drift and mix test (60 s, nothing played by the tool)

| | System audio (loopback) | Microphone |
|---|---|---|
| Format | 44.1 kHz, 2 ch, float32 | 48 kHz, 2 ch, float32 |
| Packets | 6001, every 10.0 ms, no gaps over 50 ms, no wait timeouts | 6001, every 10.0 ms (p95 10.2, max 11.0) |
| Device clock vs QPC | +0.0 ppm | +2.3 ppm (0.14 ms per minute) |
| Flags | 1 discontinuity (the first packet), 0 silent, 0 timestamp errors | 1 discontinuity, 0 silent, 0 timestamp errors |
| Mixer interventions | 0 resyncs, 0 slips | 0 resyncs, 0 slips |

- First packets of the two streams started 8.3 ms apart (loopback after the microphone), and the mixer placed each by its own timestamp.
- Mixed 61.0 s, no clipping. The 44.1 kHz to 48 kHz resampling ran without incident, but its audio quality was not measured.
- AAC fragmented MP4: 1.04 MB (137 kbps). Read back OK, 2860 audio samples, 61.01 s (expected 61.01 s). Truncated to 60% and 30%: still playable, 30.7 s and 18.3 s recovered.
- **Privacy:** this test recorded 60 s of microphone audio. I deleted the output file after reading it back.

## A/V sync test (30 pulses, second run)

| Measure | Result |
|---|---|
| Pulses detected on both streams | 30 of 30 (the first 12-pulse run missed 2 flashes) |
| Audio onset after the trigger call | median 37.6 ms (range 0.5 to 42.6 ms) |
| Video onset after the trigger call | median 38.3 ms (range 22.2 to 65.6 ms) |
| Audio minus video, recorded timestamps | median -2.5 ms, mean -5.3 ms, sd 14.3 ms (min -48.8, max +14.1); negative means the sound is stamped earlier than the picture |
| First 12-pulse run | mean -6.1 ms, sd 19.0 ms, 10 pulses detected |

The offset is close to zero but is **not resolved to better than about one frame (16.7 ms)**. The video side is quantised to display frames and varies by about 43 ms; the audio side is tight (in the first run, 9 of 10 pulses landed between 34.9 and 41.1 ms; in the second the median was 37.6 ms and the latest was 42.6 ms). The audio outliers (0.5 ms in the second run, 3.9 ms in the first) is almost certainly another system sound, since the loopback peak reached 0.19 to 0.22 against my 0.15 tone.

**Timebase finding:** the frame timestamp from WGC (`SystemRelativeTime`) came out about 12 ms later than the QPC reading taken when the frame callback ran (arrival minus timestamp: median -11.9 ms; spread 10 to 24 ms across the two runs). So the frame timestamp is not the capture callback time, and it is probably a presentation or composition time. I have not established how it relates to what the audio timestamps mean. A recorder must treat the audio and video offset as something to be calibrated, not assumed.

## Findings

1. **The timestamp-placement design works.** On this machine both streams were clean, so the resync and slip code was never needed. That is untested, not proven.
2. **Both streams are stamped on the QPC timeline** (100 ns units), so one master clock is possible without sample-rate conversion between devices.
3. **Loopback never went silent here.** Because something on the system kept the headset's render stream open, loopback packets arrived continuously with no gaps and no silent flags. The documented case, where loopback delivers no packets while nothing plays, was **not** exercised. The mixer must still synthesise silence from the wall clock in that case, and that path is unverified.
4. **Clock drift looked negligible** (+2.3 ppm microphone, ~0 ppm loopback over 60 s; 2.3 ppm is 8 ms per hour). The loopback figure is probably low because it is the audio engine's own clock, not the physical headset's. Whether a Bluetooth headset clock drifts against the engine is not visible through loopback.
5. **The microphone started without a permission prompt or error**, on this machine's privacy settings.
6. **AAC in fragmented MP4 through the Sink Writer works and survives truncation.** Unlike HEVC in M2, no container workaround was needed.

## Not verified

- The one-hour soak from the M0 plan. This spike keeps every sample in memory (about 2.6 GB per hour for both streams), so it needs a streaming mixer first. Only 60 s and about 37 s were run.
- Loopback while nothing plays (finding 3), device changes mid-recording, the default device being unplugged, exclusive-mode apps, and per-process loopback.
- Audio quality: linear resampling is a placeholder. No listening or objective test was done.
- A/V sync against an external reference. The test shows the recorded timestamps agree within about one frame, not that picture and sound match what a viewer sees and hears.
- Audio and video in one file. Audio and video were captured and measured separately, never muxed together.
- Echo, noise suppression, microphone input level, 5.1 devices, 16 kHz mono devices.

## Recommended next steps

1. Build the streaming version of the mixer (ring buffers, wall-clock silence fill, device-change handling) and run the one-hour soak with real video muxed in.
2. Settle what the WGC frame timestamp means, for example by comparing it against the present time of a frame we draw ourselves, and decide how to calibrate audio against video.
3. Replace the linear resampler with a proper one (for example the Media Foundation resampler MFT) before judging audio quality.
