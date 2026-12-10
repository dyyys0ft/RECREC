#pragma once

#include <functional>
#include <string>

namespace recrec
{
    struct TranscriptionEngine
    {
        // Hex CLI (hex.com/hex.exe). Hex runs the speech model locally.
        std::wstring hex;
        // Optional. Only used for formats Media Foundation cannot decode.
        std::wstring ffmpeg;

        bool IsReady() const
        {
            return !hex.empty();
        }
    };

    // Looks for the Hex CLI without starting anything.
    TranscriptionEngine FindTranscriptionEngine();

    using TranscriptionProgress = std::function<void(std::wstring const&)>;

    // Extracts the audio, runs Hex's local speech model with word timestamps,
    // and writes a .txt plus a .json transcript next to the input.
    bool TranscribeFile(
        TranscriptionEngine const& engine,
        std::wstring const& input,
        std::wstring const& language,
        std::wstring const& outputFolder,
        TranscriptionProgress const& progress,
        std::wstring& textPath,
        std::wstring& jsonPath,
        std::wstring& error);
}