#include "capture/WgcCapture.h"

#include "graphics/D3DContext.h"
#include "util/Log.h"

#include <windows.graphics.directx.direct3d11.interop.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Graphics.DirectX.Direct3D11.h>

#include <algorithm>
#include <chrono>

using namespace winrt;
using namespace winrt::Windows::Graphics::Capture;
using namespace winrt::Windows::Graphics::DirectX;

namespace recrec
{
    namespace
    {
        // CreateDirect3D11DeviceFromDXGIDevice returns an object that belongs to
        // the calling apartment. Reusing the UI-thread device from the capture
        // callback fails with RPC_E_WRONG_THREAD, so wrap the raw device again
        // on the thread that is about to recreate the frame pool.
        winrt::Windows::Graphics::DirectX::Direct3D11::IDirect3DDevice
        CurrentThreadDevice()
        {
            com_ptr<IDXGIDevice> dxgi;
            check_hresult(D3DContext::Instance().Device()->QueryInterface(
                IID_PPV_ARGS(dxgi.put())));

            com_ptr<::IInspectable> inspectable;
            check_hresult(CreateDirect3D11DeviceFromDXGIDevice(
                dxgi.get(), inspectable.put()));
            return inspectable.as<
                winrt::Windows::Graphics::DirectX::Direct3D11::IDirect3DDevice>();
        }
    }

    WgcCapture::WgcCapture(
        GraphicsCaptureItem item,
        bool captureCursor,
        int minIntervalMs,
        FrameHandler handler)
        : m_item(std::move(item))
        , m_handler(std::move(handler))
        , m_minIntervalMs(std::max(0, minIntervalMs))
    {
        m_ownerQueue =
            winrt::Microsoft::UI::Dispatching::DispatcherQueue::GetForCurrentThread();

        m_pool = Direct3D11CaptureFramePool::CreateFreeThreaded(
            D3DContext::Instance().WinRtDevice(),
            DirectXPixelFormat::B8G8R8A8UIntNormalized,
            2,
            m_item.Size());
        m_poolSize = m_item.Size();

        m_itemClosedToken = m_item.Closed(
            [this](auto const&, auto const&)
            {
                if (m_running && Closed)
                    Closed();
            });

        m_token = m_pool.FrameArrived(
            [this](Direct3D11CaptureFramePool const& sender, auto const& args)
            {
                OnFrameArrived(sender, args);
            });

        m_session = m_pool.CreateCaptureSession(m_item);
        m_session.IsCursorCaptureEnabled(captureCursor);
    }

    WgcCapture::~WgcCapture()
    {
        Stop();
        if (m_itemClosedToken.value)
        {
            try { m_item.Closed(m_itemClosedToken); } catch (...) { }
            m_itemClosedToken = {};
        }
    }

    void WgcCapture::Start()
    {
        if (m_running.exchange(true))
            return;
        m_lastTick = 0;
        m_errorLogged = false;
        m_session.StartCapture();
    }

    void WgcCapture::Stop()
    {
        if (!m_running.exchange(false))
            return;

        // Drain an in-flight frame callback before the pool and handler die.
        {
            std::lock_guard lock(m_callbackMutex);
        }

        if (m_token.value)
        {
            try { m_pool.FrameArrived(m_token); } catch (...) { }
            m_token = {};
        }
        try { m_session.Close(); } catch (...) { }
        try { m_pool.Close(); } catch (...) { }
    }

    void WgcCapture::RequestRecreate(winrt::Windows::Graphics::SizeInt32 size)
    {
        if (m_recreatePending.exchange(true))
            return;

        m_pendingSize = size;

        auto recreate = [this]
        {
            if (!m_running)
            {
                m_recreatePending = false;
                return;
            }

            auto size = m_pendingSize;
            try
            {
                m_pool.Recreate(
                    CurrentThreadDevice(),
                    DirectXPixelFormat::B8G8R8A8UIntNormalized,
                    2,
                    size);
                m_poolSize = size;
                m_lastTick = 0;
                m_recreatePending = false;
                Log(L"WGC pool recreated for new source size " +
                    std::to_wstring(size.Width) + L"x" + std::to_wstring(size.Height));
            }
            catch (winrt::hresult_error const& ex)
            {
                Log(L"WGC recreate failed: " + std::wstring(ex.message().c_str()) +
                    L" size=" + std::to_wstring(size.Width) + L"x" +
                    std::to_wstring(size.Height) + L" pool=" +
                    std::to_wstring(m_poolSize.Width) + L"x" +
                    std::to_wstring(m_poolSize.Height));
                m_recreatePending = false;
                if (Error)
                    Error();
            }
            catch (...)
            {
                Log(L"WGC recreate failed: unknown");
                m_recreatePending = false;
                if (Error)
                    Error();
            }
        };

        auto queue = m_ownerQueue;
        if (queue && queue.TryEnqueue(recreate))
            return;

        // No dispatcher (or it is shutting down): try inline and let the error
        // path report it instead of silently dropping every frame.
        m_recreatePending = false;
        recreate();
    }

    void WgcCapture::OnFrameArrived(
        Direct3D11CaptureFramePool const& sender,
        winrt::Windows::Foundation::IInspectable const&)
    {
        std::lock_guard lock(m_callbackMutex);
        if (!m_running)
            return;

        auto frame = sender.TryGetNextFrame();
        if (!frame)
            return;

        auto contentSize = frame.ContentSize();
        if (contentSize.Width > 0 && contentSize.Height > 0 &&
            (contentSize.Width != m_poolSize.Width ||
             contentSize.Height != m_poolSize.Height))
        {
            // Recreate() has to run on the thread that created the pool.
            RequestRecreate(contentSize);
            frame.Close();
            return;
        }

        auto now = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count();
        if (m_minIntervalMs > 0 && m_lastTick > 0 && now - m_lastTick < m_minIntervalMs)
        {
            frame.Close();
            return;
        }
        m_lastTick = now;

        auto timestamp = frame.SystemRelativeTime().count();

        com_ptr<ID3D11Texture2D> texture;
        try
        {
            com_ptr<Windows::Graphics::DirectX::Direct3D11::IDirect3DDxgiInterfaceAccess> access;
            check_hresult(get_unknown(frame.Surface())->QueryInterface(IID_PPV_ARGS(access.put())));
            check_hresult(access->GetInterface(IID_PPV_ARGS(texture.put())));

            if (m_running && m_handler)
                m_handler(texture, timestamp);
        }
        catch (winrt::hresult_error const& ex)
        {
            if (!m_errorLogged)
            {
                m_errorLogged = true;
                Log(L"WGC frame error: " + std::wstring(ex.message().c_str()));
            }
            if (Error)
                Error();
        }
        catch (std::exception const& ex)
        {
            if (!m_errorLogged)
            {
                m_errorLogged = true;
                Log(L"WGC frame error: " +
                    std::wstring(winrt::to_hstring(ex.what()).c_str()));
            }
            if (Error)
                Error();
        }
        catch (...)
        {
            if (!m_errorLogged)
            {
                m_errorLogged = true;
                Log(L"WGC frame error: unknown");
            }
            if (Error)
                Error();
        }

        frame.Close();
    }
}
