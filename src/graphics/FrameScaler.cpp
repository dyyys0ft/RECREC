#include "graphics/FrameScaler.h"

#include "graphics/D3DContext.h"
#include "util/Log.h"

#include <d3dcompiler.h>
#include <winrt/base.h>

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <string>

using namespace winrt;

namespace recrec
{
    namespace
    {
        constexpr char kScaleShader[] = R"(
struct VSOut
{
    float4 pos : SV_POSITION;
    float2 uv : TEXCOORD0;
};

cbuffer Crop : register(b0)
{
    float4 crop;
};

VSOut VSMain(uint id : SV_VertexID)
{
    VSOut o;
    float2 p = float2((id << 1) & 2, id & 2);
    o.pos = float4(p * float2(2, -2) + float2(-1, 1), 0, 1);
    o.uv = p;
    return o;
}

Texture2D frameTexture : register(t0);
SamplerState frameSampler : register(s0);

float4 PSMain(VSOut input) : SV_TARGET
{
    float2 uv = crop.xy + input.uv * crop.zw;
    return frameTexture.Sample(frameSampler, uv);
}
)";

        com_ptr<ID3DBlob> CompileScale(char const* entry, char const* target)
        {
            com_ptr<ID3DBlob> code;
            com_ptr<ID3DBlob> errors;
            auto result = D3DCompile(
                kScaleShader, sizeof(kScaleShader) - 1,
                nullptr, nullptr, nullptr, entry, target,
                D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, code.put(), errors.put());
            if (FAILED(result))
            {
                if (errors)
                {
                    throw std::runtime_error(std::string(
                        static_cast<char const*>(errors->GetBufferPointer()),
                        errors->GetBufferSize()));
                }
                check_hresult(result);
            }
            return code;
        }
    }

    FrameScaler::FrameScaler(int width, int height)
        : m_width(std::max(2, width & ~1))
        , m_height(std::max(2, height & ~1))
    {
        auto& d3d = D3DContext::Instance();

        D3D11_TEXTURE2D_DESC description{};
        description.Width = static_cast<UINT>(m_width);
        description.Height = static_cast<UINT>(m_height);
        description.MipLevels = 1;
        description.ArraySize = 1;
        description.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        description.SampleDesc.Count = 1;
        description.Usage = D3D11_USAGE_DEFAULT;
        description.BindFlags = D3D11_BIND_RENDER_TARGET;

        check_hresult(d3d.Device()->CreateTexture2D(
            &description, nullptr, m_output.put()));
        check_hresult(d3d.Device()->CreateRenderTargetView(
            m_output.get(), nullptr, m_rtv.put()));
    }

    void FrameScaler::EnsureShaders()
    {
        if (m_vertexShader)
            return;

        auto& d3d = D3DContext::Instance();
        auto vs = CompileScale("VSMain", "vs_5_0");
        auto ps = CompileScale("PSMain", "ps_5_0");

        check_hresult(d3d.Device()->CreateVertexShader(
            vs->GetBufferPointer(), vs->GetBufferSize(), nullptr, m_vertexShader.put()));
        check_hresult(d3d.Device()->CreatePixelShader(
            ps->GetBufferPointer(), ps->GetBufferSize(), nullptr, m_pixelShader.put()));

        D3D11_SAMPLER_DESC sampler{};
        sampler.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
        sampler.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
        sampler.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
        sampler.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
        sampler.MaxLOD = D3D11_FLOAT32_MAX;
        check_hresult(d3d.Device()->CreateSamplerState(&sampler, m_sampler.put()));

        D3D11_RASTERIZER_DESC rasterizer{};
        rasterizer.FillMode = D3D11_FILL_SOLID;
        rasterizer.CullMode = D3D11_CULL_NONE;
        rasterizer.DepthClipEnable = TRUE;
        check_hresult(d3d.Device()->CreateRasterizerState(&rasterizer, m_rasterizer.put()));

        D3D11_BUFFER_DESC buffer{};
        buffer.ByteWidth = sizeof(float) * 4;
        buffer.Usage = D3D11_USAGE_DEFAULT;
        buffer.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        check_hresult(d3d.Device()->CreateBuffer(&buffer, nullptr, m_cropBuffer.put()));
    }

    void FrameScaler::SetSourceRect(int x, int y, int width, int height)
    {
        m_cropX = x;
        m_cropY = y;
        m_cropW = width;
        m_cropH = height;
    }

    void FrameScaler::EnsureSource(ID3D11Texture2D* source)
    {
        D3D11_TEXTURE2D_DESC description{};
        source->GetDesc(&description);

        if (m_source)
        {
            D3D11_TEXTURE2D_DESC current{};
            m_source->GetDesc(&current);
            if (current.Width == description.Width &&
                current.Height == description.Height &&
                current.Format == description.Format)
                return;
        }

        m_sourceSrv = nullptr;
        m_source = nullptr;

        description.MipLevels = 1;
        description.ArraySize = 1;
        description.Usage = D3D11_USAGE_DEFAULT;
        description.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        description.CPUAccessFlags = 0;
        description.MiscFlags = 0;

        auto& d3d = D3DContext::Instance();
        check_hresult(d3d.Device()->CreateTexture2D(
            &description, nullptr, m_source.put()));
        check_hresult(d3d.Device()->CreateShaderResourceView(
            m_source.get(), nullptr, m_sourceSrv.put()));
    }

    ID3D11Texture2D* FrameScaler::Scale(ID3D11Texture2D* source)
    {
        if (!source)
            return nullptr;

        auto& d3d = D3DContext::Instance();
        auto context = d3d.Context();
        std::lock_guard command(d3d.CommandMutex());
        EnsureShaders();
        EnsureSource(source);

        D3D11_TEXTURE2D_DESC sourceDescription{};
        source->GetDesc(&sourceDescription);
        float crop[4] = { 0.0f, 0.0f, 1.0f, 1.0f };
        if (m_cropW > 0 && m_cropH > 0 && sourceDescription.Width > 0 &&
            sourceDescription.Height > 0)
        {
            auto left = static_cast<float>(std::max(0, m_cropX));
            auto top = static_cast<float>(std::max(0, m_cropY));
            auto width = static_cast<float>(std::min(
                m_cropW, static_cast<int>(sourceDescription.Width) - m_cropX));
            auto height = static_cast<float>(std::min(
                m_cropH, static_cast<int>(sourceDescription.Height) - m_cropY));
            crop[0] = left / sourceDescription.Width;
            crop[1] = top / sourceDescription.Height;
            crop[2] = width / sourceDescription.Width;
            crop[3] = height / sourceDescription.Height;
        }
        context->UpdateSubresource(m_cropBuffer.get(), 0, nullptr, crop, 0, 0);

        context->CopyResource(m_source.get(), source);

        // Fit the (cropped) frame inside the output canvas without distorting
        // it: draw the full-screen triangle into a viewport that matches the
        // content aspect. The rest of the canvas is cleared to black.
        auto outputAspect = static_cast<float>(m_width) /
            static_cast<float>(m_height);
        auto cropAspect = outputAspect;
        if (sourceDescription.Width > 0 && sourceDescription.Height > 0 &&
            crop[2] > 0.0f && crop[3] > 0.0f)
        {
            cropAspect =
                (crop[2] * static_cast<float>(sourceDescription.Width)) /
                (crop[3] * static_cast<float>(sourceDescription.Height));
        }

        D3D11_VIEWPORT viewport{};
        viewport.Width = static_cast<float>(m_width);
        viewport.Height = static_cast<float>(m_height);
        viewport.MinDepth = 0.0f;
        viewport.MaxDepth = 1.0f;
        if (cropAspect > outputAspect)
        {
            viewport.Height = static_cast<float>(m_width) / cropAspect;
            viewport.TopLeftY = (static_cast<float>(m_height) - viewport.Height) * 0.5f;
        }
        else if (cropAspect < outputAspect)
        {
            viewport.Width = static_cast<float>(m_height) * cropAspect;
            viewport.TopLeftX = (static_cast<float>(m_width) - viewport.Width) * 0.5f;
        }

        auto rtv = m_rtv.get();
        auto srv = m_sourceSrv.get();
        auto sampler = m_sampler.get();
        auto cropBuffer = m_cropBuffer.get();
        const float clear[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
        context->ClearRenderTargetView(rtv, clear);
        context->OMSetRenderTargets(1, &rtv, nullptr);
        context->RSSetViewports(1, &viewport);
        context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        context->IASetInputLayout(nullptr);
        context->RSSetState(m_rasterizer.get());
        context->VSSetShader(m_vertexShader.get(), nullptr, 0);
        context->PSSetShader(m_pixelShader.get(), nullptr, 0);
        context->PSSetShaderResources(0, 1, &srv);
        context->PSSetSamplers(0, 1, &sampler);
        context->PSSetConstantBuffers(0, 1, &cropBuffer);
        context->Draw(3, 0);

        return m_output.get();
    }
}
