#include "encoding/Mp4Recorder.h"

#include "graphics/D3DContext.h"
#include "util/Log.h"

#include <codecapi.h>
#include <mfapi.h>
#include <mferror.h>
#include <mftransform.h>
#include <winrt/base.h>

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <vector>

using namespace winrt;

namespace recrec
{
    namespace
    {
        constexpr int kAudioRate = 48000;
        constexpr int kAudioChannels = 2;
        constexpr int kAudioBlock = kAudioChannels * sizeof(int16_t);

        void SetSize(IMFMediaType* type, REFGUID key, UINT32 width, UINT32 height)
        {
            check_hresult(MFSetAttributeSize(type, key, width, height));
        }

        std::wstring HResultText(HRESULT hr)
        {
            wchar_t buffer[32]{};
            swprintf_s(buffer, L"0x%08X", static_cast<unsigned>(hr));
            return buffer;
        }
    }

    Mp4Recorder::Mp4Recorder(std::wstring path, int width, int height, int fps, int bitrate,
        std::wstring codec)
        : m_path(std::move(path))
        , m_width(width)
        , m_height(height)
        , m_fps(std::max(1, fps))
        , m_bitrate(std::max(1'000'000, bitrate))
        , m_preferHevc(codec == L"hevc")
    {
    }

    Mp4Recorder::~Mp4Recorder()
    {
        Finalize();
    }

    bool Mp4Recorder::Initialize(bool withAudio)
    {
        std::filesystem::create_directories(std::filesystem::path(m_path).parent_path());
        m_writeErrorLogged = false;
        m_sizeErrorLogged = false;
        m_slowWriteLogged = false;
        m_audioDropLogged = false;
        m_audioWriteErrorLogged = false;
        m_audioEnabled = false;
        m_audioPaused = false;
        m_audioPauseOffset = 0;
        m_forceH264 = false;
        m_forceRegularMp4 = false;

        // Prefer the smallest output: HEVC gives ~40 % smaller files at the
        // same quality. Not every driver/container combination accepts it, so
        // each variant is tried in order until one works.
        struct Attempt
        {
            bool hardware;
            bool hevc;
            bool regularMp4;
            wchar_t const* label;
        };
        static Attempt const attemptsHevc[] = {
            { true, true, false, L"hardware HEVC (fragmented MP4)" },
            { true, true, true, L"hardware HEVC (regular MP4)" },
            { true, false, false, L"hardware H.264 (fragmented MP4)" },
            { true, false, true, L"hardware H.264 (regular MP4)" },
            { false, false, false, L"software H.264 (fragmented MP4)" },
        };
        static Attempt const attemptsH264[] = {
            { true, false, false, L"hardware H.264 (fragmented MP4)" },
            { true, false, true, L"hardware H.264 (regular MP4)" },
            { false, false, false, L"software H.264 (fragmented MP4)" },
        };

        auto const* attemptList = m_preferHevc ? attemptsHevc : attemptsH264;
        auto const attemptCount = m_preferHevc
            ? static_cast<int>(std::size(attemptsHevc))
            : static_cast<int>(std::size(attemptsH264));

        for (int attemptIndex = 0; attemptIndex < attemptCount; ++attemptIndex)
        {
            auto const& attempt = attemptList[attemptIndex];
            m_forceH264 = !attempt.hevc;
            m_forceRegularMp4 = attempt.regularMp4;
            Log(std::wstring(L"SinkWriter: trying ") + attempt.label);
            try
            {
                if (CreateWriter(attempt.hardware, withAudio))
                {
                    if (m_hasAudio)
                        StartAudioWriter();
                    Log(L"SinkWriter: ready");
                    return true;
                }
            }
            catch (std::exception const& ex)
            {
                Log(L"SinkWriter exception: " + std::wstring(winrt::to_hstring(ex.what()).c_str()));
            }
            catch (...)
            {
                Log(L"SinkWriter exception: unknown");
            }

            Log(L"SinkWriter: attempt failed");
            m_writer = nullptr;
            m_hasAudio = false;
            m_audioEnabled = false;
            m_videoStream = 0;
            m_audioStream = 0;
            DeleteFileW(m_path.c_str());
        }
        return false;
    }

