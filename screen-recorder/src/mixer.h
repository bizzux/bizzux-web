// Bizzux Screen Recorder: streaming audio mixer core (no OS dependencies, unit-testable).
//
// Model
//   * One master timeline: 48 kHz stereo, absolute frame index = (qpc - t0) * 48000 / 1e7.
//   * Each source has a small ring buffer (2 s) indexed by absolute output frame. Capture threads Push()
//     packets (any rate, 1 or more channels) stamped with their QPC time; the packet is resampled and
//     written at the position its timestamp says.
//   * Output is driven by the wall clock, not by packet arrival: Pull(now) emits every 10 ms block whose
//     end time + margin has passed. Anything nobody wrote is silence, so an idle loopback device (which
//     delivers no packets) needs no special case.
//   * The emit margin (default 250 ms) is deliberate: a recorder has no live-latency requirement, so waiting
//     longer costs nothing and absorbs late packet delivery. Packets later than that are dropped and counted.
//   * A backward timestamp step larger than the margin would land in already-emitted output; the source's
//     timeline is shifted forward by the difference instead (audio is delayed, not lost).
//   * Steps of 10 ms or more (or 4 ms+ persisting 3 packets) resync the source at once. Smaller steady drift is corrected by nudging the
//     write position one sample at a time, driven by a smoothed error so timestamp jitter does not cause nudges.
// Memory is bounded: rings are fixed size and the output is handed to the caller block by block.
// Original code written for Bizzux.
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <mutex>
#include <vector>

class StreamingMixer {
public:
    static constexpr int kRate = 48000;
    static constexpr int kBlock = 480;           // 10 ms
    static constexpr int kRing = 96000;          // 2 s per source

    struct SrcStats {
        uint64_t packets = 0, framesIn = 0, lateFrames = 0, futureFrames = 0;
        int resyncs = 0, slips = 0, reconfigs = 0, shifts = 0; uint64_t firstSlipPkt = 0, lastSlipPkt = 0; double maxAbsEma = 0;
        double silenceMs = 0, overlapMs = 0;
    };

    explicit StreamingMixer(int64_t t0, double marginMs = 250.0) : t0_(t0), margin_(int64_t(marginMs * 10000.0)) {}

    int AddSource(int rate, int ch) {
        std::lock_guard<std::mutex> l(mu_);
        Src s; s.rate = rate; s.ch = ch; s.ring.assign(size_t(kRing) * 2, 0.f);
        srcs_.push_back(std::move(s));
        return int(srcs_.size()) - 1;
    }

    // Call after a device change: new format, forget the old position and resampler state.
    void Reconfigure(int id, int rate, int ch) {
        std::lock_guard<std::mutex> l(mu_);
        Src& s = srcs_[size_t(id)]; s.rate = rate; s.ch = ch; Reset(s); ++s.st.reconfigs;
    }

    void Push(int id, int64_t qpc100, const float* in, uint32_t frames) {
        std::lock_guard<std::mutex> l(mu_);
        Src& s = srcs_[size_t(id)];
        s.st.packets++; s.st.framesIn += frames;
        if (frames == 0) return;
        const int64_t outPos = int64_t(blocks_) * kBlock;
        const double expected = double(qpc100 - t0_) * kRate / 1e7 + double(s.offset);
        const double resync = 0.010 * kRate;          // a jump of 10 ms or more is a step, not drift: snap at once
        if (s.writePos == kUnset) s.writePos = (int64_t)std::llround(expected);
        double err = expected - double(s.writePos);
        // A smaller offset that persists for 3 packets in a row (same sign, over 4 ms) is also a step.
        if (std::fabs(err) > 0.004 * kRate && (s.stepRun == 0 || (err > 0) == s.stepPos)) { s.stepPos = err > 0; ++s.stepRun; } else s.stepRun = 0;
        const bool persistentStep = s.stepRun >= 3;
        if (err > resync || (persistentStep && err > 0)) {
            s.st.silenceMs += err * 1000.0 / kRate; s.writePos = (int64_t)std::llround(expected); Reset(s, true); ++s.st.resyncs; s.stepRun = 0;
        } else if (err < -resync || (persistentStep && err < 0)) {
            s.st.overlapMs += -err * 1000.0 / kRate; s.writePos = (int64_t)std::llround(expected); Reset(s, true); ++s.st.resyncs;
            s.stepRun = 0;
            if (s.writePos < outPos) { s.offset += outPos - s.writePos; s.writePos = outPos; ++s.st.shifts; }   // step beyond the margin
        } else {
            s.ema += 0.02 * (err - s.ema);                    // smoothed timing error, in output frames
            s.st.maxAbsEma = std::max(s.st.maxAbsEma, std::fabs(s.ema));
            const double slipThresh = 0.001 * kRate;          // 1 ms
            if (s.ema > slipThresh) { Write(s, s.lastL, s.lastR); s.ema -= 1.0; ++s.st.slips; MarkSlip(s); }       // behind: hold one sample
            else if (s.ema < -slipThresh) { --s.writePos; s.ema += 1.0; ++s.st.slips; MarkSlip(s); }                // ahead: overwrite one sample
        }
        const double ratio = double(s.rate) / kRate;          // input frames per output frame
        const int64_t n = frames;
        auto L = [&](int64_t i) { return i < 0 ? s.prevL : in[size_t(i) * s.ch]; };
        auto R = [&](int64_t i) { return i < 0 ? s.prevR : in[size_t(i) * s.ch + (s.ch > 1 ? 1 : 0)]; };
        double t = s.t;                                       // position in input frames, relative to the frame before this packet
        while (t < double(n)) {
            int64_t i = (int64_t)std::floor(t) - 1; double f = t - std::floor(t);
            int64_t j = std::min<int64_t>(i + 1, n - 1);
            Write(s, float(L(i) * (1 - f) + L(j) * f), float(R(i) * (1 - f) + R(j) * f));
            t += ratio;
        }
        s.t = t - double(n); s.prevL = L(n - 1); s.prevR = R(n - 1);
    }

