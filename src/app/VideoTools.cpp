#include "app/VideoTools.h"

#include "util/Log.h"

#include <windows.h>
#include <winrt/Windows.Data.Json.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/base.h>

#include <cstdlib>
#include <cwchar>
#include <filesystem>
#include <string>

using namespace winrt::Windows::Data::Json;

namespace recrec
{
    namespace
    {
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

        bool RunProcess(std::wstring const& commandLine, DWORD& exitCode)
        {
            STARTUPINFOW startup{};
            startup.cb = sizeof(startup);
            PROCESS_INFORMATION process{};
            std::wstring command = commandLine;
            if (!CreateProcessW(nullptr, command.data(), nullptr, nullptr,
                    FALSE, CREATE_NO_WINDOW | BELOW_NORMAL_PRIORITY_CLASS,
                    nullptr, nullptr, &startup, &process))
                return false;

            WaitForSingleObject(process.hProcess, INFINITE);
            GetExitCodeProcess(process.hProcess, &exitCode);
            CloseHandle(process.hThread);
            CloseHandle(process.hProcess);
            return true;
        }

        bool RunProcessCapture(std::wstring const& commandLine,
            std::string& output, DWORD& exitCode)
        {
            SECURITY_ATTRIBUTES attributes{};
            attributes.nLength = sizeof(attributes);
            attributes.bInheritHandle = TRUE;

            HANDLE readPipe = nullptr;
            HANDLE writePipe = nullptr;
            if (!CreatePipe(&readPipe, &writePipe, &attributes, 0) ||
                !SetHandleInformation(readPipe, HANDLE_FLAG_INHERIT, 0))
            {
                if (readPipe)
                    CloseHandle(readPipe);
                if (writePipe)
                    CloseHandle(writePipe);
                return false;
            }

            STARTUPINFOW startup{};
            startup.cb = sizeof(startup);
            startup.dwFlags = STARTF_USESTDHANDLES;
            startup.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
            startup.hStdOutput = writePipe;
            startup.hStdError = writePipe;

            PROCESS_INFORMATION process{};
            std::wstring command = commandLine;
            auto started = CreateProcessW(nullptr, command.data(), nullptr,
                nullptr, TRUE, CREATE_NO_WINDOW | BELOW_NORMAL_PRIORITY_CLASS,
                nullptr, nullptr, &startup, &process);
            CloseHandle(writePipe);
            if (!started)
            {
                CloseHandle(readPipe);
                return false;
            }

            char buffer[4096];
            for (;;)
            {
                DWORD read = 0;
                if (!ReadFile(readPipe, buffer, sizeof(buffer), &read, nullptr) ||
                    read == 0)
                    break;
                output.append(buffer, read);
            }

            WaitForSingleObject(process.hProcess, INFINITE);
            GetExitCodeProcess(process.hProcess, &exitCode);
            CloseHandle(process.hThread);
            CloseHandle(process.hProcess);
            CloseHandle(readPipe);
            return true;
        }

        double Rate(std::wstring const& value)
        {
            auto slash = value.find(L'/');
            if (slash == std::wstring::npos)
                return _wtof(value.c_str());
            auto numerator = _wtof(value.substr(0, slash).c_str());
            auto denominator = _wtof(value.substr(slash + 1).c_str());
            return denominator > 0 ? numerator / denominator : 0;
        }
    }

    std::wstring FindFfmpeg()
    {
        auto executable = ExecutableFolder();
        if (!executable.empty())
        {
            for (auto const& candidate : {
                std::filesystem::path(executable) / L"tools" / L"ffmpeg" /
                    L"ffmpeg.exe",
                std::filesystem::path(executable) / L"tools" / L"ffmpeg" /
                    L"bin" / L"ffmpeg.exe" })
            {
                std::error_code error;
                if (std::filesystem::exists(candidate, error))
                    return candidate.wstring();
            }
        }

        auto found = FindOnPath(L"ffmpeg.exe");
        if (!found.empty())
            return found;

        auto local = Environment(L"LOCALAPPDATA");
        if (!local.empty())
        {
            auto candidate = std::filesystem::path(local) / L"Microsoft" /
                L"WinGet" / L"Links" / L"ffmpeg.exe";
            std::error_code error;
            if (std::filesystem::exists(candidate, error))
                return candidate.wstring();
        }
        return {};
    }

    std::wstring FindFfprobe()
    {
        auto ffmpeg = FindFfmpeg();
        if (!ffmpeg.empty())
        {
            auto candidate = std::filesystem::path(ffmpeg).parent_path() /
                L"ffprobe.exe";
            std::error_code error;
            if (std::filesystem::exists(candidate, error))
                return candidate.wstring();
        }
        return FindOnPath(L"ffprobe.exe");
    }

