#include "graphics/D3DContext.h"

#include <d3d10.h>
#include <windows.graphics.directx.direct3d11.interop.h>
#include <winrt/base.h>

#include <iterator>

using namespace winrt;

namespace recrec
{
    D3DContext& D3DContext::Instance()
    {
        static D3DContext context;
        return context;
    }

    D3DContext::D3DContext()
    {
        const D3D_FEATURE_LEVEL levels[] = {
            D3D_FEATURE_LEVEL_11_1,
            D3D_FEATURE_LEVEL_11_0,
            D3D_FEATURE_LEVEL_10_1,
            D3D_FEATURE_LEVEL_10_0,
        };

        UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_VIDEO_SUPPORT;
        D3D_FEATURE_LEVEL level{};
        check_hresult(D3D11CreateDevice(
            nullptr,
            D3D_DRIVER_TYPE_HARDWARE,
            nullptr,
            flags,
            levels,
            static_cast<UINT>(std::size(levels)),
            D3D11_SDK_VERSION,
            m_device.put(),
            &level,
            m_context.put()));

        com_ptr<ID3D10Multithread> multithread;
        check_hresult(m_context->QueryInterface(IID_PPV_ARGS(multithread.put())));
        multithread->SetMultithreadProtected(TRUE);

        com_ptr<IDXGIDevice> dxgiDevice;
        check_hresult(m_device->QueryInterface(IID_PPV_ARGS(dxgiDevice.put())));

        com_ptr<IDXGIAdapter> adapter;
        check_hresult(dxgiDevice->GetAdapter(adapter.put()));
        com_ptr<IDXGIFactory2> factory;
        check_hresult(adapter->GetParent(IID_PPV_ARGS(factory.put())));
        m_factory = factory;

        winrt::com_ptr<::IInspectable> inspectable;
        check_hresult(::CreateDirect3D11DeviceFromDXGIDevice(dxgiDevice.get(), inspectable.put()));
        m_winrtDevice = inspectable.as<winrt::Windows::Graphics::DirectX::Direct3D11::IDirect3DDevice>();
    }
}
