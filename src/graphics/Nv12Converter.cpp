#include "graphics/Nv12Converter.h"

#include "graphics/D3DContext.h"
#include "util/Log.h"

#include <algorithm>

using namespace winrt;

namespace recrec
{
    Nv12Converter::Nv12Converter(int width, int height)
        : m_width(std::max(2, width & ~1))
        , m_height(std::max(2, height & ~1))
    {
        auto& d3d = D3DContext::Instance();
        auto device = d3d.Device();
        auto context = d3d.Context();

        if (FAILED(device->QueryInterface(IID_PPV_ARGS(m_videoDevice.put()))) ||
            FAILED(context->QueryInterface(IID_PPV_ARGS(m_videoContext.put()))))
        {
            Log(L"NV12: D3D11 video device unavailable");
            return;
        }

        D3D11_VIDEO_PROCESSOR_CONTENT_DESC content{};
        content.InputFrameFormat = D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE;
        content.InputWidth = static_cast<UINT>(m_width);
        content.InputHeight = static_cast<UINT>(m_height);
        content.OutputWidth = static_cast<UINT>(m_width);
        content.OutputHeight = static_cast<UINT>(m_height);
        content.Usage = D3D11_VIDEO_USAGE_PLAYBACK_NORMAL;
        if (FAILED(m_videoDevice->CreateVideoProcessorEnumerator(
                &content, m_enumerator.put())))
        {
            Log(L"NV12: enumerator failed");
            return;
        }

        UINT flags = 0;
        if (FAILED(m_enumerator->CheckVideoProcessorFormat(
                DXGI_FORMAT_B8G8R8A8_UNORM, &flags)) ||
            (flags & D3D11_VIDEO_PROCESSOR_FORMAT_SUPPORT_INPUT) == 0)
        {
            Log(L"NV12: BGRA input not supported");
            return;
        }
        if (FAILED(m_enumerator->CheckVideoProcessorFormat(
                DXGI_FORMAT_NV12, &flags)) ||
            (flags & D3D11_VIDEO_PROCESSOR_FORMAT_SUPPORT_OUTPUT) == 0)
        {
            Log(L"NV12: NV12 output not supported");
            return;
        }

        if (FAILED(m_videoDevice->CreateVideoProcessor(
                m_enumerator.get(), 0, m_processor.put())))
        {
            Log(L"NV12: processor creation failed");
            return;
        }

        D3D11_TEXTURE2D_DESC description{};
        description.Width = static_cast<UINT>(m_width);
        description.Height = static_cast<UINT>(m_height);
        description.MipLevels = 1;
        description.ArraySize = 1;
        description.Format = DXGI_FORMAT_NV12;
        description.SampleDesc.Count = 1;
        description.Usage = D3D11_USAGE_DEFAULT;
        description.BindFlags = D3D11_BIND_RENDER_TARGET;
        if (FAILED(device->CreateTexture2D(&description, nullptr, m_output.put())))
        {
            Log(L"NV12: output texture failed");
            return;
        }

        D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC outputDesc{};
        outputDesc.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D;
        outputDesc.Texture2D.MipSlice = 0;
        if (FAILED(m_videoDevice->CreateVideoProcessorOutputView(
                m_output.get(), m_enumerator.get(), &outputDesc, m_outputView.put())))
        {
            Log(L"NV12: output view failed");
            return;
        }

        m_valid = true;
    }

    ID3D11Texture2D* Nv12Converter::Convert(ID3D11Texture2D* bgra)
    {
        if (!m_valid || !bgra)
            return nullptr;

        auto& d3d = D3DContext::Instance();
        std::lock_guard command(d3d.CommandMutex());

        if (bgra != m_inputTexture)
        {
            m_inputView = nullptr;
            D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC inputDesc{};
            inputDesc.FourCC = 0;
            inputDesc.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D;
            inputDesc.Texture2D.MipSlice = 0;
            inputDesc.Texture2D.ArraySlice = 0;
            if (FAILED(m_videoDevice->CreateVideoProcessorInputView(
                    bgra, m_enumerator.get(), &inputDesc, m_inputView.put())))
            {
                Log(L"NV12: input view failed");
                m_valid = false;
                return nullptr;
            }
            m_inputTexture = bgra;
        }

        D3D11_VIDEO_PROCESSOR_COLOR_SPACE inputColor{};
        inputColor.Usage = 0;
        inputColor.RGB_Range = 0; // full range
        inputColor.YCbCr_Matrix = 0;
        inputColor.Nominal_Range = D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_0_255;
        m_videoContext->VideoProcessorSetStreamColorSpace(
            m_processor.get(), 0, &inputColor);

        D3D11_VIDEO_PROCESSOR_COLOR_SPACE outputColor{};
        outputColor.Usage = 0;
        outputColor.RGB_Range = 0;
        outputColor.YCbCr_Matrix = 1; // BT.709
        outputColor.Nominal_Range = D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_16_235;
        m_videoContext->VideoProcessorSetOutputColorSpace(
            m_processor.get(), &outputColor);

        m_videoContext->VideoProcessorSetStreamFrameFormat(
            m_processor.get(), 0, D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE);

        D3D11_VIDEO_PROCESSOR_STREAM stream{};
        stream.Enable = TRUE;
        stream.pInputSurface = m_inputView.get();

        if (FAILED(m_videoContext->VideoProcessorBlt(
                m_processor.get(), m_outputView.get(), 0, 1, &stream)))
        {
            Log(L"NV12: blit failed");
            m_valid = false;
            return nullptr;
        }

        return m_output.get();
    }
}
