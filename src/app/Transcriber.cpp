#include "app/Transcriber.h"

#include "util/Log.h"

#include <windows.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <winrt/base.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <vector>

using namespace winrt;

namespace recrec
{
    namespace
    {
        // whisper.cpp wants 16 kHz mono PCM.
        constexpr uint32_t kTranscribeRate = 16000;

        std::wstring Environment(std::wstring const& name)
        {
            wchar_t buffer[MAX_PATH * 2]{};
            auto size = GetEnvironmentVariableW(name.c_str(), buffer,
                static_cast<DWORD>(std::size(buffer)));
            return size > 0 ? std::wstring(buffer, size) : std::wstring{};
        }

        std::wstring ExecutableFolder()
        {
            wchar_t module[MAX_PATH]{};
            if (GetModuleFileNameW(nullptr, module, MAX_PATH) == 0)
                return {};
            return std::filesystem::path(module).parent_path().wstring();
        }

        std::wstring FindOnPath(std::wstring const& name)
        {
            wchar_t buffer[MAX_PATH * 2]{};
            auto length = SearchPathW(nullptr, name.c_str(), nullptr,
                static_cast<DWORD>(std::size(buffer)), buffer, nullptr);
            return length > 0 ? std::wstring(buffer, length) : std::wstring{};
        }

        std::wstring Quote(std::wstring const& value)
        {
            return L"\"" + value + L"\"";
        }

        bool RunProcess(std::wstring const& commandLine, DWORD& exitCode,
            DWORD creationFlags = 0)
        {
            STARTUPINFOW startup{};
            startup.cb = sizeof(startup);
            PROCESS_INFORMATION process{};
            std::wstring command = commandLine;
            if (!CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE,
                    CREATE_NO_WINDOW | creationFlags, nullptr, nullptr, &startup, &process))
            {
                return false;
            }

            WaitForSingleObject(process.hProcess, INFINITE);
            GetExitCodeProcess(process.hProcess, &exitCode);
            CloseHandle(process.hThread);
            CloseHandle(process.hProcess);
            return true;
        }

        std::wstring FindModel(std::filesystem::path const& folder)
        {
            std::error_code error;
            if (!std::filesystem::exists(folder, error))
                return {};

            // Prefer the models that fit this class of laptop, then any ggml.
            static wchar_t const* preferred[] = {
                L"ggml-base-q5_1.bin", L"ggml-base.bin", L"ggml-small.bin",
                L"ggml-tiny-q5_1.bin", L"ggml-tiny.bin"
            };
            for (auto name : preferred)
            {
                auto candidate = folder / name;
                if (std::filesystem::exists(candidate, error))
                    return candidate.wstring();
            }

            for (auto const& entry : std::filesystem::directory_iterator(folder, error))
            {
                if (!entry.is_regular_file(error))
                    continue;
                auto name = entry.path().filename().wstring();
                if (name.rfind(L"ggml-", 0) == 0 &&
                    entry.path().extension() == L".bin")
                {
                    return entry.path().wstring();
                }
            }
            return {};
        }

        // ------------------------------------------------------------------
        // Audio extraction
        // ------------------------------------------------------------------

        bool WriteWav(std::wstring const& path, std::vector<int16_t> const& samples,
            uint32_t rate)
        {
            std::ofstream file(std::filesystem::path(path),
                std::ios::binary | std::ios::trunc);
            if (!file)
                return false;

            auto dataSize = static_cast<uint32_t>(samples.size() * sizeof(int16_t));
            uint32_t riffSize = 36 + dataSize;
            uint32_t fmtSize = 16;
            uint16_t format = WAVE_FORMAT_PCM;
            uint16_t channels = 1;
            uint16_t bits = 16;
            uint16_t blockAlign = 2;
            uint32_t byteRate = rate * blockAlign;

            file.write("RIFF", 4);
            file.write(reinterpret_cast<char const*>(&riffSize), 4);
            file.write("WAVE", 4);
            file.write("fmt ", 4);
            file.write(reinterpret_cast<char const*>(&fmtSize), 4);
            file.write(reinterpret_cast<char const*>(&format), 2);
            file.write(reinterpret_cast<char const*>(&channels), 2);
            file.write(reinterpret_cast<char const*>(&rate), 4);
            file.write(reinterpret_cast<char const*>(&byteRate), 4);
            file.write(reinterpret_cast<char const*>(&blockAlign), 2);
            file.write(reinterpret_cast<char const*>(&bits), 2);
            file.write("data", 4);
            file.write(reinterpret_cast<char const*>(&dataSize), 4);
            if (dataSize)
                file.write(reinterpret_cast<char const*>(samples.data()), dataSize);
            return file.good();
        }

