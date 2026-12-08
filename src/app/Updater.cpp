#include "app/Updater.h"

#include "app/Version.h"
#include "util/Log.h"

#include <windows.h>
#include <bcrypt.h>
#include <shellapi.h>
#include <winhttp.h>

#include <algorithm>
#include <cstdio>
#include <cwctype>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <vector>

namespace recrec
{
    namespace
    {
        // GitHub Releases hosts both the installer and this manifest. The
        // manifest is uploaded last, as an asset of the newest release:
        //   https://github.com/dyyys0ft/RECREC/releases/latest/download/latest.json
        constexpr wchar_t kDefaultManifestUrl[] =
            L"https://github.com/dyyys0ft/RECREC/releases/latest/download/latest.json";

        std::wstring EnvValue(wchar_t const* name)
        {
            wchar_t buffer[1024]{};
            auto size = GetEnvironmentVariableW(
                name, buffer, static_cast<DWORD>(std::size(buffer)));
            if (size == 0 || size >= std::size(buffer))
                return {};
            return std::wstring(buffer, size);
        }

        std::wstring Utf8ToWide(std::string const& text)
        {
            if (text.empty())
                return {};
            auto length = MultiByteToWideChar(CP_UTF8, 0, text.data(),
                static_cast<int>(text.size()), nullptr, 0);
            if (length <= 0)
                return {};
            std::wstring result(static_cast<size_t>(length), L'\0');
            MultiByteToWideChar(CP_UTF8, 0, text.data(),
                static_cast<int>(text.size()), result.data(), length);
            return result;
        }

        // Tiny JSON reader: enough for our fixed manifest shape.
        std::wstring JsonString(std::wstring const& json, wchar_t const* key)
        {
            std::wstring needle = L"\"" + std::wstring(key) + L"\"";
            auto position = json.find(needle);
            if (position == std::wstring::npos)
                return {};
            position = json.find(L':', position + needle.size());
            if (position == std::wstring::npos)
                return {};
            position = json.find(L'"', position + 1);
            if (position == std::wstring::npos)
                return {};

            std::wstring result;
            for (auto i = position + 1; i < json.size(); ++i)
            {
                auto c = json[i];
                if (c == L'\\' && i + 1 < json.size())
                {
                    auto next = json[++i];
                    if (next == L'n') result.push_back(L'\n');
                    else if (next == L't') result.push_back(L'\t');
                    else if (next == L'r') result.push_back(L'\r');
                    else if (next == L'b') result.push_back(L'\b');
                    else if (next == L'f') result.push_back(L'\f');
                    else if (next == L'u' && i + 4 < json.size())
                    {
                        // PowerShell's ConvertTo-Json escapes apostrophes and
                        // other characters as \uXXXX; decode them instead of
                        // showing the literal escape in the release notes.
                        unsigned value = 0;
                        bool valid = true;
                        for (int digitIndex = 0; digitIndex < 4; ++digitIndex)
                        {
                            auto digit = json[++i];
                            if (digit >= L'0' && digit <= L'9')
                                value = value * 16 + (digit - L'0');
                            else if (digit >= L'a' && digit <= L'f')
                                value = value * 16 + (digit - L'a' + 10);
                            else if (digit >= L'A' && digit <= L'F')
                                value = value * 16 + (digit - L'A' + 10);
                            else
                            {
                                valid = false;
                                break;
                            }
                        }
                        // wchar_t is UTF-16 on Windows, so surrogate pairs can
                        // be appended one code unit at a time.
                        result.push_back(valid
                            ? static_cast<wchar_t>(value) : L'?');
                    }
                    else result.push_back(next);
                }
                else if (c == L'"')
                {
                    break;
                }
                else
                {
                    result.push_back(c);
                }
            }
            return result;
        }

        long long JsonNumber(std::wstring const& json, wchar_t const* key)
        {
            std::wstring needle = L"\"" + std::wstring(key) + L"\"";
            auto position = json.find(needle);
            if (position == std::wstring::npos)
                return 0;
            position = json.find(L':', position + needle.size());
            if (position == std::wstring::npos)
                return 0;
            ++position;
            while (position < json.size() &&
                (json[position] == L' ' || json[position] == L'\t'))
                ++position;

            long long value = 0;
            while (position < json.size() &&
                json[position] >= L'0' && json[position] <= L'9')
            {
                value = value * 10 + (json[position] - L'0');
                ++position;
            }
            return value;
        }

