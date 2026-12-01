#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <d3d11.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mutex>
#include <string>
#include <thread>
#include <winrt/base.h>

namespace recrec
{
    class Mp4Recorder
    {
    public:
        Mp4Recorder(std::wstring path, int width, int height, int fps, int bitrate,
            std::wstring codec = L"h264");
        ~Mp4Recorder();

        bool Initialize(bool withAudio);
        bool WriteVideo(ID3D11Texture2D* texture, int64_t timestampHns, bool nv12 = false);
        bool WriteAudio(uint8_t const* data, uint32_t bytes, int64_t timestampHns);
        void SetPaused(bool paused);
        bool Finalize();
        // True when the output is a regular (non fragmented) MP4: a file that
        // was never finalized has no moov index and is not playable as-is.
        // Fragmented output stays playable up to the last written fragment.
        bool UsesRegularMp4() const { return m_forceRegularMp4; }

        bool IsOpen() const { return m_writer != nullptr; }
        int64_t VideoSamples() const { return m_videoSamples; }
        std::wstring const& Path() const { return m_path; }

    private:
        bool CreateWriter(bool hardware, bool withAudio);
        void StartAudioWriter();
        void StopAudioWriter();
        void AudioWriterLoop();
        void PumpAudio();

        struct AudioChunk
        {
            winrt::com_ptr<IMFSample> Sample;
            int64_t Frames = 0;
        };

        std::wstring m_path;
        int m_width = 0;
        int m_height = 0;
        int m_fps = 30;
        int m_bitrate = 6'000'000;

        winrt::com_ptr<IMFSinkWriter> m_writer;
        winrt::com_ptr<ID3D11Texture2D> m_staging;
        winrt::com_ptr<ID3D11Texture2D> m_stagingNv12;
        winrt::com_ptr<ID3D11Query> m_readbackQuery;
        DWORD m_videoStream = 0;
        DWORD m_audioStream = 0;
        bool m_hasAudio = false;
        int64_t m_lastVideoTime = -1;
        int64_t m_videoStart = -1;
        int64_t m_audioStart = -1;
        bool m_writeErrorLogged = false;
        bool m_sizeErrorLogged = false;
        bool m_slowWriteLogged = false;
        int64_t m_videoSamples = 0;
        bool m_forceH264 = false;
        bool m_forceRegularMp4 = false;
        bool m_preferHevc = false;
        bool m_paused = false;
        int64_t m_pauseStartedHns = 0;
        int64_t m_pauseOffsetHns = 0;
        std::mutex m_mutex;

        // Audio is queued and written by its own thread: the capture thread
        // must never block on the encoder (it would overflow the WASAPI buffer
        // and the recording would sound choppy on slower machines). The queue
        // has its own mutex so the capture path never waits for the video.
        std::mutex m_audioMutex;
        std::deque<AudioChunk> m_audioQueue;
        std::condition_variable m_audioCondition;
        std::thread m_audioThread;
        bool m_audioRunning = false;
        bool m_audioDropLogged = false;
        std::atomic_bool m_audioWriteErrorLogged{ false };
        std::atomic_bool m_audioEnabled{ false };
        std::atomic_bool m_audioPaused{ false };
        std::atomic<int64_t> m_audioPauseOffset{ 0 };
        int64_t m_audioQueuedFrames = 0;
    };
}
