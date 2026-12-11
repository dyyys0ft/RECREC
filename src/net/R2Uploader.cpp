#include "net/R2Uploader.h"

#include "util/Log.h"

#include <windows.h>
#include <bcrypt.h>
#include <winhttp.h>

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cwctype>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <random>
#include <vector>

namespace recrec
{
    namespace
    {
        constexpr uint64_t kSinglePutLimit = 3ull * 1024 * 1024 * 1024;
        constexpr uint64_t kPartSize = 128ull * 1024 * 1024;
        constexpr uint64_t kReadChunk = 1024 * 1024;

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

        struct Endpoint
        {
            std::wstring host;
            std::wstring hostHeader;
            INTERNET_PORT port = 443;
            std::wstring basePath;
        };

        std::string Narrow(std::wstring const& text)
        {
            if (text.empty())
                return {};
            auto size = WideCharToMultiByte(CP_UTF8, 0, text.c_str(),
                static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
            std::string out(static_cast<size_t>(size), '\0');
            WideCharToMultiByte(CP_UTF8, 0, text.c_str(),
                static_cast<int>(text.size()), out.data(), size, nullptr, nullptr);
            return out;
        }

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

        std::string HexLower(std::vector<uint8_t> const& bytes)
        {
            static char const* digits = "0123456789abcdef";
            std::string out;
            out.reserve(bytes.size() * 2);
            for (auto byte : bytes)
            {
                out.push_back(digits[byte >> 4]);
                out.push_back(digits[byte & 0x0F]);
            }
            return out;
        }

        std::vector<uint8_t> Sha256(std::string const& data)
        {
            BCRYPT_ALG_HANDLE algorithm = nullptr;
            BCRYPT_HASH_HANDLE hash = nullptr;
            std::vector<uint8_t> digest(32);
            DWORD objectLength = 0;
            DWORD result = 0;
            if (FAILED(BCryptOpenAlgorithmProvider(&algorithm,
                    BCRYPT_SHA256_ALGORITHM, nullptr, 0)))
                return {};
            BCryptGetProperty(algorithm, BCRYPT_OBJECT_LENGTH,
                reinterpret_cast<PUCHAR>(&objectLength), sizeof(objectLength),
                &result, 0);
            std::vector<uint8_t> object(objectLength);
            if (FAILED(BCryptCreateHash(algorithm, &hash, object.data(),
                    objectLength, nullptr, 0, 0)))
            {
                BCryptCloseAlgorithmProvider(algorithm, 0);
                return {};
            }
            BCryptHashData(hash,
                reinterpret_cast<PUCHAR>(const_cast<char*>(data.data())),
                static_cast<ULONG>(data.size()), 0);
            BCryptFinishHash(hash, digest.data(),
                static_cast<ULONG>(digest.size()), 0);
            BCryptDestroyHash(hash);
            BCryptCloseAlgorithmProvider(algorithm, 0);
            return digest;
        }

        std::vector<uint8_t> HmacSha256(std::vector<uint8_t> const& key,
            std::string const& data)
        {
            BCRYPT_ALG_HANDLE algorithm = nullptr;
            BCRYPT_HASH_HANDLE hash = nullptr;
            std::vector<uint8_t> digest(32);
            DWORD objectLength = 0;
            DWORD result = 0;
            if (FAILED(BCryptOpenAlgorithmProvider(&algorithm,
                    BCRYPT_SHA256_ALGORITHM, nullptr, BCRYPT_ALG_HANDLE_HMAC_FLAG)))
                return {};
            BCryptGetProperty(algorithm, BCRYPT_OBJECT_LENGTH,
                reinterpret_cast<PUCHAR>(&objectLength), sizeof(objectLength),
                &result, 0);
            std::vector<uint8_t> object(objectLength);
            if (FAILED(BCryptCreateHash(algorithm, &hash, object.data(),
                    objectLength, const_cast<PUCHAR>(key.data()),
                    static_cast<ULONG>(key.size()), 0)))
            {
                BCryptCloseAlgorithmProvider(algorithm, 0);
                return {};
            }
            BCryptHashData(hash,
                reinterpret_cast<PUCHAR>(const_cast<char*>(data.data())),
                static_cast<ULONG>(data.size()), 0);
            BCryptFinishHash(hash, digest.data(),
                static_cast<ULONG>(digest.size()), 0);
            BCryptDestroyHash(hash);
            BCryptCloseAlgorithmProvider(algorithm, 0);
            return digest;
        }

        std::string UriEncode(std::string const& input, bool encodeSlash)
        {
            static char const* digits = "0123456789ABCDEF";
            std::string out;
            out.reserve(input.size());
            for (unsigned char c : input)
            {
                if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                    (c >= '0' && c <= '9') || c == '-' || c == '_' ||
                    c == '.' || c == '~' || (c == '/' && !encodeSlash))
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

        std::wstring TrimSlashes(std::wstring value)
        {
            while (!value.empty() && (value.front() == L'/' || value.front() == L'\\'))
                value.erase(value.begin());
            while (!value.empty() && (value.back() == L'/' || value.back() == L'\\'))
                value.pop_back();
            return value;
        }

        std::wstring Sanitize(std::wstring const& text, bool allowSlash)
        {
            std::wstring out;
            bool lastDash = false;
            for (wchar_t c : text)
            {
                bool safe = (c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z') ||
                    (c >= L'0' && c <= L'9') || c == L'-' || c == L'_' || c == L'.';
                if (safe)
                {
                    out.push_back(c);
                    lastDash = false;
                }
                else if (allowSlash && (c == L'/' || c == L'\\'))
                {
                    if (!out.empty() && out.back() != L'/')
                        out.push_back(L'/');
                    lastDash = false;
                }
                else if (!lastDash && !out.empty() && out.back() != L'/')
                {
                    out.push_back(L'-');
                    lastDash = true;
                }
            }
            while (!out.empty() && (out.back() == L'-' || out.back() == L'/'))
                out.pop_back();
            return out;
        }

        std::string AmzDateNow(std::string& dateStamp)
        {
            SYSTEMTIME time{};
            GetSystemTime(&time);
            char buffer[32]{};
            sprintf_s(buffer, "%04u%02u%02uT%02u%02u%02uZ",
                time.wYear, time.wMonth, time.wDay,
                time.wHour, time.wMinute, time.wSecond);
            dateStamp.assign(buffer, 8);
            return buffer;
        }

        std::string Sign(std::wstring const& accessKey, std::wstring const& secretKey,
            std::wstring const& hostHeader, std::string const& method,
            std::string const& canonicalUri, std::string const& canonicalQuery,
            std::string const& amzDate, std::string const& dateStamp)
        {
            std::string canonicalHeaders =
                "host:" + Narrow(hostHeader) + "\n" +
                "x-amz-content-sha256:UNSIGNED-PAYLOAD\n" +
                "x-amz-date:" + amzDate + "\n";
            std::string signedHeaders = "host;x-amz-content-sha256;x-amz-date";
            std::string canonicalRequest = method + "\n" + canonicalUri + "\n" +
                canonicalQuery + "\n" + canonicalHeaders + "\n" +
                signedHeaders + "\nUNSIGNED-PAYLOAD";
            std::string hashedRequest = HexLower(Sha256(canonicalRequest));

            std::string scope = dateStamp + "/auto/s3/aws4_request";
            std::string stringToSign = "AWS4-HMAC-SHA256\n" + amzDate + "\n" +
                scope + "\n" + hashedRequest;

            std::string secret = "AWS4" + Narrow(secretKey);
            std::vector<uint8_t> key(secret.begin(), secret.end());
            auto dateKey = HmacSha256(key, dateStamp);
            auto regionKey = HmacSha256(dateKey, "auto");
            auto serviceKey = HmacSha256(regionKey, "s3");
            auto signingKey = HmacSha256(serviceKey, "aws4_request");
            auto signature = HexLower(HmacSha256(signingKey, stringToSign));

            return "AWS4-HMAC-SHA256 Credential=" + Narrow(accessKey) + "/" +
                scope + ", SignedHeaders=" + signedHeaders + ", Signature=" + signature;
        }

        std::wstring CloudErrorText(int status, std::string const& body)
        {
            if (status == 403 &&
                body.find("SignatureDoesNotMatch") != std::string::npos)
            {
                return L"Cloudflare rechazó las credenciales R2 "
                    L"(SignatureDoesNotMatch). Crea un token R2 nuevo en "
                    L"Configurar conexión y pulsa Reintentar pendientes.";
            }
            if (status == 403 &&
                body.find("AccessDenied") != std::string::npos)
            {
                return L"Cloudflare denegó el acceso al bucket R2 (AccessDenied). "
                    L"Revisa los permisos del token R2.";
            }
            return L"R2 respondió " + std::to_wstring(status) + L": " +
                Wide(body.substr(0, 300));
        }

        bool ParseEndpoint(std::wstring const& text, Endpoint& endpoint,
            std::wstring& error)
        {
            if (text.rfind(L"https://", 0) != 0)
            {
                error = L"El endpoint debe empezar por https://";
                return false;
            }

            URL_COMPONENTS parts{};
            parts.dwStructSize = sizeof(parts);
            wchar_t host[256]{};
            wchar_t path[1024]{};
            parts.lpszHostName = host;
            parts.dwHostNameLength = static_cast<DWORD>(std::size(host));
            parts.lpszUrlPath = path;
            parts.dwUrlPathLength = static_cast<DWORD>(std::size(path));
            if (!WinHttpCrackUrl(text.c_str(), 0, 0, &parts) ||
                parts.nScheme != INTERNET_SCHEME_HTTPS ||
                parts.dwHostNameLength == 0)
            {
                error = L"Endpoint no válido";
                return false;
            }

            endpoint.host.assign(host, parts.dwHostNameLength);
            endpoint.port = parts.nPort ? parts.nPort : 443;
            endpoint.basePath = TrimSlashes(
                std::wstring(path, parts.dwUrlPathLength));
            endpoint.hostHeader = endpoint.host;
            if (endpoint.port != 443)
                endpoint.hostHeader += L":" + std::to_wstring(endpoint.port);
            return true;
        }

        std::wstring HttpErrorText(wchar_t const* step)
        {
            return std::wstring(step) + L" (código " +
                std::to_wstring(GetLastError()) + L")";
        }

        struct Response
        {
            DWORD status = 0;
            std::wstring etag;
            std::string body;
        };

        bool DoRequest(HINTERNET session, Endpoint const& endpoint,
            std::string const& method, std::wstring const& pathQuery,
            std::string const& amzDate, std::string const& authorization,
            std::string const& contentType, void const* body, DWORD bodyLength,
            std::wstring const& filePath, uint64_t fileOffset, uint64_t length,
            std::function<void(uint64_t)> const& progress,
            Response& response, std::wstring& error)
        {
            HttpHandle connection(WinHttpConnect(session,
                endpoint.host.c_str(), endpoint.port, 0));
            if (!connection.value)
            {
                error = HttpErrorText(L"No se pudo conectar");
                return false;
            }

            HttpHandle request(WinHttpOpenRequest(connection.value,
                Wide(method).c_str(), pathQuery.c_str(), nullptr,
                WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                WINHTTP_FLAG_SECURE));
            if (!request.value)
            {
                error = HttpErrorText(L"No se pudo crear la petición");
                return false;
            }

            std::wstring headers =
                L"x-amz-content-sha256: UNSIGNED-PAYLOAD\r\n"
                L"x-amz-date: " + Wide(amzDate) + L"\r\n" +
                L"Authorization: " + Wide(authorization) + L"\r\n";
            if (!contentType.empty())
                headers += L"Content-Type: " + Wide(contentType) + L"\r\n";

            uint64_t total = body ? bodyLength : length;
            if (total > 0xFFFFFFFFull)
            {
                error = L"El archivo es demasiado grande para una sola petición";
                return false;
            }

            if (!WinHttpSendRequest(request.value, headers.c_str(),
                    static_cast<DWORD>(-1),
                    body ? const_cast<void*>(body) : WINHTTP_NO_REQUEST_DATA,
                    body ? bodyLength : 0, static_cast<DWORD>(total), 0))
            {
                error = HttpErrorText(L"No se pudo enviar la petición");
                return false;
            }

            if (!body && length > 0)
            {
                std::ifstream file(std::filesystem::path(filePath),
                    std::ios::binary);
                if (!file)
                {
                    error = L"No se pudo abrir el vídeo";
                    return false;
                }
                file.seekg(static_cast<std::streamoff>(fileOffset));

                std::vector<char> buffer(static_cast<size_t>(
                    std::min<uint64_t>(kReadChunk, length)));
                uint64_t sent = 0;
                while (sent < length)
                {
                    auto toRead = static_cast<std::streamsize>(std::min<uint64_t>(
                        buffer.size(), length - sent));
                    file.read(buffer.data(), toRead);
                    auto got = static_cast<DWORD>(file.gcount());
                    if (got <= 0)
                    {
                        error = L"El vídeo cambió durante la subida";
                        return false;
                    }
                    DWORD written = 0;
                    if (!WinHttpWriteData(request.value, buffer.data(), got, &written) ||
                        written != got)
                    {
                        error = HttpErrorText(L"Se cortó la subida");
                        return false;
                    }
                    sent += written;
                    if (progress)
                        progress(sent);
                }
            }

            if (!WinHttpReceiveResponse(request.value, nullptr))
            {
                error = HttpErrorText(L"No se recibió respuesta");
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

            wchar_t etag[256]{};
            DWORD etagSize = sizeof(etag);
            if (WinHttpQueryHeaders(request.value, WINHTTP_QUERY_CUSTOM, L"ETag",
                    etag, &etagSize, WINHTTP_NO_HEADER_INDEX))
            {
                response.etag = etag;
            }

            // Small bodies only (multipart XML and error messages).
            for (;;)
            {
                DWORD available = 0;
                if (!WinHttpQueryDataAvailable(request.value, &available) ||
                    available == 0)
                    break;
                auto toRead = std::min<DWORD>(available, 64 * 1024);
                std::string chunk(toRead, '\0');
                DWORD read = 0;
                if (!WinHttpReadData(request.value, chunk.data(), toRead, &read) ||
                    read == 0)
                    break;
                chunk.resize(read);
                if (response.body.size() < 1024 * 1024)
                    response.body += chunk;
            }

            return true;
        }

        std::string XmlEscape(std::string const& text)
        {
            std::string out;
            for (char c : text)
            {
                switch (c)
                {
                case '&': out += "&amp;"; break;
                case '<': out += "&lt;"; break;
                case '>': out += "&gt;"; break;
                case '"': out += "&quot;"; break;
                default: out.push_back(c); break;
                }
            }
            return out;
        }

        bool ExtractTag(std::string const& xml, std::string const& tag,
            std::string& value)
        {
            auto start = xml.find("<" + tag + ">");
            if (start == std::string::npos)
                return false;
            start += tag.size() + 2;
            auto end = xml.find("</" + tag + ">", start);
            if (end == std::string::npos)
                return false;
            value = xml.substr(start, end - start);
            return true;
        }
    }

    bool CloudConfigComplete(CloudConfig const& config)
    {
        return !config.endpoint.empty() && !config.bucket.empty() &&
            !config.accessKey.empty() && !config.secretKey.empty() &&
            !config.publicBase.empty();
    }

    std::wstring BuildCloudObjectKey(std::wstring const& prefix,
        std::wstring const& filePath)
    {
        auto folder = Sanitize(TrimSlashes(prefix), true);
        if (folder.empty())
            folder = L"recrec";

        SYSTEMTIME time{};
        GetLocalTime(&time);
        wchar_t date[32]{};
        swprintf_s(date, L"%04u/%02u/%02u", time.wYear, time.wMonth, time.wDay);

        auto stem = Sanitize(std::filesystem::path(filePath).stem().wstring(), false);
        if (stem.empty())
            stem = L"recording";
        if (stem.size() > 80)
            stem.resize(80);

        std::random_device device;
        std::mt19937 generator(device() ^ static_cast<unsigned>(
            GetTickCount64()));
        std::uniform_int_distribution<int> distribution(0, 15);
        wchar_t suffix[8]{};
        for (int i = 0; i < 6; ++i)
            suffix[i] = L"0123456789abcdef"[distribution(generator)];

        return folder + L"/" + date + L"/" + stem + L"-" + suffix + L".mp4";
    }

    CloudUploadResult UploadToCloud(CloudConfig const& config,
        std::wstring const& filePath,
        std::function<void(double)> const& progress)
    {
        CloudUploadResult result;
        if (!CloudConfigComplete(config))
        {
            result.error = L"Faltan datos de Cloudflare R2";
            return result;
        }

        std::error_code fileError;
        auto fileSize = std::filesystem::file_size(filePath, fileError);
        if (fileError || fileSize == 0)
        {
            result.error = L"No se encontró el vídeo para subir";
            return result;
        }

        Endpoint endpoint;
        if (!ParseEndpoint(config.endpoint, endpoint, result.error))
            return result;

        auto bucket = TrimSlashes(config.bucket);
        // The R2 dashboard shows the endpoint with the bucket appended; accept
        // both https://<account>.r2.cloudflarestorage.com and .../<bucket>.
        if (endpoint.basePath == bucket)
            endpoint.basePath.clear();
        auto key = BuildCloudObjectKey(config.prefix, filePath);
        auto objectPath = endpoint.basePath.empty()
            ? L"/" + bucket + L"/" + key
            : L"/" + endpoint.basePath + L"/" + bucket + L"/" + key;
        auto canonicalUri = Narrow(objectPath);
        auto publicBase = config.publicBase;
        while (!publicBase.empty() && publicBase.back() == L'/')
            publicBase.pop_back();
        result.url = publicBase + L"/" + key;

        HttpHandle session(WinHttpOpen(L"recrec/1.0",
            WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME,
            WINHTTP_NO_PROXY_BYPASS, 0));
        if (!session.value)
        {
            result.error = HttpErrorText(L"No se pudo iniciar WinHTTP");
            return result;
        }
        WinHttpSetTimeouts(session.value, 15000, 15000, 60000, 120000);

        auto send = [&](std::string const& method, std::wstring const& pathQuery,
            std::string const& query, std::string const& contentType,
            void const* body, DWORD bodyLength, uint64_t offset, uint64_t length,
            std::function<void(uint64_t)> const& sent,
            Response& response, std::wstring& error) -> bool
        {
            std::string dateStamp;
            auto amzDate = AmzDateNow(dateStamp);
            auto authorization = Sign(config.accessKey, config.secretKey,
                endpoint.hostHeader, method, canonicalUri, query, amzDate,
                dateStamp);
            return DoRequest(session.value, endpoint, method, pathQuery,
                amzDate, authorization, contentType, body, bodyLength,
                filePath, offset, length, sent, response, error);
        };

        Log(L"Cloud: uploading " + filePath + L" -> " + result.url);

        if (fileSize <= kSinglePutLimit)
        {
            auto reported = [&](uint64_t sent)
            {
                if (progress)
                    progress(static_cast<double>(sent) /
                        static_cast<double>(fileSize));
            };
            Response response;
            std::wstring error;
            if (!send("PUT", objectPath, "", "video/mp4", nullptr, 0,
                    0, fileSize, reported, response, error))
            {
                result.error = error;
                return result;
            }
            if (response.status < 200 || response.status >= 300)
            {
                result.error = CloudErrorText(
                    static_cast<int>(response.status), response.body);
                return result;
            }
            result.key = key;
            result.ok = true;
            Log(L"Cloud: uploaded " + result.url);
            return result;
        }

        // Large recording: S3 multipart upload, 128 MB parts.
        Response initiate;
        std::wstring error;
        if (!send("POST", objectPath + L"?uploads", "uploads=", "",
                nullptr, 0, 0, 0, {}, initiate, error))
        {
            result.error = error;
            return result;
        }
        if (initiate.status < 200 || initiate.status >= 300)
        {
            result.error = L"R2 rechazó el multipart (" +
                std::to_wstring(initiate.status) + L")";
            return result;
        }

        std::string uploadId;
        if (!ExtractTag(initiate.body, "UploadId", uploadId) || uploadId.empty())
        {
            result.error = L"R2 no devolvió el identificador de subida";
            return result;
        }

        auto abort = [&]()
        {
            Response ignored;
            std::wstring ignoredError;
            send("DELETE", objectPath + L"?uploadId=" +
                    Wide(UriEncode(uploadId, true)),
                "uploadId=" + UriEncode(uploadId, true), "",
                nullptr, 0, 0, 0, {}, ignored, ignoredError);
        };

        struct Part { int number; std::string etag; };
        std::vector<Part> parts;
        uint64_t offset = 0;
        int number = 1;
        while (offset < fileSize)
        {
            auto length = std::min<uint64_t>(kPartSize, fileSize - offset);
            auto query = "partNumber=" + std::to_string(number) +
                "&uploadId=" + UriEncode(uploadId, true);
            auto pathQuery = objectPath + L"?" +
                Wide("partNumber=" + std::to_string(number) +
                    "&uploadId=" + UriEncode(uploadId, true));

            bool partOk = false;
            for (int attempt = 0; attempt < 3 && !partOk; ++attempt)
            {
                auto reported = [&](uint64_t sent)
                {
                    if (progress)
                        progress(static_cast<double>(offset + sent) /
                            static_cast<double>(fileSize));
                };
                Response response;
                std::wstring partError;
                partOk = send("PUT", pathQuery, query, "application/octet-stream",
                        nullptr, 0, offset, length, reported, response, partError) &&
                    response.status >= 200 && response.status < 300;
                if (partOk)
                {
                    parts.push_back(Part{ number, Narrow(response.etag) });
                }
                else if (attempt == 2)
                {
                    abort();
                    result.error = partError.empty()
                        ? L"Falló la parte " + std::to_wstring(number)
                        : partError;
                    return result;
                }
            }
            offset += length;
            ++number;
        }

        std::string xml = "<CompleteMultipartUpload>";
        for (auto const& part : parts)
        {
            xml += "<Part><PartNumber>" + std::to_string(part.number) +
                "</PartNumber><ETag>" + XmlEscape(part.etag) + "</ETag></Part>";
        }
        xml += "</CompleteMultipartUpload>";

        Response complete;
        auto completeQuery = "uploadId=" + UriEncode(uploadId, true);
        if (!send("POST", objectPath + L"?uploadId=" +
                Wide(UriEncode(uploadId, true)),
                completeQuery, "application/xml", xml.data(),
                static_cast<DWORD>(xml.size()), 0, 0, {}, complete, error))
        {
            abort();
            result.error = error;
            return result;
        }
        if (complete.status < 200 || complete.status >= 300)
        {
            abort();
            result.error = L"R2 no pudo completar la subida (" +
                std::to_wstring(complete.status) + L")";
            return result;
        }

        result.key = key;
        result.ok = true;
        Log(L"Cloud: uploaded (multipart) " + result.url);
        return result;
    }

    bool PutCloudObject(CloudConfig const& config, std::wstring const& key,
        std::string const& body, std::string const& contentType,
        std::wstring& error)
    {
        if (config.endpoint.empty() || config.bucket.empty() ||
            config.accessKey.empty() || config.secretKey.empty())
        {
            error = L"Faltan datos de Cloudflare R2";
            return false;
        }

        Endpoint endpoint;
        if (!ParseEndpoint(config.endpoint, endpoint, error))
            return false;
        auto bucket = TrimSlashes(config.bucket);
        if (endpoint.basePath == bucket)
            endpoint.basePath.clear();
        auto objectPath = endpoint.basePath.empty()
            ? L"/" + bucket + L"/" + key
            : L"/" + endpoint.basePath + L"/" + bucket + L"/" + key;
        auto canonicalUri = Narrow(objectPath);

        HttpHandle session(WinHttpOpen(L"recrec/1.0",
            WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME,
            WINHTTP_NO_PROXY_BYPASS, 0));
        if (!session.value)
        {
            error = HttpErrorText(L"No se pudo iniciar WinHTTP");
            return false;
        }
        WinHttpSetTimeouts(session.value, 15000, 15000, 60000, 60000);

        std::string dateStamp;
        auto amzDate = AmzDateNow(dateStamp);
        auto authorization = Sign(config.accessKey, config.secretKey,
            endpoint.hostHeader, "PUT", canonicalUri, "", amzDate, dateStamp);

        Response response;
        if (!DoRequest(session.value, endpoint, "PUT", objectPath, amzDate,
                authorization, contentType, body.data(),
                static_cast<DWORD>(body.size()), L"", 0, 0, {}, response,
                error))
            return false;

        if (response.status < 200 || response.status >= 300)
        {
            error = CloudErrorText(static_cast<int>(response.status),
                response.body);
            return false;
        }

        Log(L"Cloud: wrote " + key);
        return true;
    }
}
