#pragma once

#include <atomic>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <thread>

namespace recrec
{
    class AudioMixer
    {
    public:
        using Output = std::function<void(uint8_t const*, uint32_t, int64_t)>;

        // The system source arrives already at the right level: the loopback
        // callback applies the manual boost and the endpoint-volume
        // compensation before calling AddSystem.
        explicit AudioMixer(Output output);
        ~AudioMixer();

        void Start();
        void Stop();

        void AddMicrophone(uint8_t const* data, uint32_t bytes, int64_t timestamp);
        void AddSystem(uint8_t const* data, uint32_t bytes, int64_t timestamp);

    private:
        void ThreadMain();
        void Append(std::deque<int16_t>& target, uint8_t const* data, uint32_t bytes);

        Output m_output;
        std::thread m_thread;
        std::atomic_bool m_running{ false };
        std::mutex m_mutex;
        std::deque<int16_t> m_microphone;
        std::deque<int16_t> m_system;
        uint64_t m_outputFrames = 0;
        bool m_dropLogged = false;
    };
}