    // Appends interleaved stereo int16 for every block that is due. Returns the number of blocks emitted.
    size_t Pull(int64_t now100, std::vector<int16_t>& out) {
        std::lock_guard<std::mutex> l(mu_);
        size_t emitted = 0;
        for (;;) {
            int64_t blockEnd = t0_ + (int64_t)((double(blocks_ + 1) * kBlock) * 1e7 / kRate);
            if (blockEnd + margin_ > now100) break;
            if (emitted == 0) lastLagMs_ = double(now100 - (blockEnd + margin_)) / 1e4;
            const int64_t base = int64_t(blocks_) * kBlock;
            for (int i = 0; i < kBlock; ++i) {
                float l = 0, r = 0; size_t k = size_t((base + i) % kRing) * 2;
                for (auto& s : srcs_) { l += s.ring[k]; r += s.ring[k + 1]; s.ring[k] = 0; s.ring[k + 1] = 0; }
                l = std::max(-1.f, std::min(1.f, l)); r = std::max(-1.f, std::min(1.f, r));
                if (std::fabs(l) > peak_) peak_ = std::fabs(l);
                out.push_back(int16_t(std::lround(l * 32767.f))); out.push_back(int16_t(std::lround(r * 32767.f)));
            }
            ++blocks_; ++emitted;
        }
        if (emitted) { lagSamples_.push_back(lastLagMs_); }
        return emitted;
    }

    SrcStats Stats(int id) { std::lock_guard<std::mutex> l(mu_); return srcs_[size_t(id)].st; }
    uint64_t Blocks() { std::lock_guard<std::mutex> l(mu_); return blocks_; }
    float Peak() { std::lock_guard<std::mutex> l(mu_); return peak_; }
    std::vector<double> TakeLagSamples() { std::lock_guard<std::mutex> l(mu_); auto v = std::move(lagSamples_); lagSamples_.clear(); return v; }

private:
    static constexpr int64_t kUnset = INT64_MIN;
    struct Src {
        int rate = 48000, ch = 2;
        std::vector<float> ring;
        int64_t writePos = kUnset, offset = 0; int stepRun = 0; bool stepPos = false; double t = 0, ema = 0; float prevL = 0, prevR = 0, lastL = 0, lastR = 0;
        SrcStats st;
    };
    void MarkSlip(Src& s) { if (!s.st.firstSlipPkt) s.st.firstSlipPkt = s.st.packets; s.st.lastSlipPkt = s.st.packets; }
    void Reset(Src& s, bool keepPos = false) { if (!keepPos) { s.writePos = kUnset; s.offset = 0; } s.t = 0; s.ema = 0; s.stepRun = 0; s.prevL = s.prevR = 0; }
    void Write(Src& s, float l, float r) {
        int64_t idx = s.writePos++;
        s.lastL = l; s.lastR = r;
        const int64_t outPos = int64_t(blocks_) * kBlock;
        if (idx < outPos) { ++s.st.lateFrames; return; }
        if (idx >= outPos + kRing) { ++s.st.futureFrames; return; }
        size_t k = size_t(idx % kRing) * 2; s.ring[k] = l; s.ring[k + 1] = r;
    }
    std::mutex mu_;
    int64_t t0_, margin_;
    std::vector<Src> srcs_;
    uint64_t blocks_ = 0; float peak_ = 0; double lastLagMs_ = 0; std::vector<double> lagSamples_;
};
