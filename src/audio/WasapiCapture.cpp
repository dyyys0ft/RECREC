#include "audio/WasapiCapture.h"

#include "util/Log.h"

#include <audioclient.h>
#include <avrt.h>
#include <endpointvolume.h>
#include <propkeydef.h>
#include <functiondiscoverykeys_devpkey.h>
#include <mmdeviceapi.h>
#include <propvarutil.h>
#include <winrt/base.h>

#include <algorithm>
#include <vector>

using namespace winrt;

namespace recrec
{
    namespace
    {
        constexpr int kSampleRate = 48000;
        constexpr int kChannels = 2;
        constexpr int kBlockAlign = kChannels * sizeof(int16_t);
        constexpr int64_t kOneSecond = 10'000'000;
        constexpr int64_t kMs = 10'000;

        // A device may stop delivering packets while the stream stays active:
        // WASAPI loopback sends nothing when the system is silent, and a busy
        // machine can miss callbacks. When the frames we produced fall this far
        // behind the wall clock we insert silence, so the audio track keeps in
        // step with the video and the file never ends up shorter than the video.
        constexpr int64_t kGapThreshold = 100 * kMs;  // 100 ms
        constexpr int64_t kMaxGapFill = 500 * kMs;    // 500 ms per pass
        // A stream that delivered a packet this recently is healthy: even if
        // it is a few frames behind the wall clock (device clocks drift), that
        // is not a dropout and must not be filled with silence.
        constexpr int64_t kHealthyWindow = 250 * kMs;
        // Until the first packet arrives the device may still be priming (USB
        // and Bluetooth endpoints can take 100-300 ms). Give it this long
        // before we treat the stream as silent and start filling.
        constexpr int64_t kPrimeTimeout = 300 * kMs;

        std::wstring DeviceId(IMMDevice* device)
        {
            LPWSTR raw = nullptr;
            if (FAILED(device->GetId(&raw)) || !raw)
                return {};
            std::wstring id(raw);
            CoTaskMemFree(raw);
            return id;
        }

        std::wstring DeviceName(IMMDevice* device)
        {
            com_ptr<IPropertyStore> store;
            if (FAILED(device->OpenPropertyStore(STGM_READ, store.put())))
                return L"Microphone";

            PROPVARIANT value;
            PropVariantInit(&value);
            std::wstring name = L"Microphone";
            if (SUCCEEDED(store->GetValue(PKEY_Device_FriendlyName, &value)) &&
                value.vt == VT_LPWSTR && value.pwszVal)
                name = value.pwszVal;
            PropVariantClear(&value);
            return name;
        }

        int64_t NowHns()
        {
            LARGE_INTEGER counter{};
            LARGE_INTEGER frequency{};
            QueryPerformanceCounter(&counter);
            QueryPerformanceFrequency(&frequency);
            if (frequency.QuadPart <= 0)
                return 0;
            return counter.QuadPart * kOneSecond / frequency.QuadPart;
        }

        bool IsDeviceLost(HRESULT hr)
        {
            return hr == AUDCLNT_E_DEVICE_INVALIDATED ||
                hr == AUDCLNT_E_SERVICE_NOT_RUNNING ||
                hr == AUDCLNT_E_RESOURCES_INVALIDATED;
        }
    }

    WasapiCapture::WasapiCapture(std::wstring deviceId, bool loopback, AudioHandler handler)
        : m_deviceId(std::move(deviceId))
        , m_loopback(loopback)
        , m_handler(std::move(handler))
    {
    }

    WasapiCapture::~WasapiCapture()
    {
        Stop();
        if (m_ready)
        {
            CloseHandle(m_ready);
            m_ready = nullptr;
        }
    }

