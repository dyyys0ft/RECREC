#pragma once

#include <atomic>
#include <cstdint>
#include <d3d11.h>
#include <functional>
#include <mutex>
#include <winrt/Microsoft.UI.Dispatching.h>
#include <winrt/base.h>
#include <winrt/Windows.Graphics.Capture.h>

namespace recrec
{
    class WgcCapture
    {
    public:
        using FrameHandler = std::function<void(
            winrt::com_ptr<ID3D11Texture2D> const&, int64_t)>;

        WgcCapture(
            winrt::Windows::Graphics::Capture::GraphicsCaptureItem item,
            bool captureCursor,
            int minIntervalMs,
            FrameHandler handler);
        ~WgcCapture();

        void Start();
        void Stop();

        std::function<void()> Closed;
        std::function<void()> Error;

    private:
        void OnFrameArrived(
            winrt::Windows::Graphics::Capture::Direct3D11CaptureFramePool const& sender,
            winrt::Windows::Foundation::IInspectable const& args);
        void RequestRecreate(winrt::Windows::Graphics::SizeInt32 size);

        winrt::Windows::Graphics::Capture::GraphicsCaptureItem m_item{ nullptr };
        winrt::Windows::Graphics::Capture::Direct3D11CaptureFramePool m_pool{ nullptr };
        winrt::Windows::Graphics::Capture::GraphicsCaptureSession m_session{ nullptr };
        winrt::event_token m_token{};
        winrt::event_token m_itemClosedToken{};
        winrt::Windows::Graphics::SizeInt32 m_poolSize{};
        FrameHandler m_handler;
        int m_minIntervalMs = 0;
        int64_t m_lastTick = 0;
        std::atomic_bool m_running{ false };
        std::atomic_bool m_recreatePending{ false };
        winrt::Windows::Graphics::SizeInt32 m_pendingSize{};
        winrt::Microsoft::UI::Dispatching::DispatcherQueue m_ownerQueue{ nullptr };
        std::mutex m_callbackMutex;
        bool m_errorLogged = false;
    };
}
