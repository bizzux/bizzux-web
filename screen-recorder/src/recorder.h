// Bizzux Screen Recorder: recording engine (no Qt). Windows.Graphics.Capture video, WASAPI system audio + microphone
// through a streaming mixer, H.264 + AAC into a fragmented MP4 via the Media Foundation Sink Writer.
// Original code written for Bizzux from public Microsoft API documentation.
#pragma once
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace bz {

struct MonitorInfo {
    std::wstring name;                 // device name, e.g. \\.\DISPLAY1 (matches QScreen::name())
    int left = 0, top = 0, width = 0, height = 0;   // physical pixels
    bool primary = false;
    void* handle = nullptr;            // HMONITOR
};
std::vector<MonitorInfo> ListMonitors();

struct RecordConfig {
    int monitorIndex = 0;
    bool region = false;
    int rx = 0, ry = 0, rw = 0, rh = 0;   // physical pixels, relative to the monitor's top-left corner
    int fps = 30;
    int quality = 1;                       // 0 low, 1 medium, 2 high
    bool systemAudio = true;
    bool microphone = true;
    std::wstring outputPath;
};

struct RecordStats {
    double seconds = 0;
    uint64_t videoFrames = 0, videoDropped = 0, audioBlocks = 0;
    int64_t fileBytes = 0;
    int width = 0, height = 0;
    bool hardwareEncoderRequested = false;
    std::vector<std::string> notes;        // human-readable summary lines (also written to the log)
};

class Recorder {
public:
    Recorder();
    ~Recorder();
    bool Start(const RecordConfig& cfg, std::string& error);
    void Pause();
    void Resume();
    bool Paused() const;
    bool Running() const;
    double ElapsedSeconds() const;              // recorded time, excluding pauses
    int64_t FileBytes() const;
    std::vector<std::string> Warnings() const;  // e.g. microphone unavailable
    std::string AsyncError() const;             // set if recording failed after it started
    bool Stop(std::string& error, RecordStats* stats = nullptr);
private:
    struct Impl;
    std::unique_ptr<Impl> p_;
};

std::wstring LogDirectory();
void Log(const std::string& line);

} // namespace bz
