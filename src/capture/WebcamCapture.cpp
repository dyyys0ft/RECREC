#include "capture/WebcamCapture.h"

#include "util/Log.h"

#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <winrt/base.h>

#include <algorithm>
#include <chrono>
#include <climits>
#include <filesystem>
#include <fstream>

using namespace winrt;

namespace recrec
{
    namespace
    {
        std::wstring AllocatedString(IMFActivate* activate, REFGUID key)
        {
            LPWSTR value = nullptr;
            UINT32 length = 0;
            if (FAILED(activate->GetAllocatedString(key, &value, &length)) || !value)
                return {};
            std::wstring result(value, length);
            CoTaskMemFree(value);
            return result;
        }

        // Debug helper: dump a BGRA frame as a 32-bit BMP so the camera output
        // can be inspected without the overlay in the way. Only enabled with
        // RECREC_WEBCAM_DUMP=1 to avoid writing megabytes on every start.
        bool DumpEnabled()
        {
            wchar_t buffer[8]{};
            auto size = GetEnvironmentVariableW(L"RECREC_WEBCAM_DUMP", buffer, 8);
            return size == 1 && buffer[0] == L'1';
        }

        void DumpFrame(uint8_t const* bgra, int width, int height, int stride)
        {
            auto directory = std::filesystem::path(
                [] {
                    wchar_t buffer[MAX_PATH]{};
                    auto size = GetEnvironmentVariableW(L"LOCALAPPDATA", buffer, MAX_PATH);
                    return size ? std::wstring(buffer, size) : std::wstring(L".");
                }()) / L"Recrec";
            std::error_code error;
            std::filesystem::create_directories(directory, error);
            auto path = directory / L"webcam-frame.bmp";

            BITMAPFILEHEADER fileHeader{};
            BITMAPINFOHEADER infoHeader{};
            auto imageSize = static_cast<uint32_t>(width) * height * 4;
            fileHeader.bfType = 0x4D42;
            fileHeader.bfOffBits = sizeof(fileHeader) + sizeof(infoHeader);
            fileHeader.bfSize = fileHeader.bfOffBits + imageSize;
            infoHeader.biSize = sizeof(infoHeader);
            infoHeader.biWidth = width;
            infoHeader.biHeight = height; // bottom-up, matches BGRA rows
            infoHeader.biPlanes = 1;
            infoHeader.biBitCount = 32;
            infoHeader.biCompression = BI_RGB;
            infoHeader.biSizeImage = imageSize;

            std::ofstream file(path, std::ios::binary | std::ios::trunc);
            if (!file)
                return;
            file.write(reinterpret_cast<char const*>(&fileHeader), sizeof(fileHeader));
            file.write(reinterpret_cast<char const*>(&infoHeader), sizeof(infoHeader));
            auto row = static_cast<size_t>(stride);
            auto last = bgra + row * (height - 1);
            for (int y = height - 1; y >= 0; --y)
                file.write(reinterpret_cast<char const*>(last - row * y), row);
        }
    }

    WebcamCapture::WebcamCapture(std::wstring deviceId, FrameCallback callback)
        : m_deviceId(std::move(deviceId))
        , m_callback(std::move(callback))
    {
    }

    WebcamCapture::~WebcamCapture()
    {
        Stop();
        if (m_ready)
        {
            CloseHandle(m_ready);
            m_ready = nullptr;
        }
    }

    std::vector<WebcamDevice> WebcamCapture::Enumerate()
    {
        std::vector<WebcamDevice> result;
        com_ptr<IMFAttributes> attributes;
        if (FAILED(MFCreateAttributes(attributes.put(), 1)))
            return result;
        if (FAILED(attributes->SetGUID(
                MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE,
                MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_GUID)))
            return result;

        IMFActivate** devices = nullptr;
        UINT32 count = 0;
        if (FAILED(MFEnumDeviceSources(attributes.get(), &devices, &count)))
            return result;

        for (UINT32 i = 0; i < count; ++i)
        {
            auto name = AllocatedString(devices[i], MF_DEVSOURCE_ATTRIBUTE_FRIENDLY_NAME);
            auto id = AllocatedString(devices[i],
                MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_SYMBOLIC_LINK);
            if (!id.empty())
                result.push_back(WebcamDevice{ id, name.empty() ? L"Camara" : name });
            devices[i]->Release();
        }
        CoTaskMemFree(devices);
        return result;
    }

    bool WebcamCapture::Start()
    {
        if (m_running.exchange(true))
            return true;

        m_state = 0;
        if (!m_ready)
            m_ready = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        ResetEvent(m_ready);
        m_thread = std::thread([this] { ThreadMain(); });

        if (WaitForSingleObject(m_ready, 5000) != WAIT_OBJECT_0 || m_state != 1)
        {
            Log(L"Webcam: capture start failed");
            m_running = false;
            if (m_thread.joinable())
                m_thread.join();
            return false;
        }
        return true;
    }

    void WebcamCapture::Stop()
    {
        if (!m_running.exchange(false))
            return;
        if (m_thread.joinable())
            m_thread.join();
    }