    bool Mp4Recorder::CreateWriter(bool hardware, bool withAudio)
    {
        com_ptr<IMFAttributes> attributes;
        if (FAILED(MFCreateAttributes(attributes.put(), 4)))
            return false;

        attributes->SetUINT32(MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, hardware ? TRUE : FALSE);
        // Do not let WriteSample block: the writer interleaves audio and video
        // and, when it waits for the other stream, it holds our mutex, which
        // freezes the capture and the audio queue (seen as "audio queue
        // overflow" and a recording that never finalizes). The encoder keeps
        // up easily for screen content; if it ever falls behind, frames are
        // buffered instead of blocking the recorder.
        attributes->SetUINT32(MF_SINK_WRITER_DISABLE_THROTTLING, TRUE);

        // Fragmented MP4: the file stays playable up to the last complete
        // fragment even if the app is killed mid-recording. One-second
        // fragments keep the worst-case loss small on a crash.
        if (!m_forceRegularMp4)
        {
            attributes->SetGUID(MF_TRANSCODE_CONTAINERTYPE, MFTranscodeContainerType_FMPEG4);
            attributes->SetUINT64(MF_MPEG4SINK_MIN_FRAGMENT_DURATION, 1 * 10'000'000ull);
        }
        else
        {
            attributes->SetGUID(MF_TRANSCODE_CONTAINERTYPE, MFTranscodeContainerType_MPEG4);
        }

        DeleteFileW(m_path.c_str());
        auto created = MFCreateSinkWriterFromURL(
            m_path.c_str(), nullptr, attributes.get(), m_writer.put());
        if (FAILED(created))
        {
            // Fall back to a regular MP4 if fragmented output is unsupported.
            Log(L"SinkWriter: fragmented MP4 unavailable, using regular MP4");
            attributes->DeleteItem(MF_TRANSCODE_CONTAINERTYPE);
            attributes->DeleteItem(MF_MPEG4SINK_MIN_FRAGMENT_DURATION);
            DeleteFileW(m_path.c_str());
            created = MFCreateSinkWriterFromURL(
                m_path.c_str(), nullptr, attributes.get(), m_writer.put());
        }
        if (FAILED(created))
        {
            Log(L"SinkWriter: MFCreateSinkWriterFromURL failed");
            return false;
        }

        // Video output: H.264 in MP4.
        // HEVC (H.265) gives roughly half the file size at the same quality
        // and the same GPU cost. Falls back to H.264 when unsupported.
        auto makeVideoOut = [this](bool hevc, com_ptr<IMFMediaType>& type)
        {
            if (FAILED(MFCreateMediaType(type.put())))
                return false;
            type->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
            type->SetGUID(MF_MT_SUBTYPE, hevc ? MFVideoFormat_HEVC : MFVideoFormat_H264);
            type->SetUINT32(MF_MT_AVG_BITRATE, static_cast<UINT32>(
                hevc ? m_bitrate * 3 / 5 : m_bitrate));
            type->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
            if (hevc)
            {
                // Main profile 8-bit: the only one the fragmented MP4 sink
                // accepts on every Windows build.
                type->SetUINT32(MF_MT_MPEG2_PROFILE, eAVEncH265VProfile_Main_420_8);
            }
            else
            {
                type->SetUINT32(MF_MT_MPEG2_PROFILE, eAVEncH264VProfile_High);
            }
            SetSize(type.get(), MF_MT_FRAME_SIZE, m_width, m_height);
            check_hresult(MFSetAttributeRatio(type.get(), MF_MT_FRAME_RATE, m_fps, 1));
            check_hresult(MFSetAttributeRatio(type.get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1));
            return true;
        };

        com_ptr<IMFMediaType> videoOut;
        auto wantHevc = !m_forceH264;
        if (!makeVideoOut(wantHevc, videoOut))
            return false;
        HRESULT addStreamResult = m_writer->AddStream(videoOut.get(), &m_videoStream);
        if (FAILED(addStreamResult))
        {
            Log(L"SinkWriter: AddStream(video) failed " + HResultText(addStreamResult));
            if (wantHevc)
            {
                Log(L"SinkWriter: HEVC stream unavailable, retrying with H.264");
                m_forceH264 = true;
                return false;
            }
            return false;
        }
        Log(wantHevc ? L"SinkWriter: HEVC video" : L"SinkWriter: H.264 video");
        // Video input: top-down BGRA from the WGC frame.
        com_ptr<IMFMediaType> videoIn;
        if (FAILED(MFCreateMediaType(videoIn.put())))
            return false;

        videoIn->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
        videoIn->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12);
        videoIn->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
        videoIn->SetUINT32(MF_MT_DEFAULT_STRIDE, static_cast<UINT32>(m_width));
        SetSize(videoIn.get(), MF_MT_FRAME_SIZE, m_width, m_height);
        check_hresult(MFSetAttributeRatio(videoIn.get(), MF_MT_FRAME_RATE, m_fps, 1));
        check_hresult(MFSetAttributeRatio(videoIn.get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1));

