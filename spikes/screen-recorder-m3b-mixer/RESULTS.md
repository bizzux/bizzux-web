# M3b streaming mixer: results

Date: 2026-12-11. Code: `mixer.h` (mixer core, no OS dependencies) and `main.cpp` (tests and live soak harness). C++20, MSVC 14.44. Original code from public Microsoft API documentation.

Build (vcvars64 prompt): `cl /nologo /std:c++20 /EHsc /O2 /permissive- /DNOMINMAX /DWIN32_LEAN_AND_MEAN main.cpp /Fe:m3b.exe`
Run: `m3b test` (deterministic, no devices) and `m3b soak <seconds> <outdir> [--chaos N] [--keep]` (live devices).

## Design

- One master timeline: 48 kHz stereo, with each source placed by its packet QPC timestamp. Each source has a fixed 2 s ring buffer, so memory is bounded.
- **Output is driven by the wall clock**, not by packet arrival. Every 10 ms block is emitted once its end time plus a 250 ms margin has passed, and anything nobody wrote is silence. An idle loopback device needs no special case.
- The 250 ms margin is deliberate: a recorder has no live-latency requirement, so waiting longer is free and absorbs late packet delivery. Packets later than that are dropped and counted.
- Steps of 10 ms or more, or 4 ms or more persisting for 3 packets, resync the source at once. A backward step larger than the margin shifts that source's timeline forward, so audio is delayed rather than lost.
- Slow clock drift is corrected one sample at a time, driven by a smoothed error (1 ms threshold) so timestamp jitter does not cause nudges.
- Device recovery lives in the capture layer: it reopens on any WASAPI error, when the default device changes (polled once a second), or on a forced timer, then reconfigures the mixer source for the new format.

## Deterministic tests (fake clock, 17 scenarios, all pass)

| Scenario | Result |
|---|---|
| Exact timing: 44.1 kHz, 48 kHz, mono 16 kHz | clicks placed within 0.02 to 0.06 ms; no resyncs or slips |
| 8 s idle gap (no packets) | gap output is exactly zero; later clicks within 0.02 ms |
| +200 ppm / -150 ppm device clock, 120 s | all clicks found, max error 1.1 ms, no resyncs, ~1000 slips |
| Timestamp jitter +/-3 ms, 60 s | all clicks found, max error 2.4 ms, 3 resyncs, 128 slips |
| Timestamp jump -50 ms, +80 ms | exact placement after one resync each |
| Packets arrive 150 ms late | none dropped |
| Packets arrive 400 ms late | all dropped and counted (480,001 frames), no crash |
| Timestamp jump -500 ms (beyond margin) | all audio kept, delayed by 250 ms after the step |
| Step +16.7 ms, -12 ms, +6 ms | exact after one resync (the 6 ms case misplaces the first 3 packets, max 6 ms) |
| **Simulated 1 hour**, +100 ppm, jitter +/-1 ms | all 3599 clicks found, max error 1.17 ms, no resyncs, 17,267 slips (true drift is about 17,280 samples), 360,175 of 360,175 blocks |

The hour-long run takes 3.4 s of real time and holds memory constant.

Synthetic jitter of +/-3 ms is far worse than anything seen on real devices (M3 measured packet intervals of 10.0 ms with no jitter on loopback and 10.2 ms p95 on the microphone). The new step detector costs a little there: before the fix that scenario had 0 resyncs and 1.4 ms max error, after it has 3 resyncs and 2.4 ms.

## Live runs (real devices: Trueno U500 headset loopback at 44.1 kHz, Intel microphone array at 48 kHz)