    bool CreateWebVersion(std::wstring const& input,
        std::wstring const& output, std::wstring& error)
    {
        error.clear();
        auto ffmpeg = FindFfmpeg();
        if (ffmpeg.empty())
        {
            error = L"ffmpeg no está instalado";
            return false;
        }

        std::error_code fsError;
        std::filesystem::remove(output, fsError);

        auto command = Quote(ffmpeg) +
            L" -hide_banner -loglevel error -y -i " + Quote(input) +
            L" -map 0:v:0 -map 0:a? " +
            L"-vf \"scale=1280:720:force_original_aspect_ratio=decrease\" " +
            L"-c:v libx264 -preset veryfast -crf 26 -maxrate 3M "
            L"-bufsize 6M -c:a aac -b:a 128k -movflags +faststart " +
            Quote(output);

        Log(L"Web version: running ffmpeg");
        Log(L"Web version command: " + command);
        DWORD exitCode = 1;
        if (!RunProcess(command, exitCode) || exitCode != 0)
        {
            error = L"ffmpeg no pudo crear la versión web (código " +
                std::to_wstring(exitCode) + L")";
            std::filesystem::remove(output, fsError);
            return false;
        }

        if (!std::filesystem::exists(output, fsError))
        {
            error = L"ffmpeg no produjo el archivo web";
            return false;
        }

        Log(L"Web version: saved " + output);
        return true;
    }

    bool ProbeVideo(std::wstring const& path, bool webOptimized,
        long long originalSize, std::string& json, std::wstring& error)
    {
        error.clear();
        json.clear();
        auto ffprobe = FindFfprobe();
        if (ffprobe.empty())
        {
            error = L"ffprobe no está instalado";
            return false;
        }

        auto command = Quote(ffprobe) + L" -v error -print_format json "
            L"-show_format -show_streams " + Quote(path);
        std::string output;
        DWORD exitCode = 1;
        if (!RunProcessCapture(command, output, exitCode) || exitCode != 0)
        {
            error = L"ffprobe no pudo leer el vídeo";
            return false;
        }

        try
        {
            auto root = JsonObject::Parse(winrt::to_hstring(output));
            auto format = root.GetNamedObject(L"format");
            double duration = 0;
            double bitrate = 0;
            double size = 0;
            if (format.HasKey(L"duration"))
                duration = _wtof(
                    format.GetNamedString(L"duration").c_str());
            if (format.HasKey(L"bit_rate"))
                bitrate = _wtof(
                    format.GetNamedString(L"bit_rate").c_str());
            if (format.HasKey(L"size"))
                size = _wtof(format.GetNamedString(L"size").c_str());

            int width = 0;
            int height = 0;
            double fps = 0;
            std::wstring videoCodec;
            std::wstring audioCodec;
            auto streams = root.GetNamedArray(L"streams");
            for (uint32_t i = 0; i < streams.Size(); ++i)
            {
                auto stream = streams.GetObjectAt(i);
                std::wstring type;
                if (stream.HasKey(L"codec_type"))
                    type = stream.GetNamedString(L"codec_type").c_str();
                if (type == L"video" && width == 0)
                {
                    width = static_cast<int>(
                        stream.GetNamedNumber(L"width", 0));
                    height = static_cast<int>(
                        stream.GetNamedNumber(L"height", 0));
                    if (stream.HasKey(L"r_frame_rate"))
                        fps = Rate(stream.GetNamedString(
                            L"r_frame_rate").c_str());
                    if (fps == 0 && stream.HasKey(L"avg_frame_rate"))
                        fps = Rate(stream.GetNamedString(
                            L"avg_frame_rate").c_str());
                    if (stream.HasKey(L"codec_name"))
                        videoCodec = stream.GetNamedString(
                            L"codec_name").c_str();
                }
                else if (type == L"audio" && audioCodec.empty())
                {
                    if (stream.HasKey(L"codec_name"))
                        audioCodec = stream.GetNamedString(
                            L"codec_name").c_str();
                }
            }

            if (width <= 0 || height <= 0)
            {
                error = L"ffprobe no encontró una pista de vídeo";
                return false;
            }
            if (size <= 0)
            {
                std::error_code fsError;
                auto fileSize = std::filesystem::file_size(path, fsError);
                if (!fsError)
                    size = static_cast<double>(fileSize);
            }

            JsonObject meta;
            meta.SetNamedValue(L"version",
                JsonValue::CreateNumberValue(1));
            meta.SetNamedValue(L"width",
                JsonValue::CreateNumberValue(width));
            meta.SetNamedValue(L"height",
                JsonValue::CreateNumberValue(height));
            meta.SetNamedValue(L"fps",
                JsonValue::CreateNumberValue(fps));
            meta.SetNamedValue(L"durationMs",
                JsonValue::CreateNumberValue(duration * 1000.0));
            meta.SetNamedValue(L"bitrate",
                JsonValue::CreateNumberValue(bitrate));
            meta.SetNamedValue(L"size",
                JsonValue::CreateNumberValue(size));
            meta.SetNamedValue(L"videoCodec",
                JsonValue::CreateStringValue(winrt::hstring(videoCodec)));
            meta.SetNamedValue(L"audioCodec",
                JsonValue::CreateStringValue(winrt::hstring(audioCodec)));
            meta.SetNamedValue(L"webOptimized",
                JsonValue::CreateBooleanValue(webOptimized));
            meta.SetNamedValue(L"originalSize",
                JsonValue::CreateNumberValue(
                    static_cast<double>(originalSize)));
            json = winrt::to_string(meta.Stringify());
            return true;
        }
        catch (...)
        {
            error = L"ffprobe devolvió datos inválidos";
            return false;
        }
    }
}