        auto setInputResult = m_writer->SetInputMediaType(m_videoStream, videoIn.get(), nullptr);
        if (FAILED(setInputResult))
        {
            Log(L"SinkWriter: SetInputMediaType(video) failed " + HResultText(setInputResult) +
                (wantHevc ? L" (HEVC)" : L" (H.264)"));
            if (!m_forceH264)
                m_forceH264 = true;
            return false;
        }

        m_hasAudio = false;
        m_audioEnabled = false;
        if (withAudio)
        {
            com_ptr<IMFMediaType> audioOut;
            if (SUCCEEDED(MFCreateMediaType(audioOut.put())))
            {
                audioOut->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
                audioOut->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_AAC);
                audioOut->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
                audioOut->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, kAudioRate);
                audioOut->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, kAudioChannels);
                audioOut->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, 24'000);
                audioOut->SetUINT32(MF_MT_AAC_PAYLOAD_TYPE, 0);
                audioOut->SetUINT32(MF_MT_AAC_AUDIO_PROFILE_LEVEL_INDICATION, 0x29);

                if (SUCCEEDED(m_writer->AddStream(audioOut.get(), &m_audioStream)))
                {
                    com_ptr<IMFMediaType> audioIn;
                    if (SUCCEEDED(MFCreateMediaType(audioIn.put())))
                    {
                        audioIn->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
                        audioIn->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_PCM);
                        audioIn->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
                        audioIn->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, kAudioRate);
                        audioIn->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, kAudioChannels);
                        audioIn->SetUINT32(MF_MT_AUDIO_BLOCK_ALIGNMENT, kAudioBlock);
                        audioIn->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, kAudioRate * kAudioBlock);

                        if (SUCCEEDED(m_writer->SetInputMediaType(
                                m_audioStream, audioIn.get(), nullptr)))
                        {
                            m_hasAudio = true;
                            m_audioEnabled = true;
                            m_audioPaused = false;
                            m_audioPauseOffset = 0;
                        }
                    }
                }
            }
        }

        auto beginResult = m_writer->BeginWriting();
        if (FAILED(beginResult))
        {
            Log(L"SinkWriter: BeginWriting failed " + HResultText(beginResult) +
                (wantHevc ? L" (HEVC)" : L" (H.264)"));
            if (!m_forceH264)
                m_forceH264 = true;
            return false;
        }
        return true;
    }

    bool Mp4Recorder::WriteVideo(ID3D11Texture2D* texture, int64_t timestampHns, bool nv12)
    {
        if (!texture || !m_writer)
            return false;

        // Test hook (RECREC_TEST_ENCODER_STALL_MS): stalls the frame path
        // once per process, emulating an overloaded encoder so the UI stall
        // warning can be verified end to end.
        static std::atomic<bool> stallHookChecked{ false };
        if (!stallHookChecked.exchange(true))
        {
            wchar_t value[16]{};
            auto size = GetEnvironmentVariableW(
                L"RECREC_TEST_ENCODER_STALL_MS", value, 16);
            if (size > 0)
            {
                auto ms = wcstol(value, nullptr, 10);
                if (ms > 0)
                {
                    Log(L"Recorder: test encoder stall " + std::to_wstring(ms) + L"ms");
                    Sleep(static_cast<DWORD>(ms));
                }
            }
        }

        // The MP4 muxer interleaves audio and video. If a video sample is
        // handed over while the matching audio is still queued, the muxer can
        // block inside WriteSample; the audio thread would then be waiting for
        // this same mutex and the whole recording would freeze. Writing the
        // queued audio first keeps the muxer fed and removes that deadlock.
        PumpAudio();

        std::lock_guard lock(m_mutex);
        if (m_paused)
            return true;

        auto& d3d = D3DContext::Instance();
        std::lock_guard command(d3d.CommandMutex());

        D3D11_TEXTURE2D_DESC sourceDescription{};
        texture->GetDesc(&sourceDescription);
        if (sourceDescription.Width != static_cast<UINT>(m_width) ||
            sourceDescription.Height != static_cast<UINT>(m_height))
        {
            if (!m_sizeErrorLogged)
            {
                m_sizeErrorLogged = true;
                Log(L"Recorder: frame size mismatch: " +
                    std::to_wstring(sourceDescription.Width) + L"x" +
                    std::to_wstring(sourceDescription.Height) + L" vs " +
                    std::to_wstring(m_width) + L"x" + std::to_wstring(m_height));
            }
            return false;
        }

        auto context = d3d.Context();
        auto bytes = static_cast<DWORD>(m_width * m_height * 3 / 2);
        com_ptr<IMFMediaBuffer> buffer;
        HRESULT hr = MFCreateMemoryBuffer(bytes, buffer.put());
        if (FAILED(hr))
            return false;

        BYTE* destination = nullptr;
        hr = buffer->Lock(&destination, nullptr, nullptr);
        if (FAILED(hr))
            return false;

        if (nv12)
        {
            if (!m_stagingNv12)
            {
                Log(L"Recorder: first video frame (NV12)");
                D3D11_TEXTURE2D_DESC description{};
                description.Width = static_cast<UINT>(m_width);
                description.Height = static_cast<UINT>(m_height);
                description.MipLevels = 1;
                description.ArraySize = 1;
                description.Format = DXGI_FORMAT_NV12;
                description.SampleDesc.Count = 1;
                description.Usage = D3D11_USAGE_STAGING;
                description.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
                if (FAILED(d3d.Device()->CreateTexture2D(
                        &description, nullptr, m_stagingNv12.put())))
                {
                    buffer->Unlock();
                    return false;
                }
            }

            context->CopyResource(m_stagingNv12.get(), texture);
            if (!m_readbackQuery)
            {
                D3D11_QUERY_DESC queryDescription{};
                queryDescription.Query = D3D11_QUERY_EVENT;
                d3d.Device()->CreateQuery(&queryDescription, m_readbackQuery.put());
            }
            if (m_readbackQuery)
            {
                // Wait for the copy without spinning: under load a busy Map
                // wait burns CPU time that the encoder does not need.
                context->End(m_readbackQuery.get());
                context->Flush();
                for (int i = 0; i < 50; ++i)
                {
                    if (context->GetData(m_readbackQuery.get(), nullptr, 0, 0) == S_OK)
                        break;
                    Sleep(1);
                }
            }

            D3D11_MAPPED_SUBRESOURCE mapped{};
            if (FAILED(context->Map(m_stagingNv12.get(), 0, D3D11_MAP_READ, 0, &mapped)))
            {
                Log(L"Recorder: NV12 staging map failed");
                buffer->Unlock();
                return false;
            }

            auto rowBytes = static_cast<size_t>(m_width);
            for (int y = 0; y < m_height; ++y)
            {
                memcpy(destination + static_cast<size_t>(y) * rowBytes,
                    static_cast<BYTE*>(mapped.pData) +
                        static_cast<size_t>(y) * mapped.RowPitch,
                    rowBytes);
            }

            auto uvSource = static_cast<BYTE*>(mapped.pData) +
                mapped.RowPitch * m_height;
            auto uvDestination = destination +
                static_cast<size_t>(m_width) * m_height;
            for (int y = 0; y < m_height / 2; ++y)
            {
                memcpy(uvDestination + static_cast<size_t>(y) * rowBytes,
                    uvSource + static_cast<size_t>(y) * mapped.RowPitch,
                    rowBytes);
            }

            context->Unmap(m_stagingNv12.get(), 0);
        }
        else
        {
            if (!m_staging)
            {
                Log(L"Recorder: first video frame (BGRA)");
                D3D11_TEXTURE2D_DESC description{};
                description.Width = static_cast<UINT>(m_width);
                description.Height = static_cast<UINT>(m_height);
                description.MipLevels = 1;
                description.ArraySize = 1;
                description.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
                description.SampleDesc.Count = 1;
                description.Usage = D3D11_USAGE_STAGING;
                description.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
                if (FAILED(d3d.Device()->CreateTexture2D(
                        &description, nullptr, m_staging.put())))
                {
                    buffer->Unlock();
                    return false;
                }
            }

            context->CopyResource(m_staging.get(), texture);
            D3D11_MAPPED_SUBRESOURCE mapped{};
            if (FAILED(context->Map(m_staging.get(), 0, D3D11_MAP_READ, 0, &mapped)))
            {
                Log(L"Recorder: staging map failed");
                buffer->Unlock();
                return false;
            }

            auto source = static_cast<uint8_t const*>(mapped.pData);
            auto yPlane = destination;
            auto uvPlane = destination + static_cast<size_t>(m_width) * m_height;

            for (int y = 0; y < m_height; ++y)
            {
                auto row = source + static_cast<size_t>(y) * mapped.RowPitch;
                auto out = yPlane + static_cast<size_t>(y) * m_width;
                for (int x = 0; x < m_width; ++x)
                {
                    auto pixel = row + x * 4;
                    int b = pixel[0];
                    int g = pixel[1];
                    int r = pixel[2];
                    auto luma = ((47 * r + 157 * g + 16 * b + 128) >> 8) + 16;
                    out[x] = static_cast<uint8_t>(std::clamp(luma, 16, 235));
                }
            }

            for (int y = 0; y < m_height; y += 2)
            {
                auto row0 = source + static_cast<size_t>(y) * mapped.RowPitch;
                auto row1 = source + static_cast<size_t>(y + 1) * mapped.RowPitch;
                auto uv = uvPlane + static_cast<size_t>(y / 2) * m_width;
                for (int x = 0; x < m_width; x += 2)
                {
                    int b = (row0[x * 4] + row0[x * 4 + 4] +
                        row1[x * 4] + row1[x * 4 + 4]) >> 2;
                    int g = (row0[x * 4 + 1] + row0[x * 4 + 5] +
                        row1[x * 4 + 1] + row1[x * 4 + 5]) >> 2;
                    int r = (row0[x * 4 + 2] + row0[x * 4 + 6] +
                        row1[x * 4 + 2] + row1[x * 4 + 6]) >> 2;
                    auto u = ((-26 * r - 87 * g + 112 * b + 128) >> 8) + 128;
                    auto v = ((112 * r - 102 * g - 10 * b + 128) >> 8) + 128;
                    uv[x] = static_cast<uint8_t>(std::clamp(u, 16, 240));
                    uv[x + 1] = static_cast<uint8_t>(std::clamp(v, 16, 240));
                }
            }

            context->Unmap(m_staging.get(), 0);
        }

        buffer->Unlock();
        buffer->SetCurrentLength(bytes);

        if (m_videoStart < 0)
            m_videoStart = timestampHns - m_pauseOffsetHns;

        auto time = timestampHns - m_pauseOffsetHns - m_videoStart;
        if (time < 0)
            time = 0;

        // WGC timestamps can jitter or repeat during long recordings. Enforce a
        // strictly increasing PTS with real durations so the encoder never
        // reorders or blends frames.
        auto nominal = 10'000'000ll / m_fps;
        if (time <= m_lastVideoTime)
            time = m_lastVideoTime + 1;
        auto duration = m_lastVideoTime >= 0 ? time - m_lastVideoTime : nominal;
        if (duration <= 0)
            duration = nominal;
        m_lastVideoTime = time;

        com_ptr<IMFSample> sample;
        hr = MFCreateSample(sample.put());
        if (FAILED(hr))
            return false;

        sample->AddBuffer(buffer.get());
        sample->SetSampleTime(time);
        sample->SetSampleDuration(duration);

        auto skipEncode = [] {
            wchar_t value[8]{};
            auto size = GetEnvironmentVariableW(L"RECREC_SKIP_ENCODE", value, 8);
            return size == 1 && value[0] == L'1';
        }();
        if (skipEncode)
        {
            ++m_videoSamples;
            return true;
        }

        auto writeStart = std::chrono::steady_clock::now();
        auto writeResult = m_writer->WriteSample(m_videoStream, sample.get());
        auto writeMs = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - writeStart).count();
        if (writeMs > 250 && !m_slowWriteLogged)
        {
            m_slowWriteLogged = true;
            Log(L"Recorder: slow WriteSample " + std::to_wstring(writeMs) + L"ms");
        }
        if (FAILED(writeResult))
        {
            if (!m_writeErrorLogged)
            {
                m_writeErrorLogged = true;
                Log(L"Recorder: WriteSample(video) failed 0x" +
                    std::to_wstring(static_cast<unsigned>(writeResult)));
            }
            return false;
        }
        ++m_videoSamples;
        return true;
    }

    bool Mp4Recorder::WriteAudio(uint8_t const* data, uint32_t bytes, int64_t timestampHns)
    {
        if (!data || bytes == 0 || !m_audioEnabled.load())
            return false;

        // This path is owned by the audio queue only: it never takes m_mutex,
        // so a slow video or encoder write can never block WASAPI capture.
        std::lock_guard lock(m_audioMutex);
        if (m_audioPaused.load())
            return true;

        auto pauseOffset = m_audioPauseOffset.load();
        if (m_audioStart < 0)
            m_audioStart = timestampHns - pauseOffset;

        auto time = timestampHns - pauseOffset - m_audioStart;
        if (time < 0)
            time = 0;

        com_ptr<IMFMediaBuffer> buffer;
        if (FAILED(MFCreateMemoryBuffer(bytes, buffer.put())))
            return false;

        BYTE* destination = nullptr;
        if (FAILED(buffer->Lock(&destination, nullptr, nullptr)))
            return false;
        memcpy(destination, data, bytes);
        buffer->Unlock();
        buffer->SetCurrentLength(bytes);

        com_ptr<IMFSample> sample;
        if (FAILED(MFCreateSample(sample.put())))
            return false;

        auto frames = static_cast<int64_t>(bytes / kAudioBlock);
        sample->AddBuffer(buffer.get());
        sample->SetSampleTime(time);
        sample->SetSampleDuration(frames * 10'000'000ll / kAudioRate);

        // Queue it and return immediately: the capture thread must never wait
        // for the encoder. A dedicated thread performs the blocking write.
        m_audioQueuedFrames += frames;
        m_audioQueue.push_back(AudioChunk{ sample, frames });

        // Safety cap (~5 s). Reaching it means the encoder stalled badly, so
        // dropping the oldest audio is the least bad option.
        while (m_audioQueuedFrames > kAudioRate * 5 && m_audioQueue.size() > 1)
        {
            auto& oldest = m_audioQueue.front();
            m_audioQueuedFrames -= oldest.Frames;
            m_audioQueue.pop_front();
            if (!m_audioDropLogged)
            {
                m_audioDropLogged = true;
                Log(L"Recorder: audio queue overflow, dropping oldest samples");
            }
        }
        m_audioCondition.notify_one();
        return true;
    }

    void Mp4Recorder::PumpAudio()
    {
        std::deque<AudioChunk> pending;
        {
            std::lock_guard audioLock(m_audioMutex);
            if (m_audioQueue.empty() || !m_audioEnabled.load())
                return;
            pending.swap(m_audioQueue);
            m_audioQueuedFrames = 0;
        }

        std::lock_guard lock(m_mutex);
        if (!m_writer)
            return;
        while (!pending.empty())
        {
            auto chunk = std::move(pending.front());
            pending.pop_front();
            if (!chunk.Sample)
                continue;
            auto result = m_writer->WriteSample(m_audioStream, chunk.Sample.get());
            if (FAILED(result) && !m_audioWriteErrorLogged.exchange(true))
                Log(L"Recorder: audio WriteSample failed " + std::to_wstring(result));
        }
    }

    void Mp4Recorder::StartAudioWriter()
    {
        if (m_audioThread.joinable())
            return;
        {
            std::lock_guard lock(m_audioMutex);
            m_audioRunning = true;
        }
        m_audioThread = std::thread([this] { AudioWriterLoop(); });
    }

    void Mp4Recorder::StopAudioWriter()
    {
        {
            std::lock_guard lock(m_audioMutex);
            if (!m_audioRunning)
                return;
            m_audioRunning = false;
        }
        m_audioCondition.notify_all();
        if (m_audioThread.joinable())
            m_audioThread.join();
    }

    void Mp4Recorder::AudioWriterLoop()
    {
        for (;;)
        {
            com_ptr<IMFSample> sample;
            DWORD stream = 0;

            {
                std::unique_lock lock(m_audioMutex);
                m_audioCondition.wait(lock, [this]
                {
                    return !m_audioRunning || !m_audioQueue.empty();
                });

                // On stop, drain what is left so the end of the recording is kept.
                if (!m_audioRunning && m_audioQueue.empty())
                    break;
                if (m_audioQueue.empty())
                    continue;

                auto chunk = std::move(m_audioQueue.front());
                m_audioQueue.pop_front();
                m_audioQueuedFrames -= chunk.Frames;
                if (m_audioQueuedFrames < 0)
                    m_audioQueuedFrames = 0;

                sample = std::move(chunk.Sample);
                stream = m_audioStream;
            }

            if (!sample)
                continue;

            // Only one thread touches the SinkWriter at a time.
            std::lock_guard writerLock(m_mutex);
            if (!m_writer)
                continue;
            auto result = m_writer->WriteSample(stream, sample.get());
            if (FAILED(result) && !m_audioWriteErrorLogged.exchange(true))
            {
                Log(L"Recorder: audio WriteSample failed " +
                    std::to_wstring(result));
            }
        }
    }

    void Mp4Recorder::SetPaused(bool paused)
    {
        std::lock_guard lock(m_mutex);
        if (paused == m_paused)
            return;

        auto now = std::chrono::duration_cast<std::chrono::duration<int64_t, std::ratio<1, 10'000'000>>>(
            std::chrono::steady_clock::now().time_since_epoch()).count();
        if (paused)
        {
            m_pauseStartedHns = now;
        }
        else if (m_pauseStartedHns > 0)
        {
            m_pauseOffsetHns += now - m_pauseStartedHns;
            m_pauseStartedHns = 0;
        }
        m_paused = paused;

        // Mirror the state for the audio queue, which cannot take this mutex.
        m_audioPauseOffset = m_pauseOffsetHns;
        m_audioPaused = paused;
    }

    bool Mp4Recorder::Finalize()
    {
        // Test hook (RECREC_TEST_FINALIZE_HANG=1): emulates a muxer that
        // never comes back, so the stop-time rescue path can be verified.
        {
            wchar_t value[8]{};
            auto size = GetEnvironmentVariableW(
                L"RECREC_TEST_FINALIZE_HANG", value, 8);
            if (size == 1 && value[0] == L'1')
            {
                Log(L"Recorder: test finalize hang requested");
                while (true)
                    Sleep(1000);
            }
        }

        // Stop accepting audio, then drain the queued samples before finalizing.
        m_audioEnabled = false;
        StopAudioWriter();

        std::lock_guard lock(m_mutex);
        auto finalized = true;
        if (m_writer)
        {
            Log(L"Recorder: finalizing");
            try
            {
                auto result = m_writer->Finalize();
                finalized = SUCCEEDED(result);
                Log(finalized ? L"Recorder: finalized" : L"Recorder: Finalize failed");
            }
            catch (std::exception const& ex)
            {
                finalized = false;
                Log(L"Recorder: finalize exception: " +
                    std::wstring(winrt::to_hstring(ex.what()).c_str()));
            }
            catch (...)
            {
                finalized = false;
                Log(L"Recorder: finalize exception: unknown");
            }
            m_writer = nullptr;
        }
        m_staging = nullptr;
        m_lastVideoTime = -1;
        m_videoStart = -1;
        {
            std::lock_guard audioLock(m_audioMutex);
            m_audioStart = -1;
            m_audioQueue.clear();
            m_audioQueuedFrames = 0;
        }
        m_hasAudio = false;
        m_audioEnabled = false;
        m_audioPaused = false;
        m_paused = false;
        m_pauseStartedHns = 0;
        m_pauseOffsetHns = 0;
        return finalized;
    }
}
