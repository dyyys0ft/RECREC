#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <string>
#include <thread>
#include <vector>
#include <windows.h>

namespace recrec
{
    struct AudioDeviceInfo
    {
        std::wstring id;
        std::wstring name;
        bool isDefault = false;
    };

    class WasapiCapture
    {
    public:
        using AudioHandler = std::function<void(uint8_t const*, uint32_t bytes, int64_t timestampHns)>;

        WasapiCapture(std::wstring deviceId, bool loopback, AudioHandler handler);
        ~WasapiCapture();

        bool Start();
        void Stop();

        static std::vector<AudioDeviceInfo> EnumerateMicrophones();

    private:
        enum class SessionResult
        {
            Stopped,
            StartFailed,
            DeviceLost,
        };

        void ThreadMain();
        SessionResult RunSession(bool& announced);

        std::wstring m_deviceId;
        bool m_loopback = false;
        AudioHandler m_handler;
        std::thread m_thread;
        HANDLE m_ready = nullptr;
        std::atomic_bool m_running{ false };
        std::atomic_int m_state{ 0 };
        uint64_t m_framesWritten = 0;
    };
}
