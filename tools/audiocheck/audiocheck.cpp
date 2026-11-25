// recrec-audiocheck: gathers PC/audio information and performs a real capture
// of the default render (loopback) and capture endpoints, with the same
// settings as recrec, so a choppy-audio problem can be diagnosed on any PC.
//
// Build: tools\audiocheck\build.ps1
// Usage: recrec-audiocheck.exe [--seconds N] [--out DIR] [--native]

#include <windows.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <functiondiscoverykeys_devpkey.h>
#include <ksmedia.h>
#include <avrt.h>
#include <mmsystem.h>
#include <wrl/client.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

#pragma comment(lib, "winmm.lib")

using Microsoft::WRL::ComPtr;

namespace
{
    constexpr int kAppRate = 48000;
    constexpr int kAppChannels = 2;
    constexpr int kAppBits = 16;

    std::wstring Timestamp()
    {
        SYSTEMTIME time{};
        GetLocalTime(&time);
        wchar_t buffer[32]{};
        swprintf_s(buffer, L"%04u%02u%02u-%02u%02u%02u",
            time.wYear, time.wMonth, time.wDay, time.wHour, time.wMinute, time.wSecond);
        return buffer;
    }

    std::wstring ReadRegistryString(HKEY root, wchar_t const* path, wchar_t const* value)
    {
        wchar_t buffer[1024]{};
        DWORD size = sizeof(buffer);
        if (RegGetValueW(root, path, value, RRF_RT_REG_SZ, nullptr, buffer, &size) != ERROR_SUCCESS)
            return {};
        return buffer;
    }

    std::wstring DeviceName(IMMDevice* device)
    {
        ComPtr<IPropertyStore> store;
        if (FAILED(device->OpenPropertyStore(STGM_READ, store.GetAddressOf())))
            return L"(unknown)";

        PROPVARIANT value;
        PropVariantInit(&value);
        std::wstring name = L"(unknown)";
        if (SUCCEEDED(store->GetValue(PKEY_Device_FriendlyName, &value)) &&
            value.vt == VT_LPWSTR && value.pwszVal)
            name = value.pwszVal;
        PropVariantClear(&value);
        return name;
    }

    std::wstring DeviceId(IMMDevice* device)
    {
        LPWSTR raw = nullptr;
        if (FAILED(device->GetId(&raw)) || !raw)
            return {};
        std::wstring id(raw);
        CoTaskMemFree(raw);
        return id;
    }

    std::wstring FormatName(WAVEFORMATEX const* format)
    {
        if (!format)
            return L"(none)";

        std::wstring kind = L"unknown";
        WORD tag = format->wFormatTag;
        if (tag == WAVE_FORMAT_EXTENSIBLE && format->cbSize >= 22)
        {
            auto const* extended = reinterpret_cast<WAVEFORMATEXTENSIBLE const*>(format);
            if (IsEqualGUID(extended->SubFormat, KSDATAFORMAT_SUBTYPE_IEEE_FLOAT))
                kind = L"float";
            else if (IsEqualGUID(extended->SubFormat, KSDATAFORMAT_SUBTYPE_PCM))
                kind = L"pcm";
        }
        else if (tag == WAVE_FORMAT_IEEE_FLOAT)
        {
            kind = L"float";
        }
        else if (tag == WAVE_FORMAT_PCM)
        {
            kind = L"pcm";
        }

        wchar_t buffer[160]{};
        swprintf_s(buffer, L"%s / %u Hz / %u ch / %u bit",
            kind.c_str(), format->nSamplesPerSec, format->nChannels, format->wBitsPerSample);
        return buffer;
    }

    std::wstring HResultText(HRESULT hr)
    {
        wchar_t buffer[32]{};
        swprintf_s(buffer, L"0x%08X", static_cast<unsigned>(hr));
        return buffer;
    }