        std::string Utf8FromWide(std::wstring const& text)
        {
            if (text.empty())
                return {};
            auto length = WideCharToMultiByte(CP_UTF8, 0, text.data(),
                static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
            if (length <= 0)
                return {};
            std::string result(static_cast<size_t>(length), '\0');
            WideCharToMultiByte(CP_UTF8, 0, text.data(),
                static_cast<int>(text.size()), result.data(), length, nullptr, nullptr);
            return result;
        }

        struct HttpHandle
        {
            HINTERNET Value = nullptr;
            ~HttpHandle()
            {
                if (Value)
                    WinHttpCloseHandle(Value);
            }
        };

        std::wstring Sha256Hex(std::vector<unsigned char> const& digest)
        {
            static wchar_t const hex[] = L"0123456789abcdef";
            std::wstring result;
            result.reserve(digest.size() * 2);
            for (auto byte : digest)
            {
                result.push_back(hex[(byte >> 4) & 0x0F]);
                result.push_back(hex[byte & 0x0F]);
            }
            return result;
        }

        // GET a URL into a file (when destination is not empty) or into a
        // small text body. Optionally verifies the SHA-256 of the payload.
        bool HttpGet(
            std::wstring const& url,
            std::wstring const& destination,
            long long expectedSize,
            std::wstring const& expectedSha,
            std::function<void(int)> const& progress,
            std::wstring& error,
            std::wstring* body)
        {
            URL_COMPONENTS parts{};
            parts.dwStructSize = sizeof(parts);
            parts.dwSchemeLength = static_cast<DWORD>(-1);
            parts.dwHostNameLength = static_cast<DWORD>(-1);
            parts.dwUrlPathLength = static_cast<DWORD>(-1);
            parts.dwExtraInfoLength = static_cast<DWORD>(-1);
            if (!WinHttpCrackUrl(url.c_str(), 0, 0, &parts) ||
                !parts.lpszHostName || !parts.lpszUrlPath)
            {
                error = L"Invalid update URL.";
                return false;
            }

            std::wstring host(parts.lpszHostName, parts.dwHostNameLength);
            std::wstring path(parts.lpszUrlPath, parts.dwUrlPathLength);
            if (parts.lpszExtraInfo && parts.dwExtraInfoLength > 0)
                path.append(parts.lpszExtraInfo, parts.dwExtraInfoLength);

            HttpHandle session;
            session.Value = WinHttpOpen(
                L"recrec-updater/" RECREC_VERSION_WIDE,
                WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
            if (!session.Value)
            {
                error = L"Could not initialize the HTTP client.";
                return false;
            }
            WinHttpSetTimeouts(session.Value, 8000, 8000, 15000, 30000);

            HttpHandle connect;
            connect.Value = WinHttpConnect(session.Value, host.c_str(), parts.nPort, 0);
            if (!connect.Value)
            {
                error = L"Could not connect to the update server.";
                return false;
            }

            auto secure = parts.nScheme == INTERNET_SCHEME_HTTPS;
            HttpHandle request;
            request.Value = WinHttpOpenRequest(
                connect.Value, L"GET", path.c_str(), nullptr,
                WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                secure ? WINHTTP_FLAG_SECURE : 0);
            if (!request.Value)
            {
                error = L"Could not create the HTTP request.";
                return false;
            }

            DWORD policy = WINHTTP_OPTION_REDIRECT_POLICY_DISALLOW_HTTPS_TO_HTTP;
            WinHttpSetOption(request.Value, WINHTTP_OPTION_REDIRECT_POLICY,
                &policy, sizeof(policy));

            if (!WinHttpSendRequest(request.Value,
                    WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                    WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
                !WinHttpReceiveResponse(request.Value, nullptr))
            {
                error = L"Could not reach the update server.";
                return false;
            }

            DWORD status = 0;
            DWORD statusSize = sizeof(status);
            WinHttpQueryHeaders(request.Value,
                WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                WINHTTP_HEADER_NAME_BY_INDEX, &status, &statusSize,
                WINHTTP_NO_HEADER_INDEX);
            if (status != 200)
            {
                error = L"Update server returned HTTP " + std::to_wstring(status) + L".";
                return false;
            }

            std::ofstream file;
            if (!destination.empty())
            {
                std::error_code fsError;
                std::filesystem::create_directories(
                    std::filesystem::path(destination).parent_path(), fsError);
                DeleteFileW(destination.c_str());
                file.open(std::filesystem::path(destination),
                    std::ios::binary | std::ios::trunc);
                if (!file)
                {
                    error = L"Could not create the downloaded file.";
                    return false;
                }
            }

            BCRYPT_ALG_HANDLE algorithm = nullptr;
            BCRYPT_HASH_HANDLE hash = nullptr;
            std::vector<unsigned char> hashObject;
            bool hashing = !expectedSha.empty();
            if (hashing)
            {
                if (FAILED(BCryptOpenAlgorithmProvider(
                        &algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, 0)))
                {
                    error = L"Could not initialize SHA-256.";
                    return false;
                }
                DWORD objectSize = 0;
                DWORD written = 0;
                BCryptGetProperty(algorithm, BCRYPT_OBJECT_LENGTH,
                    reinterpret_cast<PUCHAR>(&objectSize), sizeof(objectSize),
                    &written, 0);
                hashObject.resize(objectSize);
                if (FAILED(BCryptCreateHash(algorithm, &hash,
                        hashObject.data(), objectSize, nullptr, 0, 0)))
                {
                    BCryptCloseAlgorithmProvider(algorithm, 0);
                    error = L"Could not initialize SHA-256.";
                    return false;
                }
            }

            std::vector<char> buffer(64 * 1024);
            std::string text;
            long long received = 0;
            bool ok = true;
            for (;;)
            {
                DWORD available = 0;
                if (!WinHttpQueryDataAvailable(request.Value, &available))
                {
                    error = L"Could not read the update.";
                    ok = false;
                    break;
                }
                if (available == 0)
                    break;

                DWORD toRead = static_cast<DWORD>(
                    std::min<size_t>(available, buffer.size()));
                DWORD read = 0;
                if (!WinHttpReadData(request.Value, buffer.data(), toRead, &read))
                {
                    error = L"Could not read the update.";
                    ok = false;
                    break;
                }
                if (read == 0)
                    break;

                if (file)
                    file.write(buffer.data(), read);
                if (body)
                {
                    if (text.size() + read > 256 * 1024)
                    {
                        error = L"The update manifest is too large.";
                        ok = false;
                        break;
                    }
                    text.append(buffer.data(), read);
                }
                if (hash)
                    BCryptHashData(hash, reinterpret_cast<PUCHAR>(buffer.data()), read, 0);

                received += read;
                if (progress && expectedSize > 0)
                {
                    auto percent = static_cast<int>(std::min(
                        100LL, received * 100 / expectedSize));
                    progress(percent);
                }
            }

            std::wstring actualSha;
            if (file.is_open())
                file.close();
            if (hashing)
            {
                unsigned char digest[32]{};
                if (ok && SUCCEEDED(BCryptFinishHash(hash, digest, sizeof(digest), 0)))
                    actualSha = Sha256Hex(std::vector<unsigned char>(digest, digest + 32));
                BCryptDestroyHash(hash);
                BCryptCloseAlgorithmProvider(algorithm, 0);
            }

            if (ok && body)
                *body = Utf8ToWide(text);

            if (!ok)
            {
                if (!destination.empty())
                    DeleteFileW(destination.c_str());
                return false;
            }

            if (hashing)
            {
                auto expected = expectedSha;
                std::transform(expected.begin(), expected.end(), expected.begin(),
                    [](wchar_t c) { return static_cast<wchar_t>(towlower(c)); });
                if (actualSha != expected)
                {
                    Log(L"Update: SHA-256 mismatch (got " + actualSha + L")");
                    if (!destination.empty())
                        DeleteFileW(destination.c_str());
                    error = L"The downloaded update is corrupted (SHA-256 mismatch).";
                    return false;
                }
            }

            return true;
        }

        std::vector<int> VersionParts(std::wstring const& version)
        {
            std::vector<int> parts;
            int value = -1;
            for (auto c : version)
            {
                if (c >= L'0' && c <= L'9')
                {
                    if (value < 0)
                        value = 0;
                    value = value * 10 + (c - L'0');
                }
                else if (c == L'.')
                {
                    parts.push_back(value < 0 ? 0 : value);
                    value = -1;
                }
                else
                {
                    break;
                }
            }
            if (value >= 0)
                parts.push_back(value);
            return parts;
        }
    }

    std::wstring Updater::CurrentVersion()
    {
        return RECREC_VERSION_WIDE;
    }

    std::wstring Updater::ManifestUrl()
    {
        auto override = EnvValue(L"RECREC_UPDATE_URL");
        if (!override.empty())
            return override;
        return kDefaultManifestUrl;
    }

    bool Updater::IsNewer(std::wstring const& remote, std::wstring const& local)
    {
        auto a = VersionParts(remote);
        auto b = VersionParts(local);
        auto count = std::max(a.size(), b.size());
        a.resize(count, 0);
        b.resize(count, 0);
        return a > b;
    }

    bool Updater::DryRunEnabled()
    {
        wchar_t value[8]{};
        auto size = GetEnvironmentVariableW(L"RECREC_UPDATE_DRYRUN", value, 8);
        return size == 1 && value[0] == L'1';
    }

    bool Updater::FetchManifest(
        std::wstring const& url,
        UpdateManifest& manifest,
        std::wstring& error)
    {
        std::wstring body;
        if (!HttpGet(url, {}, 0, {}, nullptr, error, &body))
            return false;

        manifest.version = JsonString(body, L"version");
        manifest.url = JsonString(body, L"url");
        manifest.sha256 = JsonString(body, L"sha256");
        manifest.notes = JsonString(body, L"notes");
        manifest.size = JsonNumber(body, L"size");

        if (manifest.version.empty() || manifest.url.empty())
        {
            error = L"Invalid update manifest.";
            return false;
        }
        return true;
    }

    std::wstring Updater::TempInstallerPath(UpdateManifest const& manifest)
    {
        wchar_t temp[MAX_PATH]{};
        if (!GetTempPathW(MAX_PATH, temp))
            return {};

        std::wstring name = L"recrec-update-";
        for (auto c : manifest.version)
        {
            if ((c >= L'0' && c <= L'9') || (c >= L'a' && c <= L'z') ||
                (c >= L'A' && c <= L'Z') || c == L'.')
                name.push_back(c);
            else
                name.push_back(L'_');
        }
        name += L".exe";
        return (std::filesystem::path(temp) / name).wstring();
    }

    bool Updater::Download(
        UpdateManifest const& manifest,
        std::wstring const& destination,
        std::function<void(int)> const& progress,
        std::wstring& error)
    {
        if (!HttpGet(manifest.url, destination, manifest.size,
                manifest.sha256, progress, error, nullptr))
            return false;

        std::error_code fsError;
        auto size = std::filesystem::file_size(destination, fsError);
        Log(L"Update: downloaded " + destination + L" (" +
            std::to_wstring(size) + L" bytes)");
        return true;
    }

    bool Updater::LaunchInstaller(
        std::wstring const& installerPath,
        std::wstring& error)
    {
        std::error_code fsError;
        if (installerPath.empty() || !std::filesystem::exists(installerPath, fsError))
        {
            error = L"The update installer was not found.";
            return false;
        }

        // Inno Setup aborts if the app still holds its AppMutex. Launch a tiny
        // waiter that starts the installer only after this process exits.
        wchar_t temp[MAX_PATH]{};
        if (!GetTempPathW(MAX_PATH, temp))
        {
            error = L"Could not locate the temporary folder.";
            return false;
        }
        auto scriptPath = (std::filesystem::path(temp) /
            L"recrec-update-launch.cmd").wstring();
        auto pid = std::to_wstring(GetCurrentProcessId());

        std::wstring script =
            L"@echo off\r\n"
            L":wait\r\n"
            L"tasklist /FI \"PID eq " + pid + L"\" | find \"" + pid + L"\" >nul\r\n"
            L"if not errorlevel 1 (\r\n"
            L"  timeout /t 1 /nobreak >nul\r\n"
            L"  goto wait\r\n"
            L")\r\n"
            L"start \"\" \"" + installerPath +
            L"\" /VERYSILENT /SUPPRESSMSGBOXES /NORESTART /CLOSEAPPLICATIONS\r\n"
            L"del \"%~f0\"\r\n";

        auto utf8 = Utf8FromWide(script);
        std::ofstream file(std::filesystem::path(scriptPath),
            std::ios::binary | std::ios::trunc);
        if (!file)
        {
            error = L"Could not create the update launcher.";
            return false;
        }
        file.write(utf8.data(), static_cast<std::streamsize>(utf8.size()));
        file.close();

        auto parameters = L"/c \"" + scriptPath + L"\"";
        auto result = ShellExecuteW(nullptr, L"open", L"cmd.exe",
            parameters.c_str(), nullptr, SW_HIDE);
        if (reinterpret_cast<INT_PTR>(result) <= 32)
        {
            error = L"Could not start the update launcher.";
            return false;
        }
        return true;
    }
}
