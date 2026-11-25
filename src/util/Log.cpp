#include "util/Log.h"

#include <windows.h>
#include <shlobj.h>

#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>

namespace recrec
{
    namespace
    {
        std::mutex g_mutex;

        std::wstring LogPath()
        {
            PWSTR raw = nullptr;
            std::wstring base = L".";
            if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &raw)) && raw)
            {
                base = raw;
                CoTaskMemFree(raw);
            }
            return base + L"\\Recrec\\recrec.log";
        }

        std::string Utf8(std::wstring const& text)
        {
            if (text.empty())
                return {};

            auto size = WideCharToMultiByte(
                CP_UTF8, 0, text.data(), static_cast<int>(text.size()),
                nullptr, 0, nullptr, nullptr);
            std::string result(static_cast<size_t>(size), '\0');
            WideCharToMultiByte(
                CP_UTF8, 0, text.data(), static_cast<int>(text.size()),
                result.data(), size, nullptr, nullptr);
            return result;
        }
    }

    void Log(std::wstring const& message)
    {
        std::lock_guard lock(g_mutex);
        auto path = LogPath();
        std::filesystem::create_directories(std::filesystem::path(path).parent_path());

        SYSTEMTIME time{};
        GetLocalTime(&time);
        wchar_t stamp[32]{};
        swprintf_s(stamp, L"%02u:%02u:%02u.%03u ", time.wHour, time.wMinute,
            time.wSecond, time.wMilliseconds);

        std::ofstream stream(std::filesystem::path(path), std::ios::app | std::ios::binary);
        auto line = Utf8(std::wstring(stamp) + message + L"\r\n");
        stream.write(line.data(), static_cast<std::streamsize>(line.size()));
    }
}
