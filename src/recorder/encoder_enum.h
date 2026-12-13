#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "core/record_options.h"

namespace pellic {

// One selectable video encoder.
struct VideoEncoderInfo {
    std::wstring id;           // hardware: the MFT friendly name; software: kEncoderSoftware
    std::wstring displayName;  // shown in the encoder menu
    RecordFormat codec = RecordFormat::Mp4H264;  // Mp4H264 or Mp4Hevc
    bool hardware = false;
    bool hasAdapterLuid = false;
    uint64_t adapterLuid = 0;  // adapter the hardware MFT runs on
};

// Every H.264 / HEVC encoder Media Foundation offers: each hardware MFT (one entry per GPU
// vendor encoder, by friendly name) and the software encoder. Loads Media Foundation, so it is
// only ever called from the recorder process.
std::vector<VideoEncoderInfo> EnumerateVideoEncoders();

// Encoders usable for `codec`, hardware first.
std::vector<VideoEncoderInfo> EncodersForCodec(const std::vector<VideoEncoderInfo>& all, RecordFormat codec);

// The encoder an options.encoder string selects for `codec`: the named hardware encoder, the
// software encoder, or (empty / no longer present) the first hardware encoder, else software.
// Returns false when the codec has no encoder at all.
bool ResolveEncoder(
    const std::vector<VideoEncoderInfo>& all,
    RecordFormat codec,
    const std::wstring& choice,
    VideoEncoderInfo& out);

}  // namespace pellic
