#pragma once

#include <d3d11.h>
#include <winrt/base.h>

namespace recrec
{
    class FrameScaler
    {
    public:
        FrameScaler(int width, int height);

        // Returns a GPU texture at the configured output size. The returned
        // texture is owned by the scaler and is valid until the next call.
        ID3D11Texture2D* Scale(ID3D11Texture2D* source);
        void SetSourceRect(int x, int y, int width, int height);

        int Width() const { return m_width; }
        int Height() const { return m_height; }

    private:
        void EnsureShaders();
        void EnsureSource(ID3D11Texture2D* source);

        int m_width = 0;
        int m_height = 0;
        winrt::com_ptr<ID3D11Texture2D> m_output;
        winrt::com_ptr<ID3D11RenderTargetView> m_rtv;
        winrt::com_ptr<ID3D11Texture2D> m_source;
        winrt::com_ptr<ID3D11ShaderResourceView> m_sourceSrv;
        winrt::com_ptr<ID3D11VertexShader> m_vertexShader;
        winrt::com_ptr<ID3D11PixelShader> m_pixelShader;
        winrt::com_ptr<ID3D11SamplerState> m_sampler;
        winrt::com_ptr<ID3D11RasterizerState> m_rasterizer;
        winrt::com_ptr<ID3D11Buffer> m_cropBuffer;
        int m_cropX = 0;
        int m_cropY = 0;
        int m_cropW = 0;
        int m_cropH = 0;
    };
}
