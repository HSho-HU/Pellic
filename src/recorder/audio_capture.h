#pragma once

#include <windows.h>

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace pellic {

struct AudioDeviceInfo {
    std::wstring id;
    std::wstring name;
};

// Active microphones / capture endpoints, default first is not guaranteed (use the id "" for
// the default endpoint).
std::vector<AudioDeviceInfo> EnumerateMicrophones();

struct AudioCaptureConfig {
    bool systemAudio = false;         // WASAPI loopback of the default render endpoint
    bool microphone = false;
    std::wstring microphoneId;        // empty = default capture endpoint
};

// Captures system audio and/or a microphone through WASAPI (shared mode, the audio engine
// converts to 48 kHz stereo 16-bit) and delivers one continuous, clock-driven stream: the
// mixer produces exactly as many frames as wall-clock time demands, padding silence (loopback
// delivers nothing while the system is silent) and mixing both sources by summing.
class AudioCapture {
public:
    using Sink = std::function<void(const int16_t* stereoSamples, uint32_t frames, LONGLONG timestamp100ns)>;

    AudioCapture();
    ~AudioCapture();

    AudioCapture(const AudioCapture&) = delete;
    AudioCapture& operator=(const AudioCapture&) = delete;

    // Initializes the devices on the capture thread and starts it. `qpcStart` is the
    // QueryPerformanceCounter value that corresponds to timestamp 0. Returns the number of
    // sources that came up (0 = no audio will be produced and the thread is not running).
    int Start(const AudioCaptureConfig& config, LONGLONG qpcStart, Sink sink);
    void Stop();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace pellic