    std::vector<AudioDeviceInfo> WasapiCapture::EnumerateMicrophones()
    {
        std::vector<AudioDeviceInfo> result;
        com_ptr<IMMDeviceEnumerator> enumerator;
        if (FAILED(CoCreateInstance(
                __uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                IID_PPV_ARGS(enumerator.put()))))
            return result;

        com_ptr<IMMDevice> defaultDevice;
        std::wstring defaultId;
        if (SUCCEEDED(enumerator->GetDefaultAudioEndpoint(eCapture, eConsole, defaultDevice.put())))
            defaultId = DeviceId(defaultDevice.get());

        com_ptr<IMMDeviceCollection> collection;
        if (FAILED(enumerator->EnumAudioEndpoints(
                eCapture, DEVICE_STATE_ACTIVE, collection.put())))
            return result;

        UINT count = 0;
        collection->GetCount(&count);
        for (UINT i = 0; i < count; ++i)
        {
            com_ptr<IMMDevice> device;
            if (FAILED(collection->Item(i, device.put())))
                continue;

            auto id = DeviceId(device.get());
            if (id.empty())
                continue;

            result.push_back(AudioDeviceInfo{
                id,
                DeviceName(device.get()),
                !defaultId.empty() && id == defaultId });
        }

        return result;
    }

    float WasapiCapture::DefaultRenderAttenuationDb()
    {
        com_ptr<IMMDeviceEnumerator> enumerator;
        if (FAILED(CoCreateInstance(
                __uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                IID_PPV_ARGS(enumerator.put()))))
            return 0.0f;

        com_ptr<IMMDevice> device;
        if (FAILED(enumerator->GetDefaultAudioEndpoint(eRender, eConsole, device.put())) || !device)
            return 0.0f;

        com_ptr<IAudioEndpointVolume> volume;
        if (FAILED(device->Activate(__uuidof(IAudioEndpointVolume), CLSCTX_ALL, nullptr,
                reinterpret_cast<void**>(volume.put()))))
            return 0.0f;

        // The 0..1 volume scalar is perceptual, not a linear amplitude: at
        // 20 % Windows attenuates by ~24 dB, not 14 dB. The dB value is what
        // the audio engine actually applies to the audio.
        float db = 0.0f;
        if (FAILED(volume->GetMasterVolumeLevel(&db)) || db >= 0.0f)
            return 0.0f;
        return -db;
    }

    bool WasapiCapture::Start()
    {
        if (m_running.exchange(true))
            return true;

        m_state = 0;
        if (!m_ready)
            m_ready = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        ResetEvent(m_ready);
        m_framesWritten = 0;

        m_thread = std::thread([this] { ThreadMain(); });

        auto wait = WaitForSingleObject(m_ready, 5000);
        if (wait != WAIT_OBJECT_0 || m_state != 1)
        {
            m_running = false;
            if (m_thread.joinable())
                m_thread.join();
            return false;
        }

        return true;
    }

    void WasapiCapture::Stop()
    {
        if (!m_running.exchange(false))
            return;
        if (m_thread.joinable())
            m_thread.join();
    }

    void WasapiCapture::ThreadMain()
    {
        if (FAILED(CoInitializeEx(nullptr, COINIT_MULTITHREADED)))
        {
            m_state = -1;
            SetEvent(m_ready);
            return;
        }

        // The capture loop must run ahead of everything else: a late callback
        // is a lost packet, and lost packets are exactly what sounds choppy.
        DWORD taskIndex = 0;
        HANDLE audioTask = AvSetMmThreadCharacteristicsW(L"Audio", &taskIndex);
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);

        bool announced = false;
        while (m_running)
        {
            auto result = RunSession(announced);
            if (result == SessionResult::DeviceLost && announced && m_running)
            {
                // The endpoint was invalidated (driver update, device change,
                // audio service restart). Reopen it instead of ending with a
                // truncated recording.
                Log(L"Audio: device lost, reconnecting");
                for (int i = 0; i < 30 && m_running; ++i)
                    Sleep(10);
                continue;
            }
            break;
        }

        if (!announced)
        {
            m_state = -1;
            SetEvent(m_ready);
        }

