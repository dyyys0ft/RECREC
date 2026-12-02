#include "audio/AudioMixer.h"

#include "util/Log.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <vector>

namespace recrec
{
    namespace
    {
        constexpr int kSampleRate = 48000;
        constexpr int kChannels = 2;
        constexpr int kBlock = kChannels * static_cast<int>(sizeof(int16_t));
        constexpr int kFramesPerTick = 480; // 10 ms
        // If the encoder ever stalls, keep up to two seconds queued so a slow
        // write does not punch holes in the audio.
        constexpr size_t kMaxQueuedFrames = kSampleRate * 2;

        // Soft-knee limiter above -3 dBFS. Content below the knee passes at
        // unity: the previous fixed 0.7x headroom attenuated every mixed
        // recording, which is part of why recorded system audio came out much
        // quieter than the live sound. Peaks from summed or boosted sources
        // are compressed smoothly here instead of hard-clipping.
        constexpr int32_t kLimiterKnee = 23170;   // ~ -3 dBFS
        constexpr float kLimiterSpan = 9597.0f;   // 32767 - knee

        int32_t SoftLimit(int32_t value)
        {
            if (value > kLimiterKnee)
                return kLimiterKnee + static_cast<int32_t>(
                    kLimiterSpan * std::tanhf((value - kLimiterKnee) / kLimiterSpan));
            if (value < -kLimiterKnee)
                return -kLimiterKnee - static_cast<int32_t>(
                    kLimiterSpan * std::tanhf((-value - kLimiterKnee) / kLimiterSpan));
            return value;
        }
    }

    AudioMixer::AudioMixer(Output output, float systemGain)
        : m_output(std::move(output))
        , m_systemGain(systemGain > 0.0f ? systemGain : 1.0f)
    {
    }

    AudioMixer::~AudioMixer()
    {
        Stop();
    }

    void AudioMixer::Start()
    {
        if (m_running.exchange(true))
            return;
        m_outputFrames = 0;
        m_thread = std::thread([this] { ThreadMain(); });
    }

    void AudioMixer::Stop()
    {
        if (!m_running.exchange(false))
            return;
        if (m_thread.joinable())
            m_thread.join();
    }

    void AudioMixer::Append(std::deque<int16_t>& target, uint8_t const* data, uint32_t bytes)
    {
        auto samples = reinterpret_cast<int16_t const*>(data);
        auto count = bytes / sizeof(int16_t);
        for (uint32_t i = 0; i < count; ++i)
            target.push_back(samples[i]);

        auto maxSamples = kMaxQueuedFrames * kChannels;
        bool dropped = false;
        while (target.size() > maxSamples)
        {
            target.pop_front();
            target.pop_front();
            dropped = true;
        }
        if (dropped && !m_dropLogged)
        {
            m_dropLogged = true;
            Log(L"Audio: mixer queue overflow, dropped the oldest samples");
        }
    }

    void AudioMixer::AddMicrophone(uint8_t const* data, uint32_t bytes, int64_t)
    {
        std::lock_guard lock(m_mutex);
        Append(m_microphone, data, bytes);
    }

    void AudioMixer::AddSystem(uint8_t const* data, uint32_t bytes, int64_t)
    {
        std::lock_guard lock(m_mutex);
        Append(m_system, data, bytes);
    }

    void AudioMixer::ThreadMain()
    {
        std::vector<int16_t> mixed(kFramesPerTick * kChannels);

        // The output timeline must advance at exactly one tick per 10 ms of
        // wall clock (steady_clock == QPC on Windows). The previous logic
        // emitted a tick whenever either queue had data, which let the
        // timeline run ahead of real time as soon as the two capture streams
        // drifted out of phase (they are independent threads on independent
        // endpoints): each tick that found one queue empty padded it with
        // silence, so the audio track ended up longer than the video and the
        // padding ticks were audible holes (choppy sound, A/V desync). Paced
        // on the wall clock, a source that is behind contributes silence only
        // for the ticks it actually missed, and the track stays exactly as
        // long as the recording.
        // One tick = kFramesPerTick frames at kSampleRate (480 / 48000 = 10 ms).
        // The division must happen in nanoseconds: seconds / 100 truncates
        // to zero and the loop would free-run.
        auto const tickInterval = std::chrono::steady_clock::duration{
            std::chrono::nanoseconds{ int64_t{ kFramesPerTick } * 1'000'000'000 / kSampleRate }};
        auto next = std::chrono::steady_clock::now();

        while (m_running)
        {
            auto now = std::chrono::steady_clock::now();
            if (now < next)
            {
                auto nap = std::chrono::duration_cast<std::chrono::milliseconds>(next - now);
                std::this_thread::sleep_for(
                    std::min(nap + std::chrono::milliseconds(1),
                        std::chrono::milliseconds(5)));
                continue;
            }

            // Late by one or more ticks: emit them to catch up, but after a
            // long stall resynchronise instead of replaying a burst of stale
            // ticks (the captures insert their own silence past that point).
            next += tickInterval;
            if (now - next > std::chrono::milliseconds(500))
                next = now + tickInterval;

            {
                std::lock_guard lock(m_mutex);
                for (int frame = 0; frame < kFramesPerTick; ++frame)
                {
                    for (int channel = 0; channel < kChannels; ++channel)
                    {
                        int32_t value = 0;
                        if (!m_microphone.empty())
                        {
                            value += m_microphone.front();
                            m_microphone.pop_front();
                        }
                        if (!m_system.empty())
                        {
                            value += static_cast<int32_t>(
                                m_system.front() * m_systemGain);
                            m_system.pop_front();
                        }
                        mixed[frame * kChannels + channel] =
                            static_cast<int16_t>(std::clamp(SoftLimit(value), -32768, 32767));
                    }
                }
            }

            if (m_output)
            {
                auto timestamp = static_cast<int64_t>(
                    m_outputFrames * 10'000'000ull / kSampleRate);
                m_output(
                    reinterpret_cast<uint8_t const*>(mixed.data()),
                    static_cast<uint32_t>(mixed.size() * sizeof(int16_t)),
                    timestamp);
            }
            m_outputFrames += kFramesPerTick;
        }
    }
}
