#include "app/Transcriber.h"

#include "app/Localization.h"
#include "util/Log.h"

#include <windows.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <winhttp.h>
#include <winrt/Windows.Data.Json.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/base.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <sstream>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using namespace winrt::Windows::Data::Json;

namespace recrec
{
    namespace
    {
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
                    CREATE_NO_WINDOW | creationFlags, nullptr, nullptr, &startup,
                    &process))
                return false;

            WaitForSingleObject(process.hProcess, INFINITE);
            GetExitCodeProcess(process.hProcess, &exitCode);
            CloseHandle(process.hThread);
            CloseHandle(process.hProcess);
            return true;
        }

        // ------------------------------------------------------------------
        // Audio extraction
        // ------------------------------------------------------------------

        bool WriteWav(std::wstring const& path,
            std::vector<int16_t> const& samples, uint32_t rate)
        {
            std::ofstream file(std::filesystem::path(path),
                std::ios::binary | std::ios::trunc);
            if (!file)
                return false;

            auto dataSize = static_cast<uint32_t>(
                samples.size() * sizeof(int16_t));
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
                file.write(reinterpret_cast<char const*>(samples.data()),
                    dataSize);
            return file.good();
        }

        int16_t ToInt16(float value)
        {
            auto scaled = static_cast<int>(std::lround(value * 32767.0f));
            return static_cast<int16_t>(std::clamp(scaled, -32768, 32767));
        }

        std::vector<int16_t> ResampleTo16k(std::vector<float> const& input,
            uint32_t rate)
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

        bool ExtractWithMediaFoundation(std::wstring const& input,
            std::wstring const& wave)
        {
            auto started = SUCCEEDED(MFStartup(MF_VERSION));
            auto finish = [started](bool ok)
            {
                if (started)
                    MFShutdown();
                return ok;
            };

            winrt::com_ptr<IMFSourceReader> reader;
            if (FAILED(MFCreateSourceReaderFromURL(input.c_str(), nullptr,
                    reader.put())))
            {
                Log(L"Transcribe: Media Foundation cannot open the file");
                return finish(false);
            }

            reader->SetStreamSelection(MF_SOURCE_READER_ALL_STREAMS, FALSE);
            if (FAILED(reader->SetStreamSelection(
                    MF_SOURCE_READER_FIRST_AUDIO_STREAM, TRUE)))
            {
                Log(L"Transcribe: the file has no audio stream");
                return finish(false);
            }

            winrt::com_ptr<IMFMediaType> requested;
            if (FAILED(MFCreateMediaType(requested.put())))
                return finish(false);
            requested->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
            requested->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_PCM);
            requested->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
            requested->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND,
                kTranscribeRate);
            requested->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, 1);
            if (FAILED(reader->SetCurrentMediaType(
                    MF_SOURCE_READER_FIRST_AUDIO_STREAM, nullptr,
                    requested.get())))
            {
                Log(L"Transcribe: Media Foundation rejected the output format");
                return finish(false);
            }

            auto readFormat = [&reader](uint32_t& rate, uint32_t& channels,
                uint32_t& bits, bool& isFloat) -> bool
            {
                winrt::com_ptr<IMFMediaType> current;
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
                winrt::com_ptr<IMFSample> sample;
                if (FAILED(reader->ReadSample(MF_SOURCE_READER_FIRST_AUDIO_STREAM,
                        0, nullptr, &flags, nullptr, sample.put())))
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

                winrt::com_ptr<IMFMediaBuffer> buffer;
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
                std::to_wstring(samples.size() / kTranscribeRate) +
                L" s with Media Foundation");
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

        // ------------------------------------------------------------------
        // Hex service
        // ------------------------------------------------------------------

        std::wstring FindHex()
        {
            for (auto name : { L"hex.com", L"hex.exe" })
            {
                auto found = FindOnPath(name);
                if (!found.empty())
                    return found;
            }

            auto appData = Environment(L"APPDATA");
            if (!appData.empty())
            {
                auto candidate = std::filesystem::path(appData) / L"hex" /
                    L"bin" / L"hex.com";
                std::error_code error;
                if (std::filesystem::exists(candidate, error))
                    return candidate.wstring();
            }

            auto local = Environment(L"LOCALAPPDATA");
            if (!local.empty())
            {
                for (auto const& candidate : {
                    std::filesystem::path(local) / L"Programs" / L"Hex" /
                        L"hex.exe",
                    std::filesystem::path(local) / L"Programs" / L"hex" /
                        L"hex.exe" })
                {
                    std::error_code error;
                    if (std::filesystem::exists(candidate, error))
                        return candidate.wstring();
                }
            }
            return {};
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
                auto candidate = std::filesystem::path(local) /
                    L"Microsoft" / L"WinGet" / L"Links" / L"ffmpeg.exe";
                std::error_code error;
                if (std::filesystem::exists(candidate, error))
                    return candidate.wstring();
            }
            return {};
        }

        struct HandleCloser
        {
            void operator()(HANDLE handle) const
            {
                if (handle && handle != INVALID_HANDLE_VALUE)
                    CloseHandle(handle);
            }
        };

        using Handle = std::unique_ptr<void, HandleCloser>;

        struct HexService
        {
            HANDLE process = nullptr;
            HANDLE thread = nullptr;
            HANDLE stdinWrite = nullptr;
            HANDLE stdoutRead = nullptr;
            std::wstring url;
            std::wstring token;
            DWORD servicePid = 0;

            ~HexService()
            {
                if (servicePid)
                {
                    auto service = OpenProcess(PROCESS_TERMINATE, FALSE,
                        servicePid);
                    if (service)
                    {
                        TerminateProcess(service, 0);
                        CloseHandle(service);
                    }
                    servicePid = 0;
                }
                if (process)
                {
                    TerminateProcess(process, 0);
                    CloseHandle(process);
                    process = nullptr;
                }
                if (thread)
                {
                    CloseHandle(thread);
                    thread = nullptr;
                }
                if (stdinWrite)
                {
                    CloseHandle(stdinWrite);
                    stdinWrite = nullptr;
                }
                if (stdoutRead)
                {
                    CloseHandle(stdoutRead);
                    stdoutRead = nullptr;
                }
            }
        };

        bool StartHexService(std::wstring const& hex, HexService& service,
            std::wstring& error)
        {
            SECURITY_ATTRIBUTES attributes{};
            attributes.nLength = sizeof(attributes);
            attributes.bInheritHandle = TRUE;

            HANDLE stdinRead = nullptr;
            HANDLE stdoutWrite = nullptr;
            HANDLE stdinWrite = nullptr;
            HANDLE stdoutRead = nullptr;
            if (!CreatePipe(&stdinRead, &stdinWrite, &attributes, 0) ||
                !SetHandleInformation(stdinWrite, HANDLE_FLAG_INHERIT, 0) ||
                !CreatePipe(&stdoutRead, &stdoutWrite, &attributes, 0) ||
                !SetHandleInformation(stdoutRead, HANDLE_FLAG_INHERIT, 0))
            {
                error = L"No se pudo preparar la salida de Hex";
                if (stdinRead)
                    CloseHandle(stdinRead);
                if (stdinWrite)
                    CloseHandle(stdinWrite);
                if (stdoutRead)
                    CloseHandle(stdoutRead);
                if (stdoutWrite)
                    CloseHandle(stdoutWrite);
                return false;
            }

            HANDLE nul = CreateFileW(L"NUL", GENERIC_WRITE,
                FILE_SHARE_READ | FILE_SHARE_WRITE, &attributes, OPEN_EXISTING,
                0, nullptr);

            STARTUPINFOW startup{};
            startup.cb = sizeof(startup);
            startup.dwFlags = STARTF_USESTDHANDLES;
            startup.hStdInput = stdinRead;
            startup.hStdOutput = stdoutWrite;
            startup.hStdError = nul != INVALID_HANDLE_VALUE ? nul : stdoutWrite;

            PROCESS_INFORMATION process{};
            std::wstring command = Quote(hex) + L" service --embedded";
            auto ok = CreateProcessW(hex.c_str(), command.data(), nullptr,
                nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &startup,
                &process);
            CloseHandle(stdinRead);
            CloseHandle(stdoutWrite);
            if (nul != INVALID_HANDLE_VALUE)
                CloseHandle(nul);

            if (!ok)
            {
                error = L"No se pudo iniciar Hex";
                CloseHandle(stdinWrite);
                CloseHandle(stdoutRead);
                return false;
            }

            service.process = process.hProcess;
            service.thread = process.hThread;
            service.stdinWrite = stdinWrite;
            service.stdoutRead = stdoutRead;

            std::string ready;
            auto deadline = GetTickCount64() + 30000;
            while (GetTickCount64() < deadline)
            {
                DWORD available = 0;
                if (!PeekNamedPipe(stdoutRead, nullptr, 0, nullptr, &available,
                        nullptr))
                    break;
                if (available > 0)
                {
                    char buffer[4096];
                    DWORD read = 0;
                    if (ReadFile(stdoutRead, buffer,
                            std::min<DWORD>(available, sizeof(buffer)), &read,
                            nullptr) &&
                        read > 0)
                    {
                        ready.append(buffer, read);
                        auto newline = ready.find('\n');
                        if (newline != std::string::npos)
                        {
                            ready.resize(newline);
                            break;
                        }
                    }
                }
                else
                {
                    Sleep(50);
                }
            }

            if (ready.empty())
            {
                error = L"Hex no respondió al iniciar el servicio";
                return false;
            }

            try
            {
                auto object = JsonObject::Parse(winrt::to_hstring(ready));
                service.url = object.GetNamedString(L"url").c_str();
                service.token = object.GetNamedString(L"token").c_str();
                service.servicePid = static_cast<DWORD>(
                    object.GetNamedNumber(L"pid", 0));
            }
            catch (...)
            {
                error = L"Hex devolvió una respuesta inesperada";
                return false;
            }

            if (service.url.empty() || service.token.empty())
            {
                error = L"Hex no devolvió la URL del servicio";
                return false;
            }
            return true;
        }

        bool EnsureTimestamps(std::wstring const& hex)
        {
            DWORD exitCode = 1;
            auto command = Quote(hex) + L" labs on api-timestamps";
            return RunProcess(command, exitCode) && exitCode == 0;
        }

        // ------------------------------------------------------------------
        // HTTP to the local Hex service
        // ------------------------------------------------------------------

        struct HttpResult
        {
            int status = 0;
            std::string body;
        };

        std::wstring HttpError(std::wstring const& prefix)
        {
            auto code = GetLastError();
            wchar_t* buffer = nullptr;
            auto size = FormatMessageW(
                FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM |
                    FORMAT_MESSAGE_IGNORE_INSERTS,
                nullptr, code, MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT),
                reinterpret_cast<LPWSTR>(&buffer), 0, nullptr);
            std::wstring message = prefix;
            if (size && buffer)
            {
                message += L": ";
                message.append(buffer, size);
                LocalFree(buffer);
            }
            return message;
        }

        bool HttpRequest(std::wstring const& method, std::wstring const& url,
            std::wstring const& token, std::string const& body,
            std::string const& contentType, DWORD receiveTimeout,
            HttpResult& result, std::wstring& error)
        {
            URL_COMPONENTS components{};
            components.dwStructSize = sizeof(components);
            components.dwSchemeLength = static_cast<DWORD>(-1);
            components.dwHostNameLength = static_cast<DWORD>(-1);
            components.dwUrlPathLength = static_cast<DWORD>(-1);
            components.dwExtraInfoLength = static_cast<DWORD>(-1);
            if (!WinHttpCrackUrl(url.c_str(), 0, 0, &components))
            {
                error = HttpError(L"No se pudo interpretar la URL de Hex");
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

            std::unique_ptr<void, HandleCloser> session(
                WinHttpOpen(L"recrec/1.0", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                    WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0));
            if (!session)
            {
                error = HttpError(L"No se pudo iniciar WinHTTP");
                return false;
            }
            WinHttpSetTimeouts(session.get(), 15000, 15000, 60000,
                receiveTimeout);

            std::unique_ptr<void, HandleCloser> connection(
                WinHttpConnect(session.get(), host.c_str(), components.nPort,
                    0));
            if (!connection)
            {
                error = HttpError(L"No se pudo conectar con Hex");
                return false;
            }

            DWORD flags = components.nScheme == INTERNET_SCHEME_HTTPS
                ? WINHTTP_FLAG_SECURE : 0;
            std::unique_ptr<void, HandleCloser> request(
                WinHttpOpenRequest(connection.get(), method.c_str(),
                    path.c_str(), nullptr, WINHTTP_NO_REFERER,
                    WINHTTP_DEFAULT_ACCEPT_TYPES, flags));
            if (!request)
            {
                error = HttpError(L"No se pudo crear la petición a Hex");
                return false;
            }

            std::wstring headers =
                L"User-Agent: recrec/1.0\r\nAccept: application/json\r\n";
            if (!token.empty())
                headers += L"Authorization: Bearer " + token + L"\r\n";
            if (!contentType.empty())
                headers += L"Content-Type: " + std::wstring(
                    contentType.begin(), contentType.end()) + L"\r\n";

            void* data = body.empty()
                ? WINHTTP_NO_REQUEST_DATA
                : const_cast<char*>(body.data());
            if (!WinHttpSendRequest(request.get(), headers.c_str(),
                    static_cast<DWORD>(-1), data,
                    static_cast<DWORD>(body.size()),
                    static_cast<DWORD>(body.size()), 0))
            {
                error = HttpError(L"No se pudo enviar la petición a Hex");
                return false;
            }

            if (!WinHttpReceiveResponse(request.get(), nullptr))
            {
                error = HttpError(L"Hex no respondió");
                return false;
            }

            DWORD status = 0;
            DWORD statusSize = sizeof(status);
            if (!WinHttpQueryHeaders(request.get(),
                    WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                    WINHTTP_HEADER_NAME_BY_INDEX, &status, &statusSize,
                    WINHTTP_NO_HEADER_INDEX))
            {
                error = HttpError(L"No se pudo leer el estado de Hex");
                return false;
            }
            result.status = static_cast<int>(status);

            for (;;)
            {
                DWORD available = 0;
                if (!WinHttpQueryDataAvailable(request.get(), &available) ||
                    available == 0)
                    break;
                std::string chunk(available, '\0');
                DWORD read = 0;
                if (!WinHttpReadData(request.get(), chunk.data(), available,
                        &read) || read == 0)
                    break;
                chunk.resize(read);
                result.body += chunk;
            }
            return true;
        }

        bool GetModels(HexService const& service, JsonArray& models,
            std::wstring& error)
        {
            HttpResult http;
            if (!HttpRequest(L"GET", service.url + L"/models", service.token,
                    "", "", 30000, http, error))
                return false;
            if (http.status != 200)
            {
                error = L"Hex no pudo listar los modelos";
                return false;
            }
            try
            {
                models = JsonArray::Parse(winrt::to_hstring(http.body));
                return true;
            }
            catch (...)
            {
                error = L"Hex devolvió una lista de modelos inválida";
                return false;
            }
        }

        bool ModelInstalled(JsonArray const& models, std::wstring const& id)
        {
            for (uint32_t i = 0; i < models.Size(); ++i)
            {
                try
                {
                    auto model = models.GetObjectAt(i);
                    if (model.GetNamedString(L"id").c_str() == id)
                        return model.GetNamedBoolean(L"installed", false);
                }
                catch (...)
                {
                }
            }
            return false;
        }

        bool PrepareModel(HexService const& service, std::wstring const& id,
            TranscriptionProgress const& progress, std::wstring& error)
        {
            if (progress)
                progress(Tr(L"Downloading the Hex speech model...",
                    L"Descargando el modelo de voz de Hex..."));
            HttpResult http;
            auto url = service.url + L"/models/" + id + L"/prepare";
            if (!HttpRequest(L"POST", url, service.token, "", "", 900000, http,
                    error))
                return false;
            if (http.status < 200 || http.status >= 300)
            {
                error = L"Hex no pudo preparar el modelo " + id;
                return false;
            }
            return true;
        }

        std::wstring PickModel(JsonArray const& models,
            std::wstring& error)
        {
            // Parakeet v3 detects the spoken language and gives word times.
            auto preferred = std::wstring(L"parakeet_v3");
            if (ModelInstalled(models, preferred))
                return preferred;
            error = preferred;
            return {};
        }

        // ------------------------------------------------------------------
        // Transcript output
        // ------------------------------------------------------------------

        std::string Narrow(std::wstring const& text)
        {
            if (text.empty())
                return {};
            auto size = WideCharToMultiByte(CP_UTF8, 0, text.c_str(),
                static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
            if (size <= 0)
                return {};
            std::string out(static_cast<size_t>(size), '\0');
            WideCharToMultiByte(CP_UTF8, 0, text.c_str(),
                static_cast<int>(text.size()), out.data(), size, nullptr,
                nullptr);
            return out;
        }

        std::wstring Timestamp(int64_t ms)
        {
            if (ms < 0)
                ms = 0;
            auto totalSeconds = ms / 1000;
            auto millis = ms % 1000;
            auto seconds = totalSeconds % 60;
            auto minutes = (totalSeconds / 60) % 60;
            auto hours = totalSeconds / 3600;
            wchar_t buffer[32]{};
            if (hours > 0)
                swprintf_s(buffer, L"%lld:%02lld:%02lld.%03lld",
                    static_cast<long long>(hours),
                    static_cast<long long>(minutes),
                    static_cast<long long>(seconds),
                    static_cast<long long>(millis));
            else
                swprintf_s(buffer, L"%02lld:%02lld.%03lld",
                    static_cast<long long>(minutes),
                    static_cast<long long>(seconds),
                    static_cast<long long>(millis));
            return buffer;
        }

        // Hex's local API rejects very large request bodies with HTTP 413
        // ("resource-exhausted"). This is a transport limit, not a usage
        // quota. Split the extracted PCM WAV into pieces small enough for the
        // local service and merge the word timestamps with their offsets.
        struct WavInfo
        {
            uint16_t format = 0;
            uint16_t channels = 0;
            uint16_t blockAlign = 0;
            uint16_t bits = 0;
            uint32_t sampleRate = 0;
            uint64_t dataOffset = 0;
            uint64_t dataSize = 0;
        };

        bool ReadExact(std::istream& stream, void* data, std::streamsize size)
        {
            stream.read(static_cast<char*>(data), size);
            return stream.gcount() == size;
        }

        uint16_t ReadU16(std::istream& stream)
        {
            unsigned char bytes[2]{};
            if (!ReadExact(stream, bytes, 2))
                return 0;
            return static_cast<uint16_t>(bytes[0] |
                (static_cast<uint16_t>(bytes[1]) << 8));
        }

        uint32_t ReadU32(std::istream& stream)
        {
            unsigned char bytes[4]{};
            if (!ReadExact(stream, bytes, 4))
                return 0;
            return static_cast<uint32_t>(bytes[0]) |
                (static_cast<uint32_t>(bytes[1]) << 8) |
                (static_cast<uint32_t>(bytes[2]) << 16) |
                (static_cast<uint32_t>(bytes[3]) << 24);
        }

        void WriteU16(std::ostream& stream, uint16_t value)
        {
            unsigned char bytes[2] = {
                static_cast<unsigned char>(value & 0xFF),
                static_cast<unsigned char>((value >> 8) & 0xFF) };
            stream.write(reinterpret_cast<char*>(bytes), 2);
        }

        void WriteU32(std::ostream& stream, uint32_t value)
        {
            unsigned char bytes[4] = {
                static_cast<unsigned char>(value & 0xFF),
                static_cast<unsigned char>((value >> 8) & 0xFF),
                static_cast<unsigned char>((value >> 16) & 0xFF),
                static_cast<unsigned char>((value >> 24) & 0xFF) };
            stream.write(reinterpret_cast<char*>(bytes), 4);
        }

        bool ReadWavInfo(std::wstring const& path, WavInfo& info,
            std::wstring& error)
        {
            std::ifstream stream(std::filesystem::path(path),
                std::ios::binary);
            if (!stream)
            {
                error = L"No se pudo abrir el WAV extraído";
                return false;
            }

            char riff[4]{};
            char wave[4]{};
            if (!ReadExact(stream, riff, 4) ||
                std::memcmp(riff, "RIFF", 4) != 0)
            {
                error = L"El audio extraído no es un WAV válido";
                return false;
            }
            ReadU32(stream); // RIFF size
            if (!ReadExact(stream, wave, 4) ||
                std::memcmp(wave, "WAVE", 4) != 0)
            {
                error = L"El audio extraído no es un WAV válido";
                return false;
            }

            std::error_code sizeError;
            auto fileSize = std::filesystem::file_size(path, sizeError);
            if (sizeError)
                return false;

            for (int guard = 0; guard < 64; ++guard)
            {
                char id[4]{};
                if (!ReadExact(stream, id, 4))
                    break;
                auto size = ReadU32(stream);
                auto offset = static_cast<uint64_t>(stream.tellg());
                if (std::memcmp(id, "fmt ", 4) == 0)
                {
                    if (size < 16)
                        break;
                    std::vector<unsigned char> formatData(size);
                    if (!ReadExact(stream, formatData.data(), size))
                        break;
                    info.format = static_cast<uint16_t>(formatData[0] |
                        (static_cast<uint16_t>(formatData[1]) << 8));
                    info.channels = static_cast<uint16_t>(formatData[2] |
                        (static_cast<uint16_t>(formatData[3]) << 8));
                    info.sampleRate = static_cast<uint32_t>(formatData[4]) |
                        (static_cast<uint32_t>(formatData[5]) << 8) |
                        (static_cast<uint32_t>(formatData[6]) << 16) |
                        (static_cast<uint32_t>(formatData[7]) << 24);
                    info.blockAlign = static_cast<uint16_t>(formatData[12] |
                        (static_cast<uint16_t>(formatData[13]) << 8));
                    info.bits = static_cast<uint16_t>(formatData[14] |
                        (static_cast<uint16_t>(formatData[15]) << 8));
                }
                else if (std::memcmp(id, "data", 4) == 0)
                {
                    info.dataOffset = offset;
                    info.dataSize = size;
                    break;
                }
                uint64_t skip = static_cast<uint64_t>(size) + (size & 1);
                if (offset + skip > fileSize)
                    break;
                stream.seekg(static_cast<std::streamoff>(offset + skip));
            }

            if (info.format != 1 || info.channels == 0 || info.bits == 0 ||
                info.sampleRate == 0 || info.blockAlign == 0 ||
                info.dataSize == 0)
            {
                error = L"El WAV extraído usa un formato no divisible";
                return false;
            }
            if (info.dataOffset + info.dataSize > fileSize)
            {
                error = L"El WAV extraído está incompleto";
                return false;
            }
            return true;
        }

        bool WriteWavPart(std::wstring const& source, WavInfo const& info,
            std::wstring const& target, uint64_t offset, uint64_t length,
            std::wstring& error)
        {
            length -= length % info.blockAlign;
            if (length == 0 || length > 0xFFFFFFFFull)
            {
                error = L"No se pudo dividir el audio";
                return false;
            }

            std::ifstream input(std::filesystem::path(source),
                std::ios::binary);
            if (!input)
            {
                error = L"No se pudo abrir el WAV extraído";
                return false;
            }
            input.seekg(static_cast<std::streamoff>(info.dataOffset + offset));

            std::ofstream output(std::filesystem::path(target),
                std::ios::binary | std::ios::trunc);
            if (!output)
            {
                error = L"No se pudo crear una parte del audio";
                return false;
            }

            auto dataLength = static_cast<uint32_t>(length);
            output.write("RIFF", 4);
            WriteU32(output, 36 + dataLength);
            output.write("WAVE", 4);
            output.write("fmt ", 4);
            WriteU32(output, 16);
            WriteU16(output, 1);
            WriteU16(output, info.channels);
            WriteU32(output, info.sampleRate);
            WriteU32(output, info.sampleRate * info.blockAlign);
            WriteU16(output, info.blockAlign);
            WriteU16(output, info.bits);
            output.write("data", 4);
            WriteU32(output, dataLength);

            std::vector<char> buffer(1024 * 1024);
            uint64_t remaining = length;
            while (remaining > 0)
            {
                auto toRead = static_cast<std::streamsize>(std::min<uint64_t>(
                    buffer.size(), remaining));
                input.read(buffer.data(), toRead);
                if (input.gcount() != toRead)
                {
                    error = L"El WAV extraído cambió durante la división";
                    return false;
                }
                output.write(buffer.data(), toRead);
                if (!output)
                {
                    error = L"No se pudo escribir una parte del audio";
                    return false;
                }
                remaining -= static_cast<uint64_t>(toRead);
            }
            return true;
        }

        void AppendJsonArrayWithOffset(JsonObject& merged,
            JsonObject const& part, wchar_t const* name, double offsetMs)
        {
            if (!part.HasKey(name))
                return;
            auto source = part.GetNamedArray(name);
            JsonArray target = merged.HasKey(name)
                ? merged.GetNamedArray(name) : JsonArray();
            for (uint32_t i = 0; i < source.Size(); ++i)
            {
                auto item = source.GetObjectAt(i);
                if (item.HasKey(L"startMs"))
                {
                    auto value = item.GetNamedNumber(L"startMs", 0) + offsetMs;
                    item.SetNamedValue(L"startMs",
                        JsonValue::CreateNumberValue(value));
                }
                if (item.HasKey(L"endMs"))
                {
                    auto value = item.GetNamedNumber(L"endMs", 0) + offsetMs;
                    item.SetNamedValue(L"endMs",
                        JsonValue::CreateNumberValue(value));
                }
                target.Append(item);
            }
            merged.SetNamedValue(name, target);
        }

        std::wstring BuildText(JsonObject const& response)
        {
            std::wstring text;
            try
            {
                if (response.HasKey(L"segments"))
                {
                    auto segments = response.GetNamedArray(L"segments");
                    for (uint32_t i = 0; i < segments.Size(); ++i)
                    {
                        auto segment = segments.GetObjectAt(i);
                        auto start = static_cast<int64_t>(
                            segment.GetNamedNumber(L"startMs", 0));
                        auto body = segment.GetNamedString(L"text").c_str();
                        text += L"[" + Timestamp(start) + L"] " + body + L"\n";
                    }
                }
                if (text.empty())
                {
                    text = response.GetNamedString(L"transcript").c_str();
                    if (!text.empty())
                        text += L"\n";
                }
            }
            catch (...)
            {
            }
            return text;
        }
    }

    TranscriptionEngine FindTranscriptionEngine()
    {
        TranscriptionEngine engine;
        engine.hex = FindHex();
        engine.ffmpeg = FindFfmpeg();
        return engine;
    }

    bool TranscribeFile(
        TranscriptionEngine const& engine,
        std::wstring const& input,
        std::wstring const& outputFolder,
        TranscriptionProgress const& progress,
        std::wstring& textPath,
        std::wstring& jsonPath,
        std::wstring& error)
    {
        textPath.clear();
        jsonPath.clear();
        error.clear();

        if (!engine.IsReady())
        {
            error = Tr(L"Hex is not installed.",
                L"Hex no está instalado.");
            return false;
        }
        if (!std::filesystem::exists(input))
        {
            error = Tr(L"The selected file does not exist.",
                L"El archivo seleccionado no existe.");
            return false;
        }

        auto temporary = std::filesystem::temp_directory_path() /
            (L"recrec-hex-" + std::to_wstring(GetCurrentProcessId()) + L"-" +
                std::to_wstring(GetTickCount64()));
        std::error_code fsError;
        std::filesystem::create_directories(temporary, fsError);

        auto wave = temporary / L"audio.wav";

        if (progress)
            progress(Tr(L"Extracting audio...", L"Extrayendo audio..."));
        Log(L"Transcribe: extracting audio");
        auto extracted = ExtractWithMediaFoundation(input, wave.wstring());
        if (!extracted && !engine.ffmpeg.empty())
        {
            Log(L"Transcribe: falling back to ffmpeg");
            std::filesystem::remove(wave, fsError);
            extracted = ExtractWithFfmpeg(engine.ffmpeg, input,
                wave.wstring());
        }
        if (!extracted)
        {
            error = Tr(L"This file could not be decoded. Try an MP4, MOV, AVI, MP3 or WAV file.",
                L"No se pudo decodificar este archivo. Prueba con MP4, MOV, AVI, MP3 o WAV.");
            std::filesystem::remove_all(temporary, fsError);
            return false;
        }

        if (!EnsureTimestamps(engine.hex))
            Log(L"Transcribe: could not enable Hex api-timestamps");

        HexService service;
        if (!StartHexService(engine.hex, service, error))
        {
            std::filesystem::remove_all(temporary, fsError);
            return false;
        }

        JsonArray models{ nullptr };
        if (!GetModels(service, models, error))
        {
            std::filesystem::remove_all(temporary, fsError);
            return false;
        }

        auto lang = std::wstring(L"auto");
        auto model = PickModel(models, error);
        if (model.empty())
        {
            auto missing = error;
            if (!PrepareModel(service, missing, progress, error))
            {
                std::filesystem::remove_all(temporary, fsError);
                return false;
            }
            model = missing;
        }

        if (progress)
            progress(Tr(L"Detecting the language and transcribing with Hex...",
                L"Detectando el idioma y transcribiendo con Hex..."));
        Log(L"Transcribe: running Hex model " + model + L" (auto-detect)");

        WavInfo wavInfo;
        std::wstring wavError;
        std::vector<std::pair<std::wstring, double>> parts;
        double totalMs = 0;
        if (ReadWavInfo(wave.wstring(), wavInfo, wavError))
        {
            auto bytesPerSecond = static_cast<uint64_t>(wavInfo.sampleRate) *
                wavInfo.blockAlign;
            auto chunkBytes = std::min<uint64_t>(bytesPerSecond * 300,
                16ull * 1024 * 1024);
            chunkBytes -= chunkBytes % wavInfo.blockAlign;
            if (chunkBytes == 0)
                chunkBytes = wavInfo.blockAlign;
            auto partCount = (wavInfo.dataSize + chunkBytes - 1) / chunkBytes;
            totalMs = static_cast<double>(wavInfo.dataSize) * 1000.0 /
                static_cast<double>(bytesPerSecond);
            Log(L"Transcribe: audio split into " +
                std::to_wstring(partCount) + L" part(s) of at most " +
                std::to_wstring(chunkBytes / 1024) + L" KB");
            for (uint64_t index = 0; index < partCount; ++index)
            {
                auto offset = index * chunkBytes;
                auto length = std::min<uint64_t>(chunkBytes,
                    wavInfo.dataSize - offset);
                auto partPath = temporary / (L"part-" +
                    std::to_wstring(index) + L".wav");
                if (!WriteWavPart(wave.wstring(), wavInfo,
                        partPath.wstring(), offset, length, wavError))
                {
                    error = wavError;
                    std::filesystem::remove_all(temporary, fsError);
                    return false;
                }
                auto offsetMs = static_cast<double>(offset) * 1000.0 /
                    static_cast<double>(bytesPerSecond);
                parts.emplace_back(partPath.wstring(), offsetMs);
            }
        }
        else
        {
            // Unknown WAV layout: one request as before. Long files will hit
            // Hex's request-size limit, but short files still work.
            Log(L"Transcribe: WAV split unavailable: " + wavError);
            parts.emplace_back(wave.wstring(), 0.0);
        }

        auto url = service.url + L"/transcriptions?timestamps=word&model=" +
            model + L"&language=" + lang;
        JsonObject response{ nullptr };
        std::wstring mergedTranscript;
        size_t partIndex = 0;
        for (auto const& partInfo : parts)
        {
            ++partIndex;
            if (progress)
            {
                auto text = Tr(L"Transcribing audio", L"Transcribiendo audio");
                if (parts.size() > 1)
                    text += L" " + std::to_wstring(partIndex) + L"/" +
                        std::to_wstring(parts.size());
                progress(text + L"...");
            }

            std::ifstream wavFile(partInfo.first, std::ios::binary);
            std::string wav((std::istreambuf_iterator<char>(wavFile)),
                std::istreambuf_iterator<char>());
            if (wav.empty())
            {
                error = Tr(L"The extracted audio is empty.",
                    L"El audio extraído está vacío.");
                std::filesystem::remove_all(temporary, fsError);
                return false;
            }

            HttpResult http;
            if (!HttpRequest(L"POST", url, service.token, wav, "audio/wav",
                    1800000, http, error))
            {
                std::filesystem::remove_all(temporary, fsError);
                return false;
            }

            if (http.status < 200 || http.status >= 300)
            {
                if (http.status == 413)
                {
                    error = Tr(
                        L"Hex rejected the audio chunk as too large (HTTP 413, resource-exhausted). This is a local request-size limit, not a usage quota.",
                        L"Hex rechazó el fragmento de audio por tamaño (HTTP 413, resource-exhausted). Es un límite local del tamaño de la petición, no una cuota de uso.");
                }
                else
                {
                    error = Tr(L"Hex could not transcribe this audio (HTTP ",
                        L"Hex no pudo transcribir este audio (HTTP ") +
                        std::to_wstring(http.status) + L")";
                    if (!http.body.empty())
                        error += L": " + std::wstring(http.body.begin(),
                            http.body.end());
                }
                std::filesystem::remove_all(temporary, fsError);
                return false;
            }

            JsonObject part{ nullptr };
            try
            {
                part = JsonObject::Parse(winrt::to_hstring(http.body));
            }
            catch (...)
            {
                error = Tr(L"Hex returned an invalid transcript.",
                    L"Hex devolvió una transcripción inválida.");
                std::filesystem::remove_all(temporary, fsError);
                return false;
            }

            if (!response)
            {
                response = part;
            }
            else
            {
                AppendJsonArrayWithOffset(response, part, L"words",
                    partInfo.second);
                AppendJsonArrayWithOffset(response, part, L"segments",
                    partInfo.second);
            }

            try
            {
                if (part.HasKey(L"transcript"))
                {
                    std::wstring text =
                        part.GetNamedString(L"transcript").c_str();
                    if (!text.empty())
                    {
                        if (!mergedTranscript.empty())
                            mergedTranscript += L" ";
                        mergedTranscript += text;
                    }
                }
            }
            catch (...) { }

            if (!partInfo.first.empty() &&
                partInfo.first != wave.wstring())
                std::filesystem::remove(partInfo.first, fsError);
        }

        if (!response)
        {
            error = Tr(L"Hex returned no transcript.", L"Hex no devolvió transcripción.");
            std::filesystem::remove_all(temporary, fsError);
            return false;
        }
        if (totalMs > 0)
        {
            response.SetNamedValue(L"durationMs",
                JsonValue::CreateNumberValue(totalMs));
        }
        if (!mergedTranscript.empty())
        {
            response.SetNamedValue(L"transcript",
                JsonValue::CreateStringValue(
                    winrt::hstring(mergedTranscript)));
        }

        if (!response.HasKey(L"words") ||
            response.GetNamedArray(L"words").Size() == 0)
        {
            error = Tr(L"Hex did not return word timestamps for this audio.",
                L"Hex no devolvió los tiempos de cada palabra para este audio.");
            std::filesystem::remove_all(temporary, fsError);
            return false;
        }

        response.SetNamedValue(L"version", JsonValue::CreateNumberValue(1));
        response.SetNamedValue(L"source",
            JsonValue::CreateStringValue(L"hex"));
        response.SetNamedValue(L"model",
            JsonValue::CreateStringValue(winrt::hstring(model)));
        response.SetNamedValue(L"language",
            JsonValue::CreateStringValue(winrt::hstring(lang)));

        auto text = BuildText(response);
        auto json = winrt::to_string(response.Stringify());

        auto target = std::filesystem::path(input);
        auto textTarget = target;
        textTarget.replace_extension(L".txt");
        if (textTarget == target)
            textTarget = std::filesystem::path(input + L".txt");
        auto jsonTarget = std::filesystem::path(input + L".json");

        if (!outputFolder.empty())
        {
            std::error_code folderError;
            std::filesystem::create_directories(outputFolder, folderError);
            auto folder = std::filesystem::path(outputFolder);
            textTarget = folder / textTarget.filename();
            jsonTarget = folder / jsonTarget.filename();
        }

        {
            std::ofstream textFile(textTarget,
                std::ios::binary | std::ios::trunc);
            auto utf8 = Narrow(text);
            textFile.write(utf8.data(),
                static_cast<std::streamsize>(utf8.size()));
        }
        {
            std::ofstream jsonFile(jsonTarget,
                std::ios::binary | std::ios::trunc);
            jsonFile.write(json.data(),
                static_cast<std::streamsize>(json.size()));
        }

        std::filesystem::remove_all(temporary, fsError);
        textPath = textTarget.wstring();
        jsonPath = jsonTarget.wstring();
        Log(L"Transcribe: saved " + textPath + L" and " + jsonPath);
        return true;
    }
}