    bool WriteWav(std::wstring const& path, std::vector<uint8_t> const& bytes,
        WAVEFORMATEX const* format)
    {
        if (!format)
            return false;

        std::ofstream file(std::filesystem::path(path), std::ios::binary | std::ios::trunc);
        if (!file)
            return false;

        auto dataSize = static_cast<uint32_t>(bytes.size());
        uint32_t fmtSize = format->cbSize ? 18u + format->cbSize : 16u;
        uint32_t riffSize = 4 + (8 + fmtSize) + (8 + dataSize);

        file.write("RIFF", 4);
        file.write(reinterpret_cast<char const*>(&riffSize), 4);
        file.write("WAVE", 4);
        file.write("fmt ", 4);
        file.write(reinterpret_cast<char const*>(&fmtSize), 4);
        file.write(reinterpret_cast<char const*>(format),
            format->cbSize ? 18 + format->cbSize : 16);
        file.write("data", 4);
        file.write(reinterpret_cast<char const*>(&dataSize), 4);
        if (dataSize)
            file.write(reinterpret_cast<char const*>(bytes.data()), dataSize);
        return true;
    }

    struct CoTaskMemPtr
    {
        WAVEFORMATEX* Value = nullptr;
        ~CoTaskMemPtr()
        {
            if (Value)
                CoTaskMemFree(Value);
        }
        void Attach(WAVEFORMATEX* value) { Value = value; }
    };

    std::vector<uint8_t> BuildAppFormat()
    {
        std::vector<uint8_t> buffer(sizeof(WAVEFORMATEX), 0);
        auto* format = reinterpret_cast<WAVEFORMATEX*>(buffer.data());
        format->wFormatTag = WAVE_FORMAT_PCM;
        format->nChannels = kAppChannels;
        format->nSamplesPerSec = kAppRate;
        format->wBitsPerSample = kAppBits;
        format->nBlockAlign = kAppChannels * sizeof(int16_t);
        format->nAvgBytesPerSec = kAppRate * format->nBlockAlign;
        format->cbSize = 0;
        return buffer;
    }

    // Writes a looping 440 Hz tone: the system (loopback) capture only
    // produces audio when something is actually playing.
    bool WriteToneWav(std::wstring const& path, int seconds, double amplitude = 0.35)
    {
        constexpr double frequency = 440.0;
        constexpr double twoPi = 6.28318530717958647692;
        auto count = static_cast<size_t>(kAppRate) * static_cast<size_t>(std::max(1, seconds));
        std::vector<int16_t> samples(count);
        for (size_t i = 0; i < count; ++i)
        {
            auto value = std::sin(twoPi * frequency * static_cast<double>(i) / kAppRate);
            samples[i] = static_cast<int16_t>(value * amplitude * 32767.0);
        }
        std::vector<uint8_t> bytes(samples.size() * sizeof(int16_t));
        memcpy(bytes.data(), samples.data(), bytes.size());
        std::vector<uint8_t> format = BuildAppFormat();
        return WriteWav(path, bytes, reinterpret_cast<WAVEFORMATEX*>(format.data()));
    }

    struct CaptureResult
    {
        bool ok = false;        HRESULT error = S_OK;
        std::wstring device;
        std::wstring format;
        double seconds = 0;
        uint64_t packets = 0;
        uint64_t frames = 0;
        uint64_t silentFrames = 0;
        uint64_t discontinuities = 0;
        uint64_t lostFrames = 0;
        double maxPacketGapMs = 0;
        double peakDb = -120;
        double rmsDb = -120;
        std::vector<double> perSecondRms;
        std::wstring wavPath;
        std::vector<uint8_t> raw; // every packet, for the wav
        std::vector<uint8_t> pcm; // 16-bit app format, for stats and mixing
        uint32_t sampleRate = 0;
        uint16_t channels = 0;
    };

