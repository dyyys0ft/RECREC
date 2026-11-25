#pragma once

#include <d3d11.h>
#include <winrt/base.h>

namespace recrec
{
    // Converts a BGRA texture to NV12 on the GPU with the D3D11 video
    // processor. Hardware H.264 encoders require NV12 input; doing the colour
    // conversion here keeps the CPU almost idle.
    class Nv12Converter
    {
    public:
        Nv12Converter(int width, int height);

        bool IsValid() const { return m_valid; }
        ID3D11Texture2D* Convert(ID3D11Texture2D* bgra);

    private:
        int m_width = 0;
        int m_height = 0;
        bool m_valid = false;

        winrt::com_ptr<ID3D11VideoDevice> m_videoDevice;
        winrt::com_ptr<ID3D11VideoContext> m_videoContext;
        winrt::com_ptr<ID3D11VideoProcessorEnumerator> m_enumerator;
        winrt::com_ptr<ID3D11VideoProcessor> m_processor;
        winrt::com_ptr<ID3D11Texture2D> m_output;
        winrt::com_ptr<ID3D11VideoProcessorOutputView> m_outputView;
        winrt::com_ptr<ID3D11VideoProcessorInputView> m_inputView;
        ID3D11Texture2D* m_inputTexture = nullptr;
    };
}
