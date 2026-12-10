#include "app/RecordingController.h"

#include "audio/AudioMixer.h"
#include "audio/WasapiCapture.h"
#include "capture/WgcCapture.h"
#include "encoding/Mp4Recorder.h"
#include "graphics/FrameScaler.h"
#include "graphics/Nv12Converter.h"
#include "audio/SoftLimiter.h"
#include "util/Log.h"

#include <windows.h>
#include <winrt/Windows.Foundation.h>

#include <algorithm>
#include <cmath>
#include <cwchar>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <utility>

using namespace winrt;

namespace recrec
{
    namespace
    {
        // While a source is temporarily disabled (HUD mute, "Computer audio"
        // unchecked) we keep writing silence instead of dropping the samples:
        // otherwise the MP4 would have a hole and the audio would jump out of
        // sync with the video.
        std::vector<uint8_t> const& SilenceBuffer(uint32_t bytes)
        {
            thread_local std::vector<uint8_t> buffer;
            if (buffer.size() < bytes)
                buffer.resize(bytes, 0);
            return buffer;
        }

        // Copy of the capture buffer with a gain applied, for the paths that
        // write the loopback audio directly: the WASAPI packet buffer must
        // not be modified in place.
        uint8_t const* GainBuffer(uint8_t const* data, uint32_t bytes, float gain)
        {
            thread_local std::vector<uint8_t> buffer;
            if (buffer.size() < bytes)
                buffer.resize(bytes);
            memcpy(buffer.data(), data, bytes);
            auto samples = reinterpret_cast<int16_t*>(buffer.data());
            auto count = bytes / sizeof(int16_t);
            for (uint32_t i = 0; i < count; ++i)
            {
                auto scaled = static_cast<int32_t>(samples[i] * gain);
                samples[i] = static_cast<int16_t>(
                    std::clamp(SoftLimit(scaled), -32768, 32767));
            }
            return buffer.data();
        }

        // Loopback capture is taken after the Windows endpoint volume, so the
        // captured level follows the speaker volume and the automatic ducking
        // Windows applies while a microphone is in use. Dividing that volume
        // back out makes the recording as loud as the source itself, whatever
        // the speakers are set to. The volume is polled a few times per second
        // (on the capture thread, which is COM initialised) and the gain is
        // smoothed so changing it mid-recording does not click.
        class SystemGain
        {
        public:
            SystemGain(float manualGain, bool autoLevel)
                : m_manual(manualGain)
                , m_auto(autoLevel)
                , m_target(manualGain)
            {
            }

            float Next()
            {
                auto now = std::chrono::steady_clock::now();
                if (now >= m_nextPoll)
                {
                    m_nextPoll = now + std::chrono::milliseconds(250);
                    auto compensation = 1.0f;
                    if (m_auto)
                    {
                        // Restore what the endpoint volume removed. Below
                        // ~-24 dB the compensation would mostly amplify
                        // quantization noise, so it is capped there.
                        auto attenuation = std::clamp(
                            WasapiCapture::DefaultRenderAttenuationDb(), 0.0f, 24.0f);
                        compensation = std::pow(10.0f, attenuation / 20.0f);
                    }
                    m_target = m_manual * compensation;
                }

                if (!m_primed)
                {
                    m_current = m_target;
                    m_primed = true;
                }
                else
                {
                    m_current += (m_target - m_current) * 0.1f;
                }
                return m_current;
            }

        private:
            float m_manual = 1.0f;
            bool m_auto = true;
            float m_target = 1.0f;
            float m_current = 1.0f;
            bool m_primed = false;
            std::chrono::steady_clock::time_point m_nextPoll{};
        };

        bool IsFolderWritable(std::wstring const& folder)
        {
            if (folder.empty())
                return false;

            std::error_code error;
            std::filesystem::create_directories(folder, error);

            auto probe = std::filesystem::path(folder) / L".recrec-write-test";
            {
                std::ofstream file(probe, std::ios::binary | std::ios::trunc);
                if (!file)
                    return false;
            }
            std::filesystem::remove(probe, error);
            return true;
        }

        std::wstring FallbackFolder()
        {
            wchar_t buffer[MAX_PATH]{};
            auto size = GetEnvironmentVariableW(L"LOCALAPPDATA", buffer, MAX_PATH);
            if (size == 0)
                return {};
            return (std::filesystem::path(buffer) / L"Recrec" / L"recordings").wstring();
        }

        void UpdatePeak(std::atomic<float>& level, uint8_t const* data, uint32_t bytes)
        {
            if (!data || bytes < sizeof(int16_t))
            {
                level = 0.0f;
                return;
            }

            auto samples = reinterpret_cast<int16_t const*>(data);
            auto count = bytes / sizeof(int16_t);
            int peak = 0;
            for (uint32_t i = 0; i < count; ++i)
            {
                auto value = std::abs(static_cast<int>(samples[i]));
                if (value > peak)
                    peak = value;
            }

            auto current = level.load() * 0.7f;
            auto next = std::max(current, peak / 32768.0f);
            level = std::min(1.0f, next);
        }

        std::wstring SafeName(std::wstring text)
        {
            if (text.empty())
                text = L"Recording";

            for (auto& c : text)
            {
                if (c < 32 || wcschr(L"<>:\"/\\|?*", c))
                    c = L'-';
            }

            while (!text.empty() && (text.back() == L' ' || text.back() == L'.' ||
                                     text.back() == L'-' || text.back() == L'_'))
                text.pop_back();

            if (text.size() > 80)
                text.resize(80);

            return text.empty() ? L"Recording" : text;
        }

        std::wstring Today()
        {
            SYSTEMTIME time{};
            GetLocalTime(&time);
            wchar_t buffer[32]{};
            swprintf_s(buffer, L"%02u_%02u_%04u", time.wDay, time.wMonth, time.wYear);
            return buffer;
        }

        std::wstring BuildTempPath(std::wstring const& directory)
        {
            std::filesystem::create_directories(std::filesystem::path(directory));
            wchar_t temp[MAX_PATH]{};
            if (!GetTempFileNameW(directory.c_str(), L"rec", 0, temp))
                return {};

            std::filesystem::path path(temp);
            path.replace_extension(L".mp4");
            DeleteFileW(temp);
            return path.wstring();
        }

        // The recording canvas is always the resolution of the screen that
        // holds the source. Everything else is fitted inside it.
        std::pair<int, int> CanvasSize(SourceInfo const& source)
        {
            HMONITOR monitor = nullptr;
            if (source.kind == SourceKind::Display || source.kind == SourceKind::Region)
            {
                monitor = source.monitor;
            }
            else if (source.hwnd)
            {
                monitor = MonitorFromWindow(source.hwnd, MONITOR_DEFAULTTONEAREST);
            }

            MONITORINFO info{};
            info.cbSize = sizeof(info);
            if (monitor && GetMonitorInfoW(monitor, &info))
            {
                return { static_cast<int>(info.rcMonitor.right - info.rcMonitor.left),
                         static_cast<int>(info.rcMonitor.bottom - info.rcMonitor.top) };
            }

            return { GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN) };
        }

        // Browser tabs are recorded as the page area inside the window. The
        // browser UI (tab strip, toolbar) keeps a fixed pixel size, so the
        // page margins are tracked instead of a frozen rectangle: when the
        // window is resized, the crop follows it.
        struct TabCropTracker
        {
            int left = 0;
            int top = 0;
            int right = 0;
            int bottom = 0;
            int lastWidth = 0;
            int lastHeight = 0;

            void Update(FrameScaler& scaler, int width, int height)
            {
                if (width <= 0 || height <= 0 ||
                    (width == lastWidth && height == lastHeight))
                    return;

                lastWidth = width;
                lastHeight = height;
                auto cropWidth = std::max(32, width - left - right);
                auto cropHeight = std::max(32, height - top - bottom);
                scaler.SetSourceRect(left, top, cropWidth, cropHeight);
            }
        };