    CaptureResult Capture(bool loopback, bool native, int seconds, std::wstring const& wavPath)
    {
        CaptureResult result;
        result.wavPath = wavPath;

        auto coInit = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        auto uninit = [&] { if (SUCCEEDED(coInit)) CoUninitialize(); };

        ComPtr<IMMDeviceEnumerator> enumerator;
        if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr,
                CLSCTX_ALL, IID_PPV_ARGS(enumerator.GetAddressOf()))))
        {
            result.error = E_FAIL;
            uninit();
            return result;
        }

        ComPtr<IMMDevice> device;
        auto hr = enumerator->GetDefaultAudioEndpoint(
            loopback ? eRender : eCapture, eConsole, device.GetAddressOf());
        if (FAILED(hr) || !device)
        {
            result.error = hr;
            uninit();
            return result;
        }
        result.device = DeviceName(device.Get());

        ComPtr<IAudioClient> client;
        hr = device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
            reinterpret_cast<void**>(client.GetAddressOf()));
        if (FAILED(hr))
        {
            result.error = hr;
            uninit();
            return result;
        }

        std::vector<uint8_t> appFormat = BuildAppFormat();
        WAVEFORMATEX* format = reinterpret_cast<WAVEFORMATEX*>(appFormat.data());
        CoTaskMemPtr mixerFormat;

        if (native)
        {
            WAVEFORMATEX* mix = nullptr;
            hr = client->GetMixFormat(&mix);
            if (FAILED(hr) || !mix)
            {
                result.error = hr;
                uninit();
                return result;
            }
            mixerFormat.Attach(mix);
            format = mix;
        }

        DWORD flags = AUDCLNT_STREAMFLAGS_EVENTCALLBACK;
        if (loopback)
            flags |= AUDCLNT_STREAMFLAGS_LOOPBACK;
        if (!native)
            flags |= AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;

        hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED, flags,
            2'000'000 /* 200 ms */, 0, format, nullptr);
        if (FAILED(hr))
        {
            result.error = hr;
            uninit();
            return result;
        }
        result.format = FormatName(format);
        result.sampleRate = format->nSamplesPerSec;
        result.channels = format->nChannels;

        HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        if (!event)
        {
            result.error = E_FAIL;
            uninit();
            return result;
        }
        hr = client->SetEventHandle(event);
        if (FAILED(hr))
        {
            CloseHandle(event);
            result.error = hr;
            uninit();
            return result;
        }

        ComPtr<IAudioCaptureClient> capture;
        hr = client->GetService(IID_PPV_ARGS(capture.GetAddressOf()));
        if (FAILED(hr) || FAILED(hr = client->Start()))
        {
            CloseHandle(event);
            result.error = hr;
            uninit();
            return result;
        }

        DWORD taskIndex = 0;
        HANDLE audioTask = AvSetMmThreadCharacteristicsW(L"Audio", &taskIndex);
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);

        std::vector<uint8_t> silence;
        double peak = 0;
        long double squareSum = 0;
        uint64_t sampleCount = 0;
        uint64_t lastDevicePosition = 0;
        uint64_t lastFrames = 0;
        bool hasPosition = false;
        int64_t lastQpc = 0;
        auto start = std::chrono::steady_clock::now();

        while (std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count() < seconds)
        {
            DWORD wait = WaitForSingleObject(event, 200);
            if (wait == WAIT_TIMEOUT)
                continue;

            UINT32 packet = 0;
            while (SUCCEEDED(capture->GetNextPacketSize(&packet)) && packet > 0)
            {
                BYTE* data = nullptr;
                UINT32 frames = 0;
                DWORD packetFlags = 0;
                UINT64 devicePosition = 0;
                UINT64 qpc = 0;
                hr = capture->GetBuffer(&data, &frames, &packetFlags,
                    &devicePosition, &qpc);
                if (FAILED(hr))
                {
                    result.error = hr;
                    break;
                }

                if (frames > 0)
                {
                    result.packets++;
                    result.frames += frames;

                    // The first packet always carries the flag (the position
                    // starts at an arbitrary value), it is not a dropout.
                    if (hasPosition && (packetFlags & AUDCLNT_BUFFERFLAGS_DATA_DISCONTINUITY))
                        result.discontinuities++;
                    if (packetFlags & AUDCLNT_BUFFERFLAGS_SILENT)
                        result.silentFrames += frames;

                    if (hasPosition)
                    {
                        auto expected = lastDevicePosition + lastFrames;
                        if (devicePosition > expected)
                            result.lostFrames += devicePosition - expected;
                    }
                    lastDevicePosition = devicePosition;
                    lastFrames = frames;
                    hasPosition = true;

                    if (qpc != 0)
                    {
                        if (lastQpc != 0)
                        {
                            auto gapMs = (qpc - lastQpc) / 10000.0;
                            if (gapMs > result.maxPacketGapMs)
                                result.maxPacketGapMs = gapMs;
                        }
                        lastQpc = static_cast<int64_t>(qpc);
                    }

                    auto bytes = static_cast<size_t>(frames) * format->nBlockAlign;
                    if (packetFlags & AUDCLNT_BUFFERFLAGS_SILENT)
                    {
                        silence.assign(bytes, 0);
                        data = silence.data();
                    }

                    // Only 16-bit PCM can be mixed/kept for stats cheaply.
                    result.raw.insert(result.raw.end(), data, data + bytes);
                    if (format->wBitsPerSample == 16 && !native)
                    {
                        result.pcm.insert(result.pcm.end(), data, data + bytes);
                        auto samples = reinterpret_cast<int16_t const*>(data);
                        auto count = bytes / sizeof(int16_t);
                        for (size_t i = 0; i < count; ++i)
                        {
                            auto value = static_cast<int>(samples[i]);
                            auto magnitude = std::abs(value) / 32768.0;
                            if (magnitude > peak)
                                peak = magnitude;
                            squareSum += static_cast<long double>(value) * value;
                        }
                        sampleCount += count;
                    }
                }

                capture->ReleaseBuffer(frames);
                if (FAILED(hr))
                    break;
            }

            if (FAILED(hr))
                break;
        }

        result.seconds = std::chrono::duration<double>(
            std::chrono::steady_clock::now() - start).count();

        client->Stop();

        if (audioTask)
            AvRevertMmThreadCharacteristics(audioTask);
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_NORMAL);
        CloseHandle(event);

        if (peak > 0)
            result.peakDb = 20.0 * std::log10(peak);
        if (sampleCount > 0 && squareSum > 0)
        {
            // squareSum holds raw int16 squares, so normalise before dB.
            auto rms = std::sqrt(static_cast<double>(squareSum / sampleCount)) / 32768.0;
            result.rmsDb = rms > 0 ? 20.0 * std::log10(rms) : -120.0;
        }

        // One RMS value per second: a dropout shows up as one second that is
        // clearly quieter than the rest of the tone.
        if (!result.pcm.empty())
        {
            constexpr size_t kPerSecond = static_cast<size_t>(kAppRate) * kAppChannels;
            auto const* samples = reinterpret_cast<int16_t const*>(result.pcm.data());
            auto total = result.pcm.size() / sizeof(int16_t);
            for (size_t offset = 0; offset < total; offset += kPerSecond)
            {
                auto end = std::min(total, offset + kPerSecond);
                long double sum = 0;
                for (size_t i = offset; i < end; ++i)
                    sum += static_cast<long double>(samples[i]) * samples[i];
                auto count = end - offset;
                if (count == 0)
                    continue;
                auto rms = std::sqrt(static_cast<double>(sum / count)) / 32768.0;
                result.perSecondRms.push_back(rms > 0 ? 20.0 * std::log10(rms) : -120.0);
            }
        }

        WriteWav(wavPath, result.raw, format);
        result.ok = SUCCEEDED(result.error);
        uninit();
        return result;
    }

    std::wstring BoolText(bool value)
    {
        return value ? L"yes" : L"no";
    }
}