    void WebcamCapture::ThreadMain()
    {
        auto fail = [this]
        {
            m_state = -1;
            SetEvent(m_ready);
        };

        if (FAILED(CoInitializeEx(nullptr, COINIT_MULTITHREADED)))
        {
            Log(L"Webcam: CoInitializeEx failed");
            fail();
            return;
        }

        com_ptr<IMFAttributes> attributes;
        if (FAILED(MFCreateAttributes(attributes.put(), 2)) ||
            FAILED(attributes->SetGUID(
                MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE,
                MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_GUID)) ||
            FAILED(attributes->SetString(
                MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_SYMBOLIC_LINK,
                m_deviceId.c_str())))
        {
            Log(L"Webcam: attributes failed");
            CoUninitialize();
            fail();
            return;
        }

        com_ptr<IMFMediaSource> source;
        if (FAILED(MFCreateDeviceSource(attributes.get(), source.put())))
        {
            Log(L"Webcam: MFCreateDeviceSource failed");
            CoUninitialize();
            fail();
            return;
        }

        com_ptr<IMFSourceReader> reader;
        if (FAILED(MFCreateSourceReaderFromMediaSource(source.get(), nullptr, reader.put())))
        {
            Log(L"Webcam: source reader failed");
            source = nullptr;
            CoUninitialize();
            fail();
            return;
        }

        com_ptr<IMFMediaType> type;
        MFCreateMediaType(type.put());
        type->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
        type->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_RGB32);
        bool nv12 = false;

        // The camera overlay is only ~220 px and renders at 20 fps, so a
        // 1280x720 stream only wastes CPU converting pixels nobody sees.
        // Pick the native format closest to 640x480 (preferring NV12).
        com_ptr<IMFMediaType> chosen;
        {
            long long bestScore = LLONG_MAX;
            for (DWORD index = 0; ; ++index)
            {
                com_ptr<IMFMediaType> native;
                if (FAILED(reader->GetNativeMediaType(
                        MF_SOURCE_READER_FIRST_VIDEO_STREAM, index, native.put())))
                    break;

                GUID subtype{};
                if (FAILED(native->GetGUID(MF_MT_SUBTYPE, &subtype)))
                    continue;

                UINT32 width = 0;
                UINT32 height = 0;
                if (FAILED(MFGetAttributeSize(native.get(), MF_MT_FRAME_SIZE, &width, &height)) ||
                    width == 0 || height == 0)
                    continue;

                auto isNv12 = subtype == MFVideoFormat_NV12;
                auto isRgb = subtype == MFVideoFormat_RGB32 ||
                    subtype == MFVideoFormat_ARGB32;
                if (!isNv12 && !isRgb)
                    continue;

                auto pixels = static_cast<long long>(width) * height;
                auto target = 640LL * 480LL;
                auto distance = pixels > target ? pixels - target : target - pixels;
                auto score = distance / 1000;
                if (isNv12)
                    score -= 60;
                if (pixels > 1920LL * 1080)
                    score += 2000;

                wchar_t description[64]{};
                StringFromGUID2(subtype, description, 64);
                Log(L"Webcam: native " + std::wstring(description) + L" " +
                    std::to_wstring(width) + L"x" + std::to_wstring(height));

                if (score < bestScore)
                {
                    bestScore = score;
                    chosen = native;
                    nv12 = isNv12;
                }
            }
        }

        if (chosen)
        {
            auto result = reader->SetCurrentMediaType(
                MF_SOURCE_READER_FIRST_VIDEO_STREAM, nullptr, chosen.get());
            if (FAILED(result))
            {
                Log(L"Webcam: selected format rejected, using defaults");
                chosen = nullptr;
            }
        }