        int16_t ToInt16(float value)
        {
            auto scaled = static_cast<int>(std::lround(value * 32767.0f));
            return static_cast<int16_t>(std::clamp(scaled, -32768, 32767));
        }

        // Converts float mono samples to 16 kHz. The box filter keeps aliasing
        // in check when downsampling; the Media Foundation resampler is used
        // whenever it is available, so this is only a safety net.
        std::vector<int16_t> ResampleTo16k(std::vector<float> const& input, uint32_t rate)
        {
            std::vector<int16_t> output;
            if (input.empty() || rate == 0)
                return output;

            if (rate == kTranscribeRate)
            {
                output.reserve(input.size());
                for (auto value : input)
                    output.push_back(ToInt16(value));
                return output;
            }

            auto step = static_cast<double>(rate) / kTranscribeRate;
            auto width = std::max(1, static_cast<int>(step));
            output.reserve(static_cast<size_t>(input.size() / step) + 2);

            double position = 0;
            while (position + width < static_cast<double>(input.size()))
            {
                auto start = static_cast<size_t>(position);
                float sum = 0;
                for (int i = 0; i < width; ++i)
                    sum += input[start + static_cast<size_t>(i)];
                output.push_back(ToInt16(sum / static_cast<float>(width)));
                position += step;
            }
            return output;
        }

