#pragma once

#include <windows.h>

#include <string>

namespace pellic {

struct VideoProbe {
    bool ok = false;
    int width = 0;
    int height = 0;
    double fps = 0.0;
    std::wstring codec;      // "H264", "HEVC", ... (fourcc of the video subtype)
    LONGLONG durationMs = 0;
    bool hasAudio = false;
};

// Reads container metadata with the Media Foundation source reader (loads Media Foundation;
// recorder process and tests only).
VideoProbe ProbeVideoFile(const std::wstring& path);

// Decodes a poster frame (about a third into the clip, at most one second in), scales it to fit
// maxWidth x maxHeight and writes it as a JPEG. Used by the `--video-thumb` helper process.
bool ExtractVideoPoster(const std::wstring& videoPath, const std::wstring& outJpegPath, int maxWidth, int maxHeight);

}  // namespace pellic
