#pragma once

#include <d3d11.h>
#include <dxgi1_6.h>
#include <microsoft.ui.xaml.media.dxinterop.h>
#include <mutex>
#include <winrt/Microsoft.UI.Xaml.Controls.h>

namespace recrec
{
    class PreviewRenderer
    {
    public:
        PreviewRenderer();
        ~PreviewRenderer();

        void Attach(winrt::Microsoft::UI::Xaml::Controls::SwapChainPanel const& panel);
        void Resize(double width, double height);
        void CopyFrame(ID3D11Texture2D* texture);
        void Render();
        void ReleaseFrame();

    private:
        void EnsureSwapChain();
        void EnsureFrameTexture(ID3D11Texture2D* source);
        void EnsureShaders();

        winrt::Microsoft::UI::Xaml::Controls::SwapChainPanel m_panel{ nullptr };
        winrt::com_ptr<ISwapChainPanelNative> m_panelNative;
        winrt::com_ptr<IDXGISwapChain1> m_swapChain;
        winrt::com_ptr<ID3D11RenderTargetView> m_rtv;
        winrt::com_ptr<ID3D11Texture2D> m_frameTexture;
        winrt::com_ptr<ID3D11ShaderResourceView> m_frameSrv;
        winrt::com_ptr<ID3D11VertexShader> m_vertexShader;
        winrt::com_ptr<ID3D11PixelShader> m_pixelShader;
        winrt::com_ptr<ID3D11SamplerState> m_sampler;
        winrt::com_ptr<ID3D11RasterizerState> m_rasterizer;

        std::mutex m_mutex;
        int m_width = 1;
        int m_height = 1;
        bool m_hasFrame = false;
    };
}