        if (!chosen)
        {
            if (FAILED(reader->SetCurrentMediaType(
                    MF_SOURCE_READER_FIRST_VIDEO_STREAM, nullptr, type.get())))
            {
                type = nullptr;
                MFCreateMediaType(type.put());
                type->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
                type->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12);
                if (FAILED(reader->SetCurrentMediaType(
                        MF_SOURCE_READER_FIRST_VIDEO_STREAM, nullptr, type.get())))
                {
                    Log(L"Webcam: no supported video format");
                    reader = nullptr;
                    source = nullptr;
                    CoUninitialize();
                    fail();
                    return;
                }
                nv12 = true;
            }
        }

        UINT32 width = 0;
        UINT32 height = 0;
        LONG stride = 0;
        com_ptr<IMFMediaType> current;
        if (SUCCEEDED(reader->GetCurrentMediaType(
                MF_SOURCE_READER_FIRST_VIDEO_STREAM, current.put())))
        {
            MFGetAttributeSize(current.get(), MF_MT_FRAME_SIZE, &width, &height);
            current->GetUINT32(MF_MT_DEFAULT_STRIDE, reinterpret_cast<UINT32*>(&stride));
            GUID subtype{};
            current->GetGUID(MF_MT_SUBTYPE, &subtype);
            wchar_t description[64]{};
            StringFromGUID2(subtype, description, 64);
            Log(L"Webcam: format " + std::wstring(description) +
                L" " + std::to_wstring(width) + L"x" + std::to_wstring(height) +
                L" stride=" + std::to_wstring(stride));
        }
        if (width == 0 || height == 0)
        {
            width = 640;
            height = 480;
        }
        // Media Foundation reports a signed default stride: a negative value
        // means the image is stored bottom-up, and the magnitude can be wider
        // than the frame width because rows are padded to a 4-byte boundary.
        auto bottomUp = stride < 0;
        auto rowStride = static_cast<size_t>(stride < 0 ? -stride : stride);
        if (rowStride < width)
            rowStride = width;

        m_state = 1;
        SetEvent(m_ready);

        std::vector<uint8_t> converted;
        auto dumped = false;
        auto lastFrameTime = std::chrono::steady_clock::time_point{};
        while (m_running)
        {
            DWORD flags = 0;
            LONGLONG timestamp = 0;
            com_ptr<IMFSample> sample;
            if (FAILED(reader->ReadSample(
                    MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0,
                    nullptr, &flags, &timestamp, sample.put())))
                break;
            if ((flags & MF_SOURCE_READERF_ENDOFSTREAM) != 0)
                break;
            if (!sample)
                continue;

            // The overlay renders at 20 fps; converting every camera frame
            // (often 30 fps) wastes CPU. Skip frames we would not show.
            auto now = std::chrono::steady_clock::now();
            if (lastFrameTime.time_since_epoch().count() != 0 &&
                now - lastFrameTime < std::chrono::milliseconds(50))
                continue;
            lastFrameTime = now;

            com_ptr<IMFMediaBuffer> buffer;
            if (FAILED(sample->ConvertToContiguousBuffer(buffer.put())))
                continue;

            BYTE* data = nullptr;
            DWORD length = 0;
            if (FAILED(buffer->Lock(&data, nullptr, &length)))
                continue;

            if (nv12)
            {
                auto ySize = rowStride * height;
                auto frameSize = ySize + rowStride * (height / 2);
                if (length >= frameSize)
                {
                    converted.resize(static_cast<size_t>(width) * height * 4);
                    auto uv = data + ySize;
                    for (UINT32 y = 0; y < height; ++y)
                    {
                        auto row = bottomUp ? (height - 1 - y) : y;
                        auto yRow = data + rowStride * row;
                        auto uvRow = uv + rowStride * (row / 2);
                        auto destination = converted.data() + static_cast<size_t>(y) * width * 4;
                        for (UINT32 x = 0; x < width; ++x)
                        {
                            int c = static_cast<int>(yRow[x]) - 16;
                            int u = static_cast<int>(uvRow[(x / 2) * 2]) - 128;
                            int v = static_cast<int>(uvRow[(x / 2) * 2 + 1]) - 128;
                            int r = (298 * c + 409 * v + 128) >> 8;
                            int g = (298 * c - 100 * u - 208 * v + 128) >> 8;
                            int b = (298 * c + 516 * u + 128) >> 8;
                            auto destinationPixel = destination + x * 4;
                            destinationPixel[0] = static_cast<uint8_t>(std::clamp(b, 0, 255));
                            destinationPixel[1] = static_cast<uint8_t>(std::clamp(g, 0, 255));
                            destinationPixel[2] = static_cast<uint8_t>(std::clamp(r, 0, 255));
                            destinationPixel[3] = 255;
                        }
                    }
                    if (!dumped)
                    {
                        dumped = true;
                        auto mean = 0.0;
                        auto samples = 0;
                        for (UINT32 y = 0; y < height; y += 16)
                        {
                            auto row = converted.data() + static_cast<size_t>(y) * width * 4;
                            for (UINT32 x = 0; x < width; x += 16)
                            {
                                auto pixel = row + x * 4;
                                mean += pixel[0] + pixel[1] + pixel[2];
                                ++samples;
                            }
                        }
                        if (samples > 0)
                        {
                            mean /= samples * 3.0;
                            Log(L"Webcam: first frame brightness " +
                                std::to_wstring(static_cast<int>(mean)));
                        }
                        if (DumpEnabled())
                            DumpFrame(converted.data(), static_cast<int>(width),
                                static_cast<int>(height), static_cast<int>(width) * 4);
                    }
                    if (m_callback)
                        m_callback(converted.data(), static_cast<int>(width),
                            static_cast<int>(height), static_cast<int>(width) * 4);
                }
            }
            else
            {
                auto sourceStride = rowStride >= width * 4 ? rowStride : static_cast<size_t>(width) * 4;
                if (length >= sourceStride * height)
                {
                    if (!dumped)
                    {
                        dumped = true;
                        if (DumpEnabled())
                            DumpFrame(data, static_cast<int>(width),
                                static_cast<int>(height), static_cast<int>(sourceStride));
                    }
                    if (m_callback)
                        m_callback(data, static_cast<int>(width),
                            static_cast<int>(height), static_cast<int>(sourceStride));
                }
            }

            buffer->Unlock();
        }

        reader = nullptr;
        source = nullptr;
        CoUninitialize();
    }
}
