#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <thread>
#include <vector>
#include <windows.h>

namespace recrec
{
    struct WebcamDevice
    {
        std::wstring id;
        std::wstring name;
    };

    class WebcamCapture
    {
    public:
        using FrameCallback = std::function<void(
            uint8_t const* data, int width, int height, int stride)>;

        WebcamCapture(std::wstring deviceId, FrameCallback callback);
        ~WebcamCapture();

        bool Start();
        void Stop();

        static std::vector<WebcamDevice> Enumerate();

    private:
        void ThreadMain();

        std::wstring m_deviceId;
        FrameCallback m_callback;
        std::thread m_thread;
        HANDLE m_ready = nullptr;
        std::atomic_bool m_running{ false };
        std::atomic_int m_state{ 0 };
    };
}
