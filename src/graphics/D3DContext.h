#pragma once

#include <d3d11.h>
#include <dxgi1_6.h>
#include <mutex>
#include <winrt/Windows.Graphics.DirectX.Direct3D11.h>

namespace recrec
{
    class D3DContext
    {
    public:
        static D3DContext& Instance();

        ID3D11Device* Device() const { return m_device.get(); }
        ID3D11DeviceContext* Context() const { return m_context.get(); }
        IDXGIFactory2* Factory() const { return m_factory.get(); }
        std::mutex& CommandMutex() { return m_commandMutex; }
        winrt::Windows::Graphics::DirectX::Direct3D11::IDirect3DDevice const& WinRtDevice() const
        {
            return m_winrtDevice;
        }

        D3DContext(const D3DContext&) = delete;
        D3DContext& operator=(const D3DContext&) = delete;

    private:
        D3DContext();

        winrt::com_ptr<ID3D11Device> m_device;
        winrt::com_ptr<ID3D11DeviceContext> m_context;
        winrt::com_ptr<IDXGIFactory2> m_factory;
        winrt::Windows::Graphics::DirectX::Direct3D11::IDirect3DDevice m_winrtDevice{ nullptr };
        std::mutex m_commandMutex;
    };
}
