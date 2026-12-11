#include "app/VideoTools.h"

#include "util/Log.h"

#include <windows.h>

#include <filesystem>
#include <string>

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
}