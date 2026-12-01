#pragma once

#include "app/Settings.h"
#include "capture/SourceEnumerator.h"

#include <d3d11.h>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <winrt/base.h>

namespace recrec
{
    class Mp4Recorder;
    class FrameScaler;
    class Nv12Converter;

    class RecordingController
    {
    public:
        using FrameSink = std::function<void(ID3D11Texture2D*, int64_t)>;

        explicit RecordingController(std::shared_ptr<Settings> settings);
        ~RecordingController();

        bool Start(SourceInfo const& source, FrameSink frameSink, std::wstring& error);
        void Stop();
        // Stops the sources, finalizes the MP4 and moves it to finalPath.
        // The finalize runs after the shared state has been handed over, so
        // it can safely take arbitrarily long (a new recording can start,
        // and the UI thread never blocks on it).
        bool StopAndCommit(std::wstring const& finalPath, std::wstring& error);
        void SetPaused(bool paused);
        void SetMicrophoneEnabled(bool enabled);
        bool ToggleMicrophone();
        bool ToggleSystemAudio();
        bool MicrophoneEnabled() const { return m_microphoneEnabled.load(); }
        bool SystemAudioEnabled() const { return m_systemEnabled.load(); }
        float MicrophoneLevel() const { return m_microphoneLevel.load(); }
        int64_t FramesWritten() const { return m_framesWritten.load(); }
        int64_t MillisecondsSinceLastFrame() const;
        float SystemLevel() const { return m_systemLevel.load(); }
        void SetUnexpectedStopHandler(std::function<void(std::wstring const&)> handler);
        bool CommitOutput(std::wstring const& finalPath, std::wstring& error);
        void DiscardTemporaryOutput();

        bool IsRecording() const { return m_active; }
        bool UsingTemporaryOutput() const { return m_usingTemp; }
        std::wstring const& OutputPath() const { return m_outputPath; }
        // True when the current output is fragmented MP4 (playable even if
        // the finalize never completes).
        bool OutputIsFragmented() const;

        static std::wstring BuildOutputPath(Settings const& settings, SourceInfo const& source);

    private:
        std::shared_ptr<Settings> m_settings;
        std::shared_ptr<Mp4Recorder> m_recorder;
        std::shared_ptr<FrameScaler> m_scaler;
        std::shared_ptr<class Nv12Converter> m_converter;
        std::unique_ptr<class WgcCapture> m_capture;
        std::unique_ptr<class WasapiCapture> m_audio;
        std::unique_ptr<class WasapiCapture> m_loopback;
        std::shared_ptr<class AudioMixer> m_mixer;
        std::wstring m_outputPath;
        bool m_active = false;
        bool m_usingTemp = false;
        std::function<void(std::wstring const&)> m_unexpectedStop;
        std::atomic_bool m_unexpectedNotified{ false };
        // Serialises Start() against the teardown half of StopAndCommit().
        std::mutex m_stateMutex;
        std::atomic_bool m_microphoneEnabled{ true };
        std::atomic_bool m_systemEnabled{ true };
        std::atomic<float> m_microphoneLevel{ 0.0f };
        std::atomic<float> m_systemLevel{ 0.0f };
        std::atomic<int64_t> m_framesWritten{ 0 };
        std::atomic<int64_t> m_lastFrameTick{ 0 };
        void NotifyUnexpected(std::wstring const& reason);
    };
}
