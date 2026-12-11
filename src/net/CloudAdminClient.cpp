#include "net/CloudAdminClient.h"
#include "util/Log.h"

#include <windows.h>
#include <winhttp.h>
#include <winrt/Windows.Data.Json.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/base.h>

#include <string>

using namespace winrt::Windows::Data::Json;

namespace recrec
{
    namespace
    {
        struct HttpHandle
        {
            HINTERNET value = nullptr;
            HttpHandle() = default;
            explicit HttpHandle(HINTERNET handle) : value(handle) {}
            HttpHandle(HttpHandle const&) = delete;
            HttpHandle& operator=(HttpHandle const&) = delete;
            ~HttpHandle()
            {
                if (value)
                    WinHttpCloseHandle(value);
            }
        };

        struct HttpResponse
        {
            DWORD status = 0;
            std::string body;
            std::wstring setCookie;
        };

        std::wstring Wide(std::string const& text)
        {
            if (text.empty())
                return {};
            auto size = MultiByteToWideChar(CP_UTF8, 0, text.c_str(),
                static_cast<int>(text.size()), nullptr, 0);
            std::wstring out(static_cast<size_t>(size), L'\0');
            MultiByteToWideChar(CP_UTF8, 0, text.c_str(),
                static_cast<int>(text.size()), out.data(), size);
            return out;
        }

        std::string Narrow(std::wstring const& text)
        {
            if (text.empty())
                return {};
            auto size = WideCharToMultiByte(CP_UTF8, 0, text.c_str(),
                static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
            std::string out(static_cast<size_t>(size), '\0');
            WideCharToMultiByte(CP_UTF8, 0, text.c_str(),
                static_cast<int>(text.size()), out.data(), size, nullptr,
                nullptr);
            return out;
        }

        std::wstring TrimSlash(std::wstring value)
        {
            while (!value.empty() && (value.back() == L'/' || value.back() == L'\\'))
                value.pop_back();
            return value;
        }

        std::wstring HttpErrorText(wchar_t const* step)
        {
            return std::wstring(step) + L" (código " +
                std::to_wstring(GetLastError()) + L")";
        }

        std::string UrlEncode(std::string const& value)
        {
            static char const* digits = "0123456789ABCDEF";
            std::string out;
            for (unsigned char c : value)
            {
                if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                    (c >= '0' && c <= '9') || c == '-' || c == '_' ||
                    c == '.' || c == '~')
                {
                    out.push_back(static_cast<char>(c));
                }
                else
                {
                    out.push_back('%');
                    out.push_back(digits[c >> 4]);
                    out.push_back(digits[c & 0x0F]);
                }
            }
            return out;
        }

        bool HttpRequest(std::wstring const& method, std::wstring const& url,
            std::wstring const& headers, std::string const& body,
            HttpResponse& response, std::wstring& error)
        {
            URL_COMPONENTS components{};
            components.dwStructSize = sizeof(components);
            components.dwSchemeLength = static_cast<DWORD>(-1);
            components.dwHostNameLength = static_cast<DWORD>(-1);
            components.dwUrlPathLength = static_cast<DWORD>(-1);
            components.dwExtraInfoLength = static_cast<DWORD>(-1);
            if (!WinHttpCrackUrl(url.c_str(), 0, 0, &components))
            {
                error = HttpErrorText(L"No se pudo interpretar la URL del panel");
                return false;
            }

            std::wstring host(components.lpszHostName,
                components.dwHostNameLength);
            std::wstring path(components.lpszUrlPath,
                components.dwUrlPathLength);
            if (components.lpszExtraInfo && components.dwExtraInfoLength)
                path.append(components.lpszExtraInfo,
                    components.dwExtraInfoLength);
            if (path.empty())
                path = L"/";

            HttpHandle session(WinHttpOpen(L"recrec/1.0",
                WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME,
                WINHTTP_NO_PROXY_BYPASS, 0));
            if (!session.value)
            {
                error = HttpErrorText(L"No se pudo iniciar WinHTTP");
                return false;
            }
            WinHttpSetTimeouts(session.value, 15000, 15000, 30000, 30000);

            HttpHandle connection(WinHttpConnect(session.value, host.c_str(),
                components.nPort, 0));
            if (!connection.value)
            {
                error = HttpErrorText(L"No se pudo conectar con el panel");
                return false;
            }

            DWORD flags = components.nScheme == INTERNET_SCHEME_HTTPS
                ? WINHTTP_FLAG_SECURE : 0;
            HttpHandle request(WinHttpOpenRequest(connection.value,
                method.c_str(), path.c_str(), nullptr, WINHTTP_NO_REFERER,
                WINHTTP_DEFAULT_ACCEPT_TYPES, flags));
            if (!request.value)
            {
                error = HttpErrorText(L"No se pudo crear la petición");
                return false;
            }

            // The login endpoint answers 302 with the session cookie. Keep the
            // redirect disabled so the Set-Cookie header is the one we read.
            DWORD redirectPolicy = WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
            WinHttpSetOption(request.value, WINHTTP_OPTION_REDIRECT_POLICY,
                &redirectPolicy, sizeof(redirectPolicy));

            std::wstring allHeaders =
                L"User-Agent: recrec/1.0\r\nAccept: application/json\r\n" +
                headers;
            void* data = body.empty()
                ? WINHTTP_NO_REQUEST_DATA
                : const_cast<char*>(body.data());
            if (!WinHttpSendRequest(request.value, allHeaders.c_str(),
                    static_cast<DWORD>(-1), data,
                    static_cast<DWORD>(body.size()),
                    static_cast<DWORD>(body.size()), 0))
            {
                error = HttpErrorText(L"No se pudo enviar la petición");
                return false;
            }

            if (!WinHttpReceiveResponse(request.value, nullptr))
            {
                error = HttpErrorText(L"No se recibió respuesta del panel");
                return false;
            }

            DWORD status = 0;
            DWORD statusSize = sizeof(status);
            if (!WinHttpQueryHeaders(request.value,
                    WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                    WINHTTP_HEADER_NAME_BY_INDEX, &status, &statusSize,
                    WINHTTP_NO_HEADER_INDEX))
            {
                error = HttpErrorText(L"No se pudo leer el estado HTTP");
                return false;
            }
            response.status = status;

            wchar_t cookie[4096]{};
            DWORD cookieSize = sizeof(cookie);
            if (WinHttpQueryHeaders(request.value, WINHTTP_QUERY_SET_COOKIE,
                    WINHTTP_HEADER_NAME_BY_INDEX, cookie, &cookieSize,
                    WINHTTP_NO_HEADER_INDEX))
                response.setCookie.assign(cookie);

            for (;;)
            {
                DWORD available = 0;
                if (!WinHttpQueryDataAvailable(request.value, &available) ||
                    available == 0)
                    break;
                std::string chunk(available, '\0');
                DWORD read = 0;
                if (!WinHttpReadData(request.value, chunk.data(), available,
                        &read) || read == 0)
                    break;
                response.body.append(chunk.data(), read);
            }
            return true;
        }

