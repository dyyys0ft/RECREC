#include "audio/AudioMixer.h"

#include "util/Log.h"

#include <algorithm>
#include <chrono>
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
    }

    AudioMixer::AudioMixer(Output output)
        : m_output(std::move(output))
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

        while (m_running)
        {
            bool hasData = false;
            {
                std::lock_guard lock(m_mutex);
                hasData = !m_microphone.empty() || !m_system.empty();
            }

            if (!hasData)
            {
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
                continue;
            }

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
                            value += m_system.front();
                            m_system.pop_front();
                        }
                        // Headroom: mic + system summed at full scale clips on
                        // loud content, which sounds distorted on other devices.
                        value = static_cast<int32_t>(value * 0.7f);
                        mixed[frame * kChannels + channel] =
                            static_cast<int16_t>(std::clamp(value, -32768, 32767));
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