        // Decodes any format Media Foundation understands (MP4/MOV/AVI/AAC/MP3/
        // WAV/WMA...) to 16 kHz mono PCM. This is what makes the bundled
        // ffmpeg unnecessary.
        bool ExtractWithMediaFoundation(std::wstring const& input, std::wstring const& wave)
        {
            auto started = SUCCEEDED(MFStartup(MF_VERSION));
            auto finish = [started](bool ok)
            {
                if (started)
                    MFShutdown();
                return ok;
            };

            com_ptr<IMFSourceReader> reader;
            if (FAILED(MFCreateSourceReaderFromURL(input.c_str(), nullptr, reader.put())))
            {
                Log(L"Transcribe: Media Foundation cannot open the file");
                return finish(false);
            }

            reader->SetStreamSelection(MF_SOURCE_READER_ALL_STREAMS, FALSE);
            if (FAILED(reader->SetStreamSelection(MF_SOURCE_READER_FIRST_AUDIO_STREAM, TRUE)))
            {
                Log(L"Transcribe: the file has no audio stream");
                return finish(false);
            }

            // Ask for exactly what whisper needs; Media Foundation inserts its
            // resampler and channel mixer when the source differs.
            com_ptr<IMFMediaType> requested;
            if (FAILED(MFCreateMediaType(requested.put())))
                return finish(false);
            requested->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
            requested->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_PCM);
            requested->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
            requested->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, kTranscribeRate);
            requested->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, 1);
            if (FAILED(reader->SetCurrentMediaType(
                    MF_SOURCE_READER_FIRST_AUDIO_STREAM, nullptr, requested.get())))
            {
                Log(L"Transcribe: Media Foundation rejected the output format");
                return finish(false);
            }

            auto readFormat = [&reader](uint32_t& rate, uint32_t& channels,
                uint32_t& bits, bool& isFloat) -> bool
            {
                com_ptr<IMFMediaType> current;
                if (FAILED(reader->GetCurrentMediaType(
                        MF_SOURCE_READER_FIRST_AUDIO_STREAM, current.put())))
                    return false;
                current->GetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, &rate);
                current->GetUINT32(MF_MT_AUDIO_NUM_CHANNELS, &channels);
                current->GetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, &bits);
                GUID subtype{};
                current->GetGUID(MF_MT_SUBTYPE, &subtype);
                isFloat = subtype == MFAudioFormat_Float;
                return rate > 0 && channels > 0 && (bits == 16 || bits == 32);
            };

            uint32_t rate = 0;
            uint32_t channels = 0;
            uint32_t bits = 0;
            bool isFloat = false;
            if (!readFormat(rate, channels, bits, isFloat))
            {
                Log(L"Transcribe: unsupported audio format");
                return finish(false);
            }

            std::vector<float> mono;
            for (;;)
            {
                DWORD flags = 0;
                com_ptr<IMFSample> sample;
                if (FAILED(reader->ReadSample(MF_SOURCE_READER_FIRST_AUDIO_STREAM, 0,
                        nullptr, &flags, nullptr, sample.put())))
                {
                    Log(L"Transcribe: read failed");
                    return finish(false);
                }
                if (flags & MF_SOURCE_READERF_ENDOFSTREAM)
                    break;
                if (flags & MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED)
                {
                    if (!readFormat(rate, channels, bits, isFloat))
                        return finish(false);
                }
                if (!sample)
                    continue;

                com_ptr<IMFMediaBuffer> buffer;
                if (FAILED(sample->ConvertToContiguousBuffer(buffer.put())))
                    continue;

                BYTE* data = nullptr;
                DWORD length = 0;
                if (FAILED(buffer->Lock(&data, nullptr, &length)) || !data)
                    continue;

                if (isFloat)
                {
                    auto values = reinterpret_cast<float const*>(data);
                    auto count = length / sizeof(float) / channels;
                    mono.reserve(mono.size() + count);
                    for (size_t i = 0; i < count; ++i)
                    {
                        float sum = 0;
                        for (uint32_t channel = 0; channel < channels; ++channel)
                            sum += values[i * channels + channel];
                        mono.push_back(sum / static_cast<float>(channels));
                    }
                }
                else
                {
                    auto values = reinterpret_cast<int16_t const*>(data);
                    auto count = length / sizeof(int16_t) / channels;
                    mono.reserve(mono.size() + count);
                    for (size_t i = 0; i < count; ++i)
                    {
                        int sum = 0;
                        for (uint32_t channel = 0; channel < channels; ++channel)
                            sum += values[i * channels + channel];
                        mono.push_back(static_cast<float>(sum) /
                            (static_cast<float>(channels) * 32768.0f));
                    }
                }
                buffer->Unlock();
            }

            auto samples = ResampleTo16k(mono, rate);
            if (samples.empty())
            {
                Log(L"Transcribe: the file produced no audio");
                return finish(false);
            }

            Log(L"Transcribe: extracted " +
                std::to_wstring(samples.size() / kTranscribeRate) + L" s with Media Foundation");
            return finish(WriteWav(wave, samples, kTranscribeRate));
        }

        bool ExtractWithFfmpeg(std::wstring const& ffmpeg,
            std::wstring const& input, std::wstring const& wave)
        {
            auto command = Quote(ffmpeg) +
                L" -hide_banner -loglevel error -y -i " + Quote(input) +
                L" -vn -ac 1 -ar 16000 " + Quote(wave);
            DWORD exitCode = 1;
            return RunProcess(command, exitCode) && exitCode == 0 &&
                std::filesystem::exists(wave);
        }
    }

    std::wstring WhisperFolder()
    {
        auto local = Environment(L"LOCALAPPDATA");
        if (local.empty())
            return {};
        return (std::filesystem::path(local) / L"Recrec" / L"whisper").wstring();
    }

    TranscriptionEngine FindTranscriptionEngine()
    {
        TranscriptionEngine engine;

        auto executable = ExecutableFolder();

        // Optional: only needed for formats Media Foundation cannot decode.
        if (!executable.empty())
        {
            for (auto const& candidate : {
                std::filesystem::path(executable) / L"tools" / L"ffmpeg" / L"ffmpeg.exe",
                std::filesystem::path(executable) / L"tools" / L"ffmpeg" / L"bin" / L"ffmpeg.exe" })
            {
                std::error_code error;
                if (std::filesystem::exists(candidate, error))
                {
                    engine.ffmpeg = candidate.wstring();
                    break;
                }
            }
        }

        if (engine.ffmpeg.empty())
            engine.ffmpeg = FindOnPath(L"ffmpeg.exe");
        if (engine.ffmpeg.empty())
        {
            auto links = Environment(L"LOCALAPPDATA");
            if (!links.empty())
            {
                auto candidate = std::filesystem::path(links) /
                    L"Microsoft" / L"WinGet" / L"Links" / L"ffmpeg.exe";
                std::error_code error;
                if (std::filesystem::exists(candidate, error))
                    engine.ffmpeg = candidate.wstring();
            }
        }

        std::vector<std::filesystem::path> folders;
        auto local = WhisperFolder();
        if (!local.empty())
            folders.emplace_back(local);

        if (!executable.empty())
            folders.emplace_back(std::filesystem::path(executable) / L"assets" / L"whisper");

        std::error_code error;
        for (auto const& folder : folders)
        {
            if (!std::filesystem::exists(folder, error))
                continue;

            for (auto name : { L"whisper-cli.exe", L"main.exe" })
            {
                auto candidate = folder / name;
                if (std::filesystem::exists(candidate, error))
                {
                    engine.whisper = candidate.wstring();
                    break;
                }
            }
            if (!engine.whisper.empty())
            {
                engine.model = FindModel(folder);
                if (!engine.model.empty())
                    break;
                engine.whisper.clear();
            }
        }

        if (engine.whisper.empty())
            engine.whisper = FindOnPath(L"whisper-cli.exe");

        return engine;
    }

    bool TranscribeFile(
        TranscriptionEngine const& engine,
        std::wstring const& input,
        std::wstring const& language,
        std::wstring const& outputFolder,
        std::wstring& textPath,
        std::wstring& error)
    {
        textPath.clear();
        error.clear();

        if (!engine.IsReady())
        {
            error = L"The local transcription engine is not installed.";
            return false;
        }
        if (!std::filesystem::exists(input))
        {
            error = L"The selected file does not exist.";
            return false;
        }

        auto temporary = std::filesystem::temp_directory_path() /
            (L"recrec-transcribe-" + std::to_wstring(GetCurrentProcessId()));
        std::error_code fsError;
        std::filesystem::create_directories(temporary, fsError);

        auto wave = temporary / L"audio.wav";
        auto base = temporary / L"text";

        Log(L"Transcribe: extracting audio");
        auto extracted = ExtractWithMediaFoundation(input, wave.wstring());
        if (!extracted && !engine.ffmpeg.empty())
        {
            // Formats the Windows decoders do not handle (FLAC, OGG, Opus...)
            // when the user has ffmpeg installed.
            Log(L"Transcribe: falling back to ffmpeg");
            std::filesystem::remove(wave, fsError);
            extracted = ExtractWithFfmpeg(engine.ffmpeg, input, wave.wstring());
        }
        if (!extracted)
        {
            error = L"This file could not be decoded. Try an MP4, MOV, AVI, MP3 or WAV file.";
            std::filesystem::remove_all(temporary, fsError);
            return false;
        }

        auto whisperCommand = Quote(engine.whisper) +
            L" -m " + Quote(engine.model) +
            L" -f " + Quote(wave.wstring()) +
            L" -l " + (language == L"en" ? L"en" : L"es") +
            L" -otxt -of " + Quote(base.wstring()) + L" -nt -t 2";
        Log(L"Transcribe: running whisper");
        DWORD exitCode = 1;
        if (!RunProcess(whisperCommand, exitCode, BELOW_NORMAL_PRIORITY_CLASS) || exitCode != 0)
        {
            error = L"whisper.cpp could not transcribe this file.";
            std::filesystem::remove_all(temporary, fsError);
            return false;
        }

        auto generated = base.wstring() + L".txt";
        if (!std::filesystem::exists(generated))
        {
            error = L"whisper.cpp did not produce a text file.";
            std::filesystem::remove_all(temporary, fsError);
            return false;
        }

        auto target = std::filesystem::path(input);
        target.replace_extension(L".txt");
        if (target == std::filesystem::path(input))
            target = std::filesystem::path(input + L".txt");

        if (!outputFolder.empty())
        {
            std::error_code folderError;
            std::filesystem::create_directories(outputFolder, folderError);
            target = std::filesystem::path(outputFolder) / target.filename();
        }

        std::filesystem::copy_file(generated, target,
            std::filesystem::copy_options::overwrite_existing, fsError);
        std::filesystem::remove_all(temporary, fsError);

        if (fsError)
        {
            error = L"The text file could not be saved next to the audio.";
            return false;
        }

        textPath = target.wstring();
        Log(L"Transcribe: saved " + textPath);
        return true;
    }
}
