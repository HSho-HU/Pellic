#pragma once

#include <windows.h>

#include <cstdint>
#include <memory>
#include <string>

#include "core/record_options.h"

namespace pellic {

struct Mp4WriterConfig {
    std::wstring path;
    int width = 0;               // even
    int height = 0;              // even
    int fps = 30;
    RecordFormat codec = RecordFormat::Mp4H264;
    bool hardware = false;       // let Media Foundation use hardware encoder MFTs
    bool hasAdapterLuid = false; // run the D3D device (and so the hardware MFT) on this adapter
    uint64_t adapterLuid = 0;
    uint32_t videoBitrate = 0;   // 0 = derived from size and frame rate
    bool audio = false;          // AAC 48 kHz stereo track fed through WriteAudio
};

// Media Foundation Sink Writer producing an MP4 (H.264 or HEVC, optional AAC). Video input is
// top-down BGRA; the writer converts to the encoder's format and uses hardware transforms and a
// D3D device manager when the config asks for hardware.
class Mp4Writer {
public:
    Mp4Writer();
    ~Mp4Writer();

    Mp4Writer(const Mp4Writer&) = delete;
    Mp4Writer& operator=(const Mp4Writer&) = delete;

    bool Open(const Mp4WriterConfig& config);
    bool WriteVideo(const uint8_t* bgra, int stride, LONGLONG timestamp100ns, LONGLONG duration100ns);
    // 16-bit stereo PCM at 48 kHz.
    bool WriteAudio(const int16_t* samples, uint32_t frames, LONGLONG timestamp100ns);
    bool Finalize();
    // Video samples handed to the writer that the encoder has not finished yet; the engine
    // drops frames when a slow (software) encoder falls far behind instead of growing memory.
    int64_t VideoBacklog() const noexcept;

    const std::wstring& LastError() const noexcept;
    HRESULT LastHr() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

uint32_t DefaultVideoBitrate(int width, int height, int fps) noexcept;

}  // namespace pellic