        if (audioTask)
            AvRevertMmThreadCharacteristics(audioTask);
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_NORMAL);
        CoUninitialize();
    }

    WasapiCapture::SessionResult WasapiCapture::RunSession(bool& announced)
    {
        com_ptr<IMMDeviceEnumerator> enumerator;
        if (FAILED(CoCreateInstance(
                __uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                IID_PPV_ARGS(enumerator.put()))))
            return SessionResult::StartFailed;

        com_ptr<IMMDevice> device;
        HRESULT hr = (m_deviceId.empty() || m_deviceId == L"default")
            ? enumerator->GetDefaultAudioEndpoint(
                m_loopback ? eRender : eCapture, eConsole, device.put())
            : enumerator->GetDevice(m_deviceId.c_str(), device.put());
        if (FAILED(hr) || !device)
        {
            Log(L"Audio: device open failed " + std::to_wstring(hr));
            return SessionResult::StartFailed;
        }

        com_ptr<IAudioClient> client;
        if (FAILED(device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                reinterpret_cast<void**>(client.put()))))
        {
            Log(L"Audio: IAudioClient activation failed");
            return SessionResult::StartFailed;
        }

        WAVEFORMATEX format{};
        format.wFormatTag = WAVE_FORMAT_PCM;
        format.nChannels = kChannels;
        format.nSamplesPerSec = kSampleRate;
        format.wBitsPerSample = 16;
        format.nBlockAlign = kBlockAlign;
        format.nAvgBytesPerSec = kSampleRate * kBlockAlign;
        format.cbSize = 0;

        DWORD baseFlags =
            AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;
        if (m_loopback)
            baseFlags |= AUDCLNT_STREAMFLAGS_LOOPBACK;

        HANDLE wake = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        bool eventDriven = wake != nullptr;

        if (eventDriven)
        {
            hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED,
                baseFlags | AUDCLNT_STREAMFLAGS_EVENTCALLBACK, 2'000'000, 0, &format, nullptr);
            if (SUCCEEDED(hr))
                hr = client->SetEventHandle(wake);
            if (FAILED(hr))
            {
                // Some drivers reject event driven shared streams (older
                // loopback implementations). Reopen the client and poll.
                client = nullptr;
                if (FAILED(device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                        reinterpret_cast<void**>(client.put()))))
                {
                    CloseHandle(wake);
                    return SessionResult::StartFailed;
                }
                eventDriven = false;
            }
        }

        if (!eventDriven)
        {
            hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED, baseFlags, 2'000'000, 0, &format, nullptr);
        }

        if (FAILED(hr))
        {
            Log(L"Audio: Initialize failed " + std::to_wstring(hr));
            if (wake)
                CloseHandle(wake);
            return IsDeviceLost(hr) ? SessionResult::DeviceLost : SessionResult::StartFailed;
        }

        com_ptr<IAudioCaptureClient> capture;
        if (FAILED(client->GetService(IID_PPV_ARGS(capture.put()))))
        {
            Log(L"Audio: IAudioCaptureClient unavailable");
            if (wake)
                CloseHandle(wake);
            return SessionResult::StartFailed;
        }

        hr = client->Start();
        if (FAILED(hr))
        {
            Log(L"Audio: Start failed " + std::to_wstring(hr));
            if (wake)
                CloseHandle(wake);
            return IsDeviceLost(hr) ? SessionResult::DeviceLost : SessionResult::StartFailed;
        }

        announced = true;
        m_state = 1;
        SetEvent(m_ready);
        Log(eventDriven ? L"Audio: capture started (event driven)"
                        : L"Audio: capture started (polling)");

        // The media timeline is driven by frames produced, and the wall clock
        // tells us how many frames should exist by now.
        const int64_t sessionStart = NowHns();
        int64_t baseTime = sessionStart;
        uint64_t baseFrames = m_framesWritten;
        bool gotFirstPacket = false;
        bool gapLogged = false;
        bool discontinuityLogged = false;
        int64_t lastPacketHns = 0;
        uint64_t packets = 0;
        uint64_t sessionFrames = 0;
        uint64_t gapsFilled = 0;
        uint64_t discontinuities = 0;
        SessionResult outcome = SessionResult::Stopped;

        std::vector<uint8_t> silence;

        while (m_running)
        {
            if (eventDriven)
            {
                if (WaitForSingleObject(wake, 20) == WAIT_FAILED)
                {
                    outcome = SessionResult::DeviceLost;
                    break;
                }
            }
            else
            {
                Sleep(5);
            }

            bool lost = false;
            UINT32 packet = 0;
            HRESULT packetResult = capture->GetNextPacketSize(&packet);
            while (m_running && SUCCEEDED(packetResult) && packet > 0)
            {
                BYTE* data = nullptr;
                UINT32 frames = 0;
                DWORD packetFlags = 0;
                HRESULT bufferResult = capture->GetBuffer(&data, &frames, &packetFlags, nullptr, nullptr);
                if (FAILED(bufferResult))
                {
                    lost = IsDeviceLost(bufferResult);
                    break;
                }

                if (frames > 0)
                {
                    ++packets;
                    sessionFrames += frames;
                    bool first = !gotFirstPacket;
                    if (first)
                    {
                        // Resynchronise with the device now that it actually
                        // produces data: its start up latency is not a gap.
                        gotFirstPacket = true;
                        baseTime = NowHns();
                        baseFrames = m_framesWritten;
                    }

                    if (!first && (packetFlags & AUDCLNT_BUFFERFLAGS_DATA_DISCONTINUITY))
                    {
                        ++discontinuities;
                        if (!discontinuityLogged)
                        {
                            discontinuityLogged = true;
                            Log(L"Audio: capture discontinuity (samples were lost)");
                        }
                    }

                    auto bytes = frames * kBlockAlign;
                    if (!data || (packetFlags & AUDCLNT_BUFFERFLAGS_SILENT))
                    {
                        silence.assign(bytes, 0);
                        data = silence.data();
                    }

                    if (m_handler)
                    {
                        auto timestamp = static_cast<int64_t>(
                            m_framesWritten * kOneSecond / kSampleRate);
                        m_handler(data, bytes, timestamp);
                    }
                    m_framesWritten += frames;
                    lastPacketHns = NowHns();
                }

                capture->ReleaseBuffer(frames);
                packetResult = capture->GetNextPacketSize(&packet);
            }

            if (lost || (FAILED(packetResult) && IsDeviceLost(packetResult)))
            {
                outcome = SessionResult::DeviceLost;
                break;
            }

            // Silence fill: keeps the audio track the same length as the video
            // when the endpoint delivers nothing (silent loopback, stalled
            // machine, disconnected microphone).
            auto now = NowHns();

            if (lastPacketHns != 0 && now - lastPacketHns < kHealthyWindow)
            {
                // The stream is delivering data: re-anchor the clock so that
                // ordinary device clock drift never turns into inserted gaps.
                baseTime = now;
                baseFrames = m_framesWritten;
                continue;
            }

            if (!gotFirstPacket && now - sessionStart < kPrimeTimeout)
                continue;

            auto elapsed = now - baseTime;
            if (elapsed <= 0)
                continue;

            auto expected = baseFrames +
                static_cast<uint64_t>(elapsed * kSampleRate / kOneSecond);
            if (expected <= m_framesWritten)
                continue;

            auto deficit = static_cast<int64_t>(
                (expected - m_framesWritten) * kOneSecond / kSampleRate);
            if (deficit < kGapThreshold)
                continue;

            auto fill = static_cast<int64_t>(std::min(deficit, kMaxGapFill));
            auto frames = static_cast<uint32_t>(
                std::max<int64_t>(1, fill * kSampleRate / kOneSecond));
            silence.assign(static_cast<size_t>(frames) * kBlockAlign, 0);
            if (m_handler)
            {
                auto timestamp = static_cast<int64_t>(
                    m_framesWritten * kOneSecond / kSampleRate);
                m_handler(silence.data(), frames * kBlockAlign, timestamp);
            }
            m_framesWritten += frames;
            ++gapsFilled;

            if (!gapLogged)
            {
                gapLogged = true;
                Log(L"Audio: no data from the device, filling silence to stay in sync");
            }
        }

        if (discontinuities > 0)
            Log(L"Audio: " + std::to_wstring(discontinuities) + L" capture discontinuities");
        if (gapLogged)
            Log(L"Audio: " + std::to_wstring(gapsFilled) + L" silence gaps filled");

        // Summary used by the automated tests and by support: this is the
        // device independent proof that the capture pipeline kept up.
        auto elapsedMs = std::max<int64_t>(0, (NowHns() - sessionStart) / 10'000);
        Log(L"Audio: " + std::wstring(m_loopback ? L"system" : L"mic") + L" session " +
            std::to_wstring(elapsedMs / 1000) + L"." +
            std::to_wstring((elapsedMs % 1000) / 100) + L" s, " +
            std::to_wstring(packets) + L" packets, " +
            std::to_wstring(sessionFrames) + L" frames, " +
            std::to_wstring(discontinuities) + L" discontinuities, " +
            std::to_wstring(gapsFilled) + L" gaps filled");

        client->Stop();
        if (wake)
            CloseHandle(wake);
        return outcome;
    }
}