        std::shared_ptr<TabCropTracker> MakeTabCropTracker(
            SourceInfo const& source, RECT const& crop)
        {
            auto tracker = std::make_shared<TabCropTracker>();
            RECT client{};
            if (!source.hwnd || !GetClientRect(source.hwnd, &client))
                return tracker;

            tracker->left = std::max(0L, crop.left);
            tracker->top = std::max(0L, crop.top);
            tracker->right = std::max(0L, client.right - crop.right);
            tracker->bottom = std::max(0L, client.bottom - crop.bottom);
            return tracker;
        }
    }

    RecordingController::RecordingController(std::shared_ptr<Settings> settings)
        : m_settings(std::move(settings))
    {
    }

    RecordingController::~RecordingController()
    {
        Stop();
    }

    std::wstring RecordingController::BuildOutputPath(
        Settings const& settings, SourceInfo const& source)
    {
        std::filesystem::path directory(settings.outputDir);
        std::filesystem::create_directories(directory);

        auto base = SafeName(source.title) + L"_DATE_" + Today();
        auto folder = directory / base;
        int suffix = 2;
        while (std::filesystem::exists(folder))
            folder = directory / (base + L" (" + std::to_wstring(suffix++) + L")");
        std::filesystem::create_directories(folder);
        auto path = folder / (folder.filename().wstring() + L".mp4");
        return path.wstring();
    }

    bool RecordingController::Start(
        SourceInfo const& source,
        FrameSink frameSink,
        std::wstring& error)
    {
        // Serialised against StopAndCommit: after a stuck save has been
        // rescued the finalize keeps running in the background while the
        // user may already be starting the next recording.
        std::lock_guard lock(m_stateMutex);
        if (m_active)
        {
            error = L"A recording is already in progress.";
            return false;
        }

        try
        {
            // Controlled Folder Access or a read-only profile can make the
            // configured folder unusable. Fall back to a folder this app can
            // always write to instead of losing the recording.
            if (!IsFolderWritable(m_settings->outputDir))
            {
                auto fallback = FallbackFolder();
                if (!fallback.empty() && IsFolderWritable(fallback))
                {
                    Log(L"Output folder is not writable; using " + fallback);
                    m_settings->outputDir = fallback;
                    m_settings->Save();
                }
            }

            m_outputPath = BuildOutputPath(*m_settings, source);
            m_unexpectedNotified = false;
            m_microphoneEnabled = true;
            m_usingTemp = m_settings->askFileName;
            if (m_usingTemp)
            {
                auto temp = BuildTempPath(m_settings->outputDir);
                if (temp.empty())
                {
                    error = L"Could not create a temporary recording file.";
                    return false;
                }
                m_outputPath = temp;
            }
            Log(L"Start requested: " + source.title);
            Log(L"Output: " + m_outputPath);

            RECT tabCrop{};
            if (source.kind == SourceKind::Tab)
            {
                SourceEnumerator::ActivateTab(source);
                Sleep(250);
                tabCrop = SourceEnumerator::TabContentRect(source);
            }
            else if (source.kind == SourceKind::Window)
            {
                // Never call SW_RESTORE on a maximized window: it would shrink
                // it back to its restored size and the recording would no
                // longer match the live preview (this is what produced square
                // videos from maximized windows). Only restore minimized ones.
                if (IsIconic(source.hwnd))
                {
                    ShowWindow(source.hwnd, SW_RESTORE);
                    SetForegroundWindow(source.hwnd);
                    Sleep(150);
                }
            }

            auto item = SourceEnumerator::CreateItem(source);
            Log(L"Capture item created");

            int sourceWidth = 0;
            int sourceHeight = 0;
            if (source.kind == SourceKind::Region)
            {
                sourceWidth = source.cropW;
                sourceHeight = source.cropH;
            }
            else if (source.kind == SourceKind::Window)
            {
                // item.Size() includes the window frame for some windows; the
                // frames WGC delivers are the client area. Use the client size
                // so the encoder matches the frames exactly.
                RECT client{};
                if (source.hwnd && GetClientRect(source.hwnd, &client) &&
                    client.right > 0 && client.bottom > 0)
                {
                    sourceWidth = client.right;
                    sourceHeight = client.bottom;
                }
                else
                {
                    sourceWidth = static_cast<int>(item.Size().Width);
                    sourceHeight = static_cast<int>(item.Size().Height);
                }
            }
            else
            {
                sourceWidth = static_cast<int>(item.Size().Width);
                sourceHeight = static_cast<int>(item.Size().Height);
            }

            // Browser tabs: crop to the page content, not the whole window.
            auto tabWidth = tabCrop.right - tabCrop.left;
            auto tabHeight = tabCrop.bottom - tabCrop.top;
            auto hasTabCrop = tabWidth >= 32 && tabHeight >= 32;
            if (hasTabCrop)
            {
                sourceWidth = tabWidth;
                sourceHeight = tabHeight;
            }
            // The video always uses the screen resolution as its canvas. The
            // selected source (window, tab or region) is fitted inside it, so
            // the output never changes size while recording.
            auto canvas = CanvasSize(source);
            int outputWidth = std::max(2, canvas.first & ~1);
            int outputHeight = std::max(2, canvas.second & ~1);

            // H.264 needs even dimensions, and FrameScaler rounds down as well:
            // keep the encoder and the scaler on exactly the same size.
            outputWidth = std::max(2, outputWidth & ~1);
            outputHeight = std::max(2, outputHeight & ~1);

            Log(L"Recording size: " + std::to_wstring(outputWidth) + L"x" +
                std::to_wstring(outputHeight));

            if (source.kind == SourceKind::Region)
            {
                m_scaler = std::make_shared<FrameScaler>(outputWidth, outputHeight);
                m_scaler->SetSourceRect(
                    source.cropX, source.cropY, source.cropW, source.cropH);
            }
            else if (source.kind == SourceKind::Window ||
                     source.kind == SourceKind::Tab ||
                     outputWidth != sourceWidth || outputHeight != sourceHeight)
            {
                m_scaler = std::make_shared<FrameScaler>(outputWidth, outputHeight);
                if (hasTabCrop)
                    m_scaler->SetSourceRect(tabCrop.left, tabCrop.top, tabWidth, tabHeight);
            }
            m_converter = std::make_shared<Nv12Converter>(outputWidth, outputHeight);
            if (!m_converter->IsValid())
            {
                Log(L"NV12 converter unavailable; falling back to CPU conversion");
                m_converter.reset();
            }

            auto audioEnabled = m_settings->audioSource != L"none";
            auto micEnabled = audioEnabled && m_settings->microphoneEnabled &&
                m_settings->audioSource != L"loopback";
            auto systemEnabled = m_settings->systemAudio || m_settings->audioSource == L"loopback";
            auto anyAudio = micEnabled || systemEnabled;
            m_microphoneEnabled = micEnabled;
            m_systemEnabled = systemEnabled;
            m_microphoneLevel = 0.0f;
            m_systemLevel = 0.0f;
            m_framesWritten = 0;
            m_lastFrameTick = 0;
            auto bitrate = m_settings->bitrate;

            m_recorder = std::make_shared<Mp4Recorder>(
                m_outputPath,
                outputWidth,
                outputHeight,
                m_settings->fps,
                bitrate,
                m_settings->codec);

            if (!m_recorder->Initialize(anyAudio))
            {
                Log(L"Recorder initialization failed");
                error = L"Media Foundation could not create the MP4 encoder.";
                m_recorder.reset();
                if (m_usingTemp)
                {
                    DeleteFileW(m_outputPath.c_str());
                    m_usingTemp = false;
                }
                return false;
            }
            Log(L"Recorder initialized");

            auto recorder = m_recorder;
            auto scaler = m_scaler;
            auto converter = m_converter;
            auto isRegion = source.kind == SourceKind::Region;
            auto tabTracker = hasTabCrop
                ? MakeTabCropTracker(source, tabCrop)
                : nullptr;
            auto fps = std::max(10, m_settings->fps);
            auto interval = std::max(1, 1000 / fps);
            m_capture = std::make_unique<WgcCapture>(
                item,
                m_settings->captureCursor,
                interval,
                [this, recorder, scaler, converter, isRegion, tabTracker,
                 sink = std::move(frameSink)](
                    com_ptr<ID3D11Texture2D> const& texture, int64_t timestamp)
                {
                    ++m_framesWritten;
                    m_lastFrameTick = std::chrono::duration_cast<std::chrono::milliseconds>(
                        std::chrono::steady_clock::now().time_since_epoch()).count();
                    auto original = texture.get();
                    if (scaler && tabTracker)
                    {
                        D3D11_TEXTURE2D_DESC description{};
                        original->GetDesc(&description);
                        tabTracker->Update(*scaler,
                            static_cast<int>(description.Width),
                            static_cast<int>(description.Height));
                    }
                    auto frameTexture = original;
                    if (scaler)
                        frameTexture = scaler->Scale(original);
                    if (frameTexture)
                    {
                        auto nv12 = converter ? converter->Convert(frameTexture) : nullptr;
                        if (!recorder->WriteVideo(
                                nv12 ? nv12 : frameTexture, timestamp, nv12 != nullptr))
                            NotifyUnexpected(L"encoder write failed");
                    }
                    if (sink)
                        sink(isRegion ? frameTexture : original, timestamp);
                });

            m_capture->Closed = [this] { NotifyUnexpected(L"capture source closed"); };
            m_capture->Error = [this] { NotifyUnexpected(L"capture error"); };

            // Recorded computer audio is captured after the endpoint volume,
            // so it used to be as quiet as the speakers happened to be set.
            // SystemGain cancels that volume out (and the ducking Windows
            // applies while a microphone is active) and then applies the
            // manual boost from the settings, if any.
            auto systemGain = std::make_shared<SystemGain>(
                static_cast<float>(std::pow(10.0, m_settings->systemGainDb / 20.0)),
                m_settings->autoLevel);

            if (micEnabled && systemEnabled)
            {
                auto mixer = std::make_shared<AudioMixer>(
                    [recorder](uint8_t const* data, uint32_t bytes, int64_t timestamp)
                    {
                        recorder->WriteAudio(data, bytes, timestamp);
                    });
                mixer->Start();
                m_mixer = mixer;

                auto micDevice = m_settings->audioSource == L"default"
                    ? std::wstring{}
                    : m_settings->audioSource;
                m_audio = std::make_unique<WasapiCapture>(
                    micDevice,
                    false,
                    [this, mixer](uint8_t const* data, uint32_t bytes, int64_t)
                    {
                        if (m_microphoneEnabled)
                        {
                            UpdatePeak(m_microphoneLevel, data, bytes);
                            mixer->AddMicrophone(data, bytes, 0);
                        }
                        else
                        {
                            m_microphoneLevel = 0.0f;
                            auto& silence = SilenceBuffer(bytes);
                            mixer->AddMicrophone(silence.data(), bytes, 0);
                        }
                    });
                m_loopback = std::make_unique<WasapiCapture>(
                    std::wstring{},
                    true,
                    [this, mixer, systemGain](uint8_t const* data, uint32_t bytes, int64_t)
                    {
                        if (m_systemEnabled)
                        {
                            auto gain = systemGain->Next();
                            if (gain != 1.0f)
                                data = GainBuffer(data, bytes, gain);
                            UpdatePeak(m_systemLevel, data, bytes);
                            mixer->AddSystem(data, bytes, 0);
                        }
                        else
                        {
                            m_systemLevel = 0.0f;
                            auto& silence = SilenceBuffer(bytes);
                            mixer->AddSystem(silence.data(), bytes, 0);
                        }
                    });

                auto micStarted = m_audio->Start();
                auto systemStarted = m_loopback->Start();
                if (!micStarted)
                {
                    Log(L"Microphone capture failed; continuing with system audio");
                    m_audio.reset();
                }
                if (!systemStarted)
                {
                    Log(L"System audio capture failed; continuing with microphone");
                    m_loopback.reset();
                }
                if (!micStarted && !systemStarted)
                {
                    mixer->Stop();
                    m_mixer.reset();
                }
                else
                {
                    Log(L"Audio capture started (microphone + system)");
                }
            }
            else if (micEnabled)
            {
                auto micDevice = m_settings->audioSource == L"default"
                    ? std::wstring{}
                    : m_settings->audioSource;
                m_audio = std::make_unique<WasapiCapture>(
                    micDevice,
                    false,
                    [this, recorder](uint8_t const* data, uint32_t bytes, int64_t timestamp)
                    {
                        if (m_microphoneEnabled)
                        {
                            UpdatePeak(m_microphoneLevel, data, bytes);
                            recorder->WriteAudio(data, bytes, timestamp);
                        }
                        else
                        {
                            m_microphoneLevel = 0.0f;
                            auto& silence = SilenceBuffer(bytes);
                            recorder->WriteAudio(silence.data(), bytes, timestamp);
                        }
                    });

                if (!m_audio->Start())
                {
                    Log(L"Audio capture failed; continuing without audio");
                    m_audio.reset();
                }
                else
                {
                    Log(L"Audio capture started");
                }
            }
            else if (systemEnabled)
            {
                m_loopback = std::make_unique<WasapiCapture>(
                    std::wstring{},
                    true,
                    [this, recorder, systemGain](uint8_t const* data, uint32_t bytes, int64_t timestamp)
                    {
                        if (m_systemEnabled)
                        {
                            auto gain = systemGain->Next();
                            if (gain != 1.0f)
                                data = GainBuffer(data, bytes, gain);
                            UpdatePeak(m_systemLevel, data, bytes);
                            recorder->WriteAudio(data, bytes, timestamp);
                        }
                        else
                        {
                            m_systemLevel = 0.0f;
                            auto& silence = SilenceBuffer(bytes);
                            recorder->WriteAudio(silence.data(), bytes, timestamp);
                        }
                    });

                if (!m_loopback->Start())
                {
                    Log(L"System audio capture failed; continuing without audio");
                    m_loopback.reset();
                }
                else
                {
                    Log(L"System audio capture started");
                }
            }

            m_capture->Start();
            Log(L"Capture started");
            m_active = true;
            return true;
        }
        catch (std::exception const& ex)
        {
            Log(L"Start exception: " + std::wstring(winrt::to_hstring(ex.what()).c_str()));
            error = winrt::to_hstring(ex.what()).c_str();
        }
        catch (...)
        {
            Log(L"Start exception: unknown");
            error = L"Recording could not start.";
        }

        m_capture.reset();
        m_audio.reset();
        m_loopback.reset();
        m_mixer.reset();
        m_scaler.reset();
        m_recorder.reset();
        if (m_usingTemp)
        {
            DeleteFileW(m_outputPath.c_str());
            m_usingTemp = false;
        }
        m_active = false;
        return false;
    }

    int64_t RecordingController::MillisecondsSinceLastFrame() const
    {
        auto last = m_lastFrameTick.load();
        if (last == 0)
            return -1;
        auto now = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count();
        return now - last;
    }

    void RecordingController::SetPaused(bool paused)
    {
        if (m_recorder)
            m_recorder->SetPaused(paused);
    }

    void RecordingController::SetMicrophoneEnabled(bool enabled)
    {
        m_microphoneEnabled = enabled;
        if (!enabled)
            m_microphoneLevel = 0.0f;
    }

    bool RecordingController::ToggleMicrophone()
    {
        auto enabled = !m_microphoneEnabled.load();
        SetMicrophoneEnabled(enabled);
        return enabled;
    }

    bool RecordingController::ToggleSystemAudio()
    {
        auto enabled = !m_systemEnabled.load();
        m_systemEnabled = enabled;
        if (!enabled)
            m_systemLevel = 0.0f;
        return enabled;
    }

    void RecordingController::SetUnexpectedStopHandler(
        std::function<void(std::wstring const&)> handler)
    {
        m_unexpectedStop = std::move(handler);
    }

    void RecordingController::NotifyUnexpected(std::wstring const& reason)
    {
        if (!m_active || m_unexpectedNotified.exchange(true))
            return;

        Log(L"Unexpected stop: " + reason);
        if (m_unexpectedStop)
            m_unexpectedStop(reason);
    }

    void RecordingController::Stop()
    {
        // Shutdown path: finalize in place, no rename, drop the file only
        // when the muxer reports a real failure.
        std::wstring error;
        StopAndCommit(std::wstring{}, error);
    }

    bool RecordingController::StopAndCommit(
        std::wstring const& finalPath,
        std::wstring& error)
    {
        // Phase 1 (quick, serialised): stop the sources and take exclusive
        // ownership of the recorder and the output path. After this section
        // a new recording can start even while the finalize below is still
        // running (or stuck) for the previous one.
        std::shared_ptr<Mp4Recorder> recorder;
        std::wstring outputPath;
        bool usingTemp = false;
        {
            std::lock_guard lock(m_stateMutex);
            if (!m_active && !m_recorder)
                return true; // nothing was running

            m_active = false;
            if (m_capture)
                m_capture->Stop();
            if (m_audio)
                m_audio->Stop();
            if (m_loopback)
                m_loopback->Stop();
            if (m_mixer)
                m_mixer->Stop();

            m_capture.reset();
            m_audio.reset();
            m_loopback.reset();
            m_mixer.reset();

            recorder = std::move(m_recorder);
            m_scaler.reset();
            m_converter.reset();
            outputPath = m_outputPath;
            usingTemp = m_usingTemp && !m_outputPath.empty();
            m_outputPath.clear();
            m_usingTemp = false;
            m_framesWritten = 0;
        }

        if (!recorder)
            return true;

        if (usingTemp && finalPath.empty())
        {
            error = L"No output filename was selected.";
            return false;
        }

        // Phase 2 (potentially slow, unserialised): finalize the MP4 and
        // move it to its final name. Callers run this off their UI thread so
        // a stuck encoder cannot freeze the app.
        auto finalized = recorder->Finalize();
        if (!finalized)
        {
            Log(L"Recorder: finalize failed; removing unusable output");
            if (!outputPath.empty())
                DeleteFileW(outputPath.c_str());
            error = L"The recording could not be finalized correctly.";
            return false;
        }

        if (!usingTemp || finalPath == outputPath)
            return true;

        try
        {
            std::filesystem::create_directories(
                std::filesystem::path(finalPath).parent_path());
        }
        catch (...)
        {
        }

        if (!MoveFileExW(outputPath.c_str(), finalPath.c_str(),
                MOVEFILE_REPLACE_EXISTING | MOVEFILE_COPY_ALLOWED))
        {
            error = L"Could not move the recording to the selected filename.";
            return false;
        }
        return true;
    }

    bool RecordingController::OutputIsFragmented() const
    {
        return m_recorder && !m_recorder->UsesRegularMp4();
    }

    bool RecordingController::CommitOutput(
        std::wstring const& finalPath,
        std::wstring& error)
    {
        if (finalPath.empty())
        {
            error = L"No output filename was selected.";
            return false;
        }

        if (!m_usingTemp)
        {
            m_outputPath = finalPath;
            return true;
        }

        try
        {
            std::filesystem::create_directories(
                std::filesystem::path(finalPath).parent_path());
        }
        catch (...)
        {
        }

        if (!MoveFileExW(
                m_outputPath.c_str(),
                finalPath.c_str(),
                MOVEFILE_REPLACE_EXISTING | MOVEFILE_COPY_ALLOWED))
        {
            error = L"Could not move the recording to the selected filename.";
            return false;
        }

        m_outputPath = finalPath;
        m_usingTemp = false;
        return true;
    }

    void RecordingController::DiscardTemporaryOutput()
    {
        if (!m_usingTemp)
            return;
        DeleteFileW(m_outputPath.c_str());
        m_outputPath.clear();
        m_usingTemp = false;
    }
}