| | 90 s with forced reopen every 20 s | 10 min, no forced events |
|---|---|---|
| Audio written / read back | 91.90 s / 91.90 s | 601.87 s / 601.88 s |
| Device reopens | 4 per device, 0 failures | none |
| Loopback packets / idle gap | 7788; one 13 s idle gap turned into silence | 58,966; one 11.1 s idle gap turned into silence |
| Microphone resyncs / slips | 0 / 0 | 0 / 68 (2.4 ppm, matching M3's +2.3 ppm) |
| Late frames | 0 | 0 |
| Process CPU | 2.5% of a core | 3.9% of a core |
| Private memory | 14.3 MB to 14.8 MB | 14.4 MB at 10 s, 15.7 MB peak, 16.3 MB at end |
| Pull lag p50 / p99 / max | 10.7 / 16.1 / 1013 ms | 10.8 / 16.7 / 1013 ms |
| AAC WriteSample p50 / p99 / max | 0.04 / 0.14 / 1.7 ms | 0.04 / 0.16 / 25.6 ms |

Both runs recorded the microphone and system audio to a temporary file. The program's own delete failed in both (see "Second live run" below for why), so I removed the leftover files by hand. No recordings remain in the scratchpad.

## Second live run (10 min, after the step fix)

| | Result |
|---|---|
| Audio written / read back | 601.20 s / 601.22 s |
| Loopback | **0 packets for the entire run.** Nothing was playing on the headset, so the device never delivered anything. The mixer emitted continuous silence for it (no resyncs, no errors). |
| Microphone | 59,994 packets, 0 resyncs, 80 slips (2.7 ppm, matching M3 and the first run), largest smoothed error 1.0 ms |
| CPU / private memory | 3.5% of a core; 14.4 MB at 10 s, 16.1 MB at end (1.7 MB growth) |
| Pull lag p50 / p99 / max | 11.0 / 16.1 / 1013.3 ms |
| AAC WriteSample max | 0.99 ms (the 25.6 ms in the first run did not repeat) |
| Output peak | 0.034 (microphone only) |

What this does and does not show:

- **The step fix was NOT exercised live.** The 16 ms timestamp step in the first soak happened on the loopback stream after it had been idle, and this run's loopback never became active. So the fix is still verified only in simulation. A run that includes idle-to-active transitions is needed (for example, a quiet tone played on a timer through the default device).
- A fully idle loopback for 10 minutes works: the mixer keeps its timeline and output length stays correct.
- **Pull lag max is 1013 ms for the third time** (1013.0, 1013.2, 1013.3), always with a 16 ms p99. A value that stable points to a fixed start-up cost, not random stalls. Not yet traced.
- **Memory grew 1.7 MB in 10 minutes**, similar to the 1.3 MB of the earlier run, about 0.15 MB a minute and fairly steady in the per-minute samples (14.6, 14.7, 14.9, 15.2, 15.5, 15.5, 15.5, 16.1, 16.1, 16.1 MB). My own statistics vectors (pull-lag and write-time samples, about 37,000 each) account for roughly 0.6 MB; the remaining ~1.1 MB is unexplained. At that rate an hour would add about 9 MB. Not proven to be a leak, but a longer run is needed.
- **Cleanup bug:** the program could not delete its own temporary file ("sharing violation", error 32) in both live runs, even after releasing my own read-back and sink-writer objects. Media Foundation keeps the file open until `MFShutdown`. The delete now runs after `MFShutdown` in `main()` and a 12 s test confirmed the file is removed.

## Third live run: 10 min with loopback going idle and active (13 transitions)

Added a `--pulse <idle s> <active s>` option that alternates 20 s with no output stream and 15 s with a silent one, so loopback goes idle then active 13 times. It plays digital silence only.

| | Result |
|---|---|
| Audio written / read back | 601.43 s / 601.45 s |
| Loopback | 48,185 packets; 15 resyncs (13 of them are the idle periods themselves), 386 slips, **7,387 late frames** |
| Largest smoothed timing error | 1.40 ms (the 16 ms step from the first soak did **not** recur) |
| Per transition | 0 to 106 slips (up to about 2 ms slewed into place); first 5 transitions each dropped about 1,056 late frames |
| Microphone | 1 resync (7 ms), 47 slips |
| CPU / memory | 3.9% of a core; private memory 14.5 MB to 16.5 MB, rising and falling (no steady climb) |
| Pull lag max / AAC write max | 1013.2 ms / 28.9 ms |
| Cleanup | temporary recording deleted by the program itself |

- **Step fix: still not confirmed live.** The step simply did not happen in this run, so the simulated tests remain the only evidence.
- **Open issue: about 22 ms of loopback audio dropped as late at some activations (NOT reproduced, not fixed).** Seen only in this run, on a 44.1 kHz headset. Re-run later with that headset disconnected (default output: 48 kHz laptop speakers), with `--trace` and the same 20 s idle / 15 s active timings, 3 activations: **0 late frames**. Packets were 480 frames, about 27 ms old on arrival, with the first one after idle flagged as a discontinuity (flags 0x1), and each activation resynced once as designed. So the cause is specific to that headset or to the audio that was playing then, and cannot be found without it.
  - The mixer only counts a frame as late when its timestamp is older than the 250 ms emit margin, so the likely causes are a stale timestamp on the first packets after idle, or a capture thread stalled for more than about 220 ms. Packet age alone cannot tell these apart (scenario 11 shows why: starved-thread packets carry correct old stamps), so I did not change the mixer on a guess.
  - What changed: the app now writes a log line for the first 3 loopback packets after any pause in delivery (frames, flags, timestamp age, late frames added, resyncs added), up to 40 lines per recording, and the spike harness has `--trace` and `--nomic`. The next recording on that headset will contain the evidence.
  - Also run on a USB headset (AB13X USB Audio, 48 kHz, default output), same 20 s / 15 s timings, 3 activations: **0 late frames, 0 slips**, 1 resync, packets 480 frames about 10 ms old, no flag on the first packet after idle. Not the same device as the earlier run (that one was 44.1 kHz), so the original cause is still unknown.
  - To close it: connect the 44.1 kHz device from the earlier run as the default output, run `m3b soak 125 <dir> --pulse 20 15 --trace --nomic`, and read the `[trace]` lines.
- The memory trace now looks like settling, not a leak: it dropped from 15.7 to 14.9 MB at 241 s and from 15.9 to 15.1 MB at 420 s.
- The 1013 ms pull-lag maximum has now appeared in four runs (1013.0 to 1013.3 ms).

## What the first live soak found

**A real defect the fake-clock tests had missed.** In the 10-minute run the loopback source produced 801 slips in a single burst (packets #19859 to #20659), with a largest smoothed timing error of 13.8 ms. The earlier 90 s run showed 263 slips on loopback the same way. Cause: a sudden timestamp step of about 16 ms, below my 20 ms resync threshold, was being slewed out at one sample per packet over about 8 seconds, so loopback audio was misplaced by up to 14 ms meanwhile. I do not know what produced the step on the device.

I reproduced it with new fake-clock scenarios (a +16.7 ms and a -12 ms step), which failed before the fix (753 and 530 slips, max error 16.7 ms and 12.0 ms) and pass after it (one resync, max error 0.03 ms). The first theory I tried, that the slips came right after the idle-gap resync, was wrong: that case already worked.

**The fix has been verified only in simulation.** The re-run did not produce the step again (loopback was idle), so it is still not known whether the device step snaps cleanly on real hardware.

## Open items

- **1013 ms maximum pull lag** appeared in both live runs (1013.0 and 1013.2 ms) with a 16.7 ms p99. The near-identical value suggests a one-off at start-up, probably because the timeline starts before the AAC writer finishes opening, but I did not verify that.
- **Memory grew 1.3 MB over the 10 minutes** (14.4 to 15.7 MB at its peak). Some of that is my own statistics vectors (about 0.6 MB). The rest is unexplained. A longer run is needed to tell a leak from settling.
- **AAC write maximum of 25.6 ms** is 2.5 audio blocks. No audio was lost, but the encoder write is on the pull thread, so a longer stall would delay emission. A separate writer thread with a queue is the safer design.
- **Not exercised on real hardware:** an actual default-device change or unplug (only the forced reopen path was run), exclusive-mode apps, per-process loopback, and sample rates other than 44.1 and 48 kHz.
- **Resampler is still linear.** Click timing is accurate, but audio quality (aliasing, high-frequency loss) was not measured.
- **Not tested with real video muxed in.** The soak wrote audio only. The one-hour test from the M0 plan was run only as a simulation.

## Recommended next steps

1. Re-run the live soak with loopback activity that includes idle-to-active transitions (a quiet tone on a timer), then a real hour, and check whether the step now snaps and whether memory settles.
2. Move the AAC write onto its own thread.
3. Replace the linear resampler, then judge audio quality.
4. Mux this audio with the M2b video path and measure A/V sync in the final file.