        std::wstring SessionCookie(std::wstring const& setCookie)
        {
            auto start = setCookie.find(L"recrec_admin=");
            if (start == std::wstring::npos)
                return {};
            auto end = setCookie.find(L';', start);
            auto cookie = setCookie.substr(start,
                end == std::wstring::npos ? std::wstring::npos : end - start);
            return cookie;
        }

        std::wstring JsonString(JsonObject const& object, wchar_t const* key)
        {
            try
            {
                if (object.HasKey(key) &&
                    object.GetNamedValue(key).ValueType() ==
                        JsonValueType::String)
                    return object.GetNamedString(key).c_str();
            }
            catch (...) { }
            return {};
        }

        long long JsonNumber(JsonObject const& object, wchar_t const* key)
        {
            try
            {
                if (object.HasKey(key) &&
                    object.GetNamedValue(key).ValueType() ==
                        JsonValueType::Number)
                    return static_cast<long long>(
                        object.GetNamedNumber(key));
            }
            catch (...) { }
            return 0;
        }
    }

    bool FetchCloudVideos(std::wstring const& publicBase,
        std::wstring const& adminPassword,
        std::vector<CloudVideoInfo>& videos,
        std::wstring& error)
    {
        error.clear();
        videos.clear();
        if (publicBase.empty())
        {
            error = L"Falta la URL pública del panel";
            return false;
        }
        if (adminPassword.empty())
        {
            error = L"Falta la contraseña del panel";
            return false;
        }

        auto base = TrimSlash(publicBase);
        auto loginBody = "password=" + UrlEncode(Narrow(adminPassword));
        HttpResponse login;
        if (!HttpRequest(L"POST", base + L"/admin/login",
                L"Content-Type: application/x-www-form-urlencoded\r\n",
                loginBody, login, error))
            return false;

        auto cookie = SessionCookie(login.setCookie);
        if (cookie.empty())
        {
            error = L"El panel no aceptó la contraseña (HTTP " +
                std::to_wstring(login.status) + L")";
            return false;
        }

        HttpResponse response;
        if (!HttpRequest(L"GET", base + L"/api/videos",
                L"Cookie: " + cookie + L"\r\n", "", response, error))
            return false;
        if (response.status != 200)
        {
            error = L"El panel devolvió HTTP " +
                std::to_wstring(response.status);
            return false;
        }

        try
        {
            auto root = JsonObject::Parse(winrt::to_hstring(response.body));
            if (!root.HasKey(L"videos") ||
                root.GetNamedValue(L"videos").ValueType() !=
                    JsonValueType::Array)
            {
                error = L"Respuesta del panel sin lista de vídeos";
                return false;
            }

            auto list = root.GetNamedArray(L"videos");
            for (uint32_t i = 0; i < list.Size(); ++i)
            {
                auto object = list.GetObjectAt(i);
                CloudVideoInfo video;
                video.key = JsonString(object, L"key");
                video.title = JsonString(object, L"title");
                video.url = JsonString(object, L"url");
                video.size = JsonNumber(object, L"size");
                video.originalSize = JsonNumber(object, L"originalSize");
                if (!video.key.empty())
                {
                    if (video.url.empty())
                        video.url = base + L"/" + video.key;
                    videos.push_back(std::move(video));
                }
            }
            return true;
        }
        catch (...)
        {
            error = L"El panel devolvió datos inválidos";
            return false;
        }
    }
}