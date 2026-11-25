#pragma once

#include <string>

namespace recrec
{
    struct TranscriptionEngine
    {
        std::wstring whisper;
        std::wstring model;
        // Optional. Only used for formats Media Foundation cannot decode.
        std::wstring ffmpeg;

        bool IsReady() const
        {
            return !whisper.empty() && !model.empty();
        }
    };

    // Folder where the optional local engine lives:
    // %LOCALAPPDATA%\Recrec\whisper
    std::wstring WhisperFolder();

    // Looks for whisper.cpp (and ffmpeg, optionally) without starting anything.
    TranscriptionEngine FindTranscriptionEngine();

    // Extracts the audio (Media Foundation, with ffmpeg as a fallback) and runs
    // whisper.cpp. The engine process only exists while this call runs.
    // Returns the path of the .txt file.
    bool TranscribeFile(
        TranscriptionEngine const& engine,
        std::wstring const& input,
        std::wstring const& language,
        std::wstring const& outputFolder,
        std::wstring& textPath,
        std::wstring& error);
}
