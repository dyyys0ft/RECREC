#pragma once

#include <string>

namespace recrec
{
    // Locates ffmpeg/ffprobe on PATH, next to the app, or in WinGet links.
    std::wstring FindFfmpeg();
    std::wstring FindFfprobe();

    // Creates a lighter, web-friendly MP4 (max 1280x720, ~3 Mbps, fast start).
    // The input file itself is never modified.
    bool CreateWebVersion(std::wstring const& input, std::wstring const& output,
        std::wstring& error);

    // Probes the uploaded file and returns a JSON sidecar with resolution,
    // fps, duration, bitrate, codecs, size and whether it is the web copy.
    bool ProbeVideo(std::wstring const& path, bool webOptimized,
        long long originalSize, std::string& json, std::wstring& error);
}