int wmain(int argc, wchar_t** argv)
{
    int seconds = 10;
    bool native = false;
    bool listOnly = false;
    bool tone = false;
    std::wstring outputDir;

    for (int i = 1; i < argc; ++i)
    {
        std::wstring arg = argv[i];
        if (arg == L"--seconds" && i + 1 < argc)
            seconds = _wtoi(argv[++i]);
        else if (arg == L"--out" && i + 1 < argc)
            outputDir = argv[++i];
        else if (arg == L"--native")
            native = true;
        else if (arg == L"--tone")
            tone = true;
        else if (arg == L"--list")
            listOnly = true;
        else if (arg == L"--help" || arg == L"-h")
        {
            wprintf(L"recrec-audiocheck [--seconds N] [--out DIR] [--native] [--tone] [--list]\n"
                L"  --tone     play a 440 Hz tone while capturing (tests the real loopback path)\n"
                L"  --native   capture in the device mix format instead of 48 kHz stereo\n");
            return 0;
        }
    }

    if (seconds < 3)
        seconds = 3;

    wchar_t exePath[MAX_PATH]{};
    GetModuleFileNameW(nullptr, exePath, MAX_PATH);
    auto baseDir = std::filesystem::path(exePath).parent_path();
    if (outputDir.empty())
        outputDir = (baseDir / L"recrec-audiocheck-report").wstring();
    std::filesystem::create_directories(outputDir);

    auto reportPath = std::filesystem::path(outputDir) / L"report.txt";
    std::wofstream report(reportPath, std::ios::trunc);
    auto line = [&](std::wstring const& text)
    {
        wprintf(L"%s\n", text.c_str());
        report << text << L"\n";
    };

    line(L"recrec audio check - " + Timestamp());
    line(L"App format: 48000 Hz / 2 ch / 16 bit (AUTOCONVERTPCM)");
    line(L"Native mode: " + BoolText(native));
    line(L"");

    // System information ----------------------------------------------------
    auto product = ReadRegistryString(HKEY_LOCAL_MACHINE,
        L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion", L"ProductName");
    auto display = ReadRegistryString(HKEY_LOCAL_MACHINE,
        L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion", L"DisplayVersion");
    auto build = ReadRegistryString(HKEY_LOCAL_MACHINE,
        L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion", L"CurrentBuildNumber");
    auto cpu = ReadRegistryString(HKEY_LOCAL_MACHINE,
        L"HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0", L"ProcessorNameString");

    SYSTEM_INFO systemInfo{};
    GetNativeSystemInfo(&systemInfo);
    MEMORYSTATUSEX memory{};
    memory.dwLength = sizeof(memory);
    GlobalMemoryStatusEx(&memory);

    line(L"OS: " + product + L" " + display + L" (build " + build + L")");
    line(L"CPU: " + cpu);
    line(L"Cores: " + std::to_wstring(systemInfo.dwNumberOfProcessors) + L" logical");
    line(L"RAM: " + std::to_wstring(memory.ullTotalPhys / (1024ull * 1024 * 1024)) + L" GB");
    line(L"");

    // Audio endpoints -------------------------------------------------------
    {
        auto coInit = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        ComPtr<IMMDeviceEnumerator> enumerator;
        if (SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr,
                CLSCTX_ALL, IID_PPV_ARGS(enumerator.GetAddressOf()))))
        {
            for (auto flow : { eRender, eCapture })
            {
                line(flow == eRender ? L"Render endpoints:" : L"Capture endpoints:");

                ComPtr<IMMDevice> defaultDevice;
                std::wstring defaultId;
                if (SUCCEEDED(enumerator->GetDefaultAudioEndpoint(
                        flow, eConsole, defaultDevice.GetAddressOf())) && defaultDevice)
                    defaultId = DeviceId(defaultDevice.Get());

                ComPtr<IMMDeviceCollection> collection;
                if (FAILED(enumerator->EnumAudioEndpoints(
                        flow, DEVICE_STATE_ACTIVE, collection.GetAddressOf())))
                {
                    line(L"  (could not enumerate)");
                    continue;
                }

                UINT count = 0;
                collection->GetCount(&count);
                for (UINT i = 0; i < count; ++i)
                {
                    ComPtr<IMMDevice> device;
                    if (FAILED(collection->Item(i, device.GetAddressOf())))
                        continue;

                    auto id = DeviceId(device.Get());
                    auto name = DeviceName(device.Get());
                    std::wstring extra;
                    ComPtr<IAudioClient> client;
                    if (SUCCEEDED(device->Activate(__uuidof(IAudioClient), CLSCTX_ALL,
                            nullptr, reinterpret_cast<void**>(client.GetAddressOf()))))
                    {
                        WAVEFORMATEX* mix = nullptr;
                        if (SUCCEEDED(client->GetMixFormat(&mix)) && mix)
                        {
                            REFERENCE_TIME defaultPeriod = 0;
                            REFERENCE_TIME minPeriod = 0;
                            client->GetDevicePeriod(&defaultPeriod, &minPeriod);
                            extra = L" | mix " + FormatName(mix) +
                                L" | period " + std::to_wstring(defaultPeriod / 10000) + L" ms";
                            CoTaskMemFree(mix);
                        }
                    }
                    line(L"  " + std::wstring(i == 0 && !id.empty() && id == defaultId ? L"* " : L"  ") +
                        name + extra);
                }
                line(L"");
            }
        }
        if (SUCCEEDED(coInit))
            CoUninitialize();
    }

    if (listOnly)
    {
        report.close();
        wprintf(L"\nReport: %s\n", reportPath.c_str());
        return 0;
    }

    // Capture test ----------------------------------------------------------
    line(L"Capture test (" + std::to_wstring(seconds) + L" s, system + microphone at the same time):");
    auto systemWav = (std::filesystem::path(outputDir) / L"system.wav").wstring();
    auto micWav = (std::filesystem::path(outputDir) / L"mic.wav").wstring();
    auto toneWav = (std::filesystem::path(outputDir) / L"tone.wav").wstring();

    if (tone && WriteToneWav(toneWav, 3))
    {
        PlaySoundW(toneWav.c_str(), nullptr,
            SND_FILENAME | SND_ASYNC | SND_LOOP | SND_NODEFAULT);
        Sleep(900);
        line(L"Tone: 440 Hz loop on the default output (system capture has content)");
    }

    CaptureResult system;
    CaptureResult mic;
    {
        // Both endpoints at once, exactly like recrec does while recording.
        std::thread micThread([&] { mic = Capture(false, native, seconds, micWav); });
        system = Capture(true, native, seconds, systemWav);
        micThread.join();
    }

    if (tone)
        PlaySoundW(nullptr, nullptr, 0);

    auto describe = [&](wchar_t const* label, CaptureResult const& result)
    {
        line(std::wstring(L"  ") + label + L": " + result.device);
        line(L"    format: " + result.format);
        line(L"    result: " + HResultText(result.error) + (result.ok ? L" (ok)" : L" (FAILED)"));
        line(L"    seconds: " + std::to_wstring(static_cast<int>(result.seconds * 1000) / 1000));
        line(L"    packets: " + std::to_wstring(result.packets) +
            L"  frames: " + std::to_wstring(result.frames));
        if (result.frames > 0)
        {
            auto silentPercent = 100.0 * result.silentFrames / result.frames;
            line(L"    silent: " + std::to_wstring(static_cast<int>(silentPercent)) + L" %");
        }
        line(L"    discontinuities: " + std::to_wstring(result.discontinuities) +
            L"  lost frames: " + std::to_wstring(result.lostFrames));
        line(L"    max packet gap: " + std::to_wstring(static_cast<int>(result.maxPacketGapMs * 10) / 10) + L" ms");
        line(L"    peak: " + std::to_wstring(static_cast<int>(result.peakDb * 10) / 10) + L" dB  rms: " +
            std::to_wstring(static_cast<int>(result.rmsDb * 10) / 10) + L" dB");

        if (!result.perSecondRms.empty())
        {
            double loudest = -120;
            for (auto value : result.perSecondRms)
                loudest = std::max(loudest, value);

            std::wstring levels;
            int quiet = 0;
            for (size_t i = 0; i < result.perSecondRms.size(); ++i)
            {
                auto value = result.perSecondRms[i];
                if (loudest > -40 && value < loudest - 12.0 && value > -55.0)
                    ++quiet;
                if (i)
                    levels += L" ";
                levels += std::to_wstring(static_cast<int>(value));
            }
            line(L"    per-second RMS (dB): " + levels);
            line(L"    quiet seconds: " + std::to_wstring(quiet));
        }

        line(L"    wav: " + result.wavPath);
    };

    describe(L"System", system);
    describe(L"Microphone", mic);
    line(L"");

    // Mix (only for the app format) -----------------------------------------
    std::wstring mixWav;
    if (!native && !system.pcm.empty() && !mic.pcm.empty())
    {
        size_t count = std::min(system.pcm.size(), mic.pcm.size()) / sizeof(int16_t);
        std::vector<int16_t> mixed(count);
        auto systemSamples = reinterpret_cast<int16_t const*>(system.pcm.data());
        auto micSamples = reinterpret_cast<int16_t const*>(mic.pcm.data());
        for (size_t i = 0; i < count; ++i)
        {
            auto value = static_cast<int>((systemSamples[i] + micSamples[i]) * 0.7);
            mixed[i] = static_cast<int16_t>(std::clamp(value, -32768, 32767));
        }
        std::vector<uint8_t> bytes(mixed.size() * sizeof(int16_t));
        memcpy(bytes.data(), mixed.data(), bytes.size());
        mixWav = (std::filesystem::path(outputDir) / L"mix.wav").wstring();
        std::vector<uint8_t> appFormat = BuildAppFormat();
        WriteWav(mixWav, bytes, reinterpret_cast<WAVEFORMATEX*>(appFormat.data()));
        line(L"Mix: " + mixWav);
    }

    // Warnings --------------------------------------------------------------
    line(L"");
    line(L"Warnings:");
    bool anyWarning = false;
    auto warn = [&](std::wstring const& text)
    {
        anyWarning = true;
        line(L"  - " + text);
    };

    for (auto const& pair : { std::make_pair<std::wstring, CaptureResult*>(L"System", &system),
             std::make_pair<std::wstring, CaptureResult*>(L"Microphone", &mic) })
    {
        auto const& result = *pair.second;
        if (!result.ok)
            warn(pair.first + L" capture failed: " + HResultText(result.error));
        if (result.discontinuities > 0)
            warn(pair.first + L": " + std::to_wstring(result.discontinuities) +
                L" discontinuities (samples were lost)");
        if (result.lostFrames > 0)
            warn(pair.first + L": " + std::to_wstring(result.lostFrames) +
                L" lost frames from the device position");
        if (result.maxPacketGapMs > 80)
            warn(pair.first + L": max packet gap " +
                std::to_wstring(static_cast<int>(result.maxPacketGapMs)) + L" ms (scheduling stalls)");

        {
            double loudest = -120;
            for (auto value : result.perSecondRms)
                loudest = std::max(loudest, value);
            int quiet = 0;
            for (auto value : result.perSecondRms)
                if (loudest > -40 && value < loudest - 12.0 && value > -55.0)
                    ++quiet;
            if (quiet > 0)
                warn(pair.first + L": " + std::to_wstring(quiet) +
                    L" second(s) clearly quieter than the rest (dropouts)");
        }

        if (result.frames > 0 && result.seconds > 0 && result.sampleRate > 0)
        {
            auto expected = result.seconds * result.sampleRate;
            auto ratio = 100.0 * result.frames / expected;
            if (ratio < 98.0)
                warn(pair.first + L": captured only " +
                    std::to_wstring(static_cast<int>(ratio)) + L" % of the expected frames");
        }

        if (pair.second == &mic && result.frames > 0 &&
            result.silentFrames == result.frames)
            warn(L"Microphone is completely silent (muted, disabled or wrong device)");
        if (pair.second == &system && result.frames > 0 &&
            result.silentFrames == result.frames)
            warn(L"System audio is completely silent (nothing playing or loopback muted)");
    }
    if (!anyWarning)
        line(L"  none");
    line(L"");
    line(L"Tip: send report.txt and the wav files to the recrec developer.");
    report.close();

    wprintf(L"\nReport: %s\n", reportPath.c_str());
    return 0;
}
