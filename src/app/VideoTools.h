#pragma once

#include <string>

namespace recrec
{
    // Locates ffmpeg on PATH, next to the app, or in the WinGet links folder.
    std::wstring FindFfmpeg();

    // Creates a lighter, web-friendly MP4 (max 1280x720, ~3 Mbps, fast start).
    // The input file itself is never modified.
    bool CreateWebVersion(std::wstring const& input, std::wstring const& output,
        std::wstring& error);
}