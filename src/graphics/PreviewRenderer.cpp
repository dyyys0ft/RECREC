#include "graphics/PreviewRenderer.h"

#include "graphics/D3DContext.h"
#include "util/Log.h"

#include <d3dcompiler.h>
#include <microsoft.ui.xaml.media.dxinterop.h>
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
        constexpr char kShaderSource[] = R"(
struct VSOut
{
    float4 pos : SV_POSITION;
    float2 uv : TEXCOORD0;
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
    return frameTexture.Sample(frameSampler, input.uv);
}
)";

        com_ptr<ID3DBlob> Compile(char const* entry, char const* target)
        {
            com_ptr<ID3DBlob> code;
            com_ptr<ID3DBlob> errors;
            auto hr = D3DCompile(
                kShaderSource,
                sizeof(kShaderSource) - 1,
                nullptr,
                nullptr,
                nullptr,
                entry,
                target,
                D3DCOMPILE_OPTIMIZATION_LEVEL3,
                0,
                code.put(),
                errors.put());
            if (FAILED(hr))
            {
                if (errors)
                {
                    auto message = std::string(
                        static_cast<char const*>(errors->GetBufferPointer()),
                        errors->GetBufferSize());
                    throw std::runtime_error(message);
                }
                check_hresult(hr);
            }
            return code;
        }
    }

    PreviewRenderer::PreviewRenderer() = default;
    PreviewRenderer::~PreviewRenderer() = default;

    void PreviewRenderer::Attach(winrt::Microsoft::UI::Xaml::Controls::SwapChainPanel const& panel)
    {
        m_panel = panel;
        auto result = get_unknown(panel)->QueryInterface(IID_PPV_ARGS(m_panelNative.put()));
        Log(SUCCEEDED(result) ? L"Preview: panel native attached" : L"Preview: panel native failed");
        check_hresult(result);
        EnsureSwapChain();
    }

    void PreviewRenderer::Resize(double width, double height)
    {
        auto scale = m_panel ? m_panel.CompositionScaleX() : 1.0f;
        auto w = std::max(1, static_cast<int>(std::lround(width * scale)));
        auto h = std::max(1, static_cast<int>(std::lround(height * scale)));
        if (w == m_width && h == m_height && m_swapChain)
            return;

        m_width = w;
        m_height = h;
        EnsureSwapChain();
    }

    void PreviewRenderer::EnsureSwapChain()
    {
        auto& d3d = D3DContext::Instance();
        if (!m_panelNative)
            return;

        if (m_swapChain)
        {
            // A composition swap chain attached to a SwapChainPanel cannot be
            // resized reliably. Recreate it instead.
            m_rtv = nullptr;
            m_panelNative->SetSwapChain(nullptr);
            m_swapChain = nullptr;
        }

        DXGI_SWAP_CHAIN_DESC1 desc{};
        desc.Width = static_cast<UINT>(m_width);
        desc.Height = static_cast<UINT>(m_height);
        desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        desc.Stereo = FALSE;
        desc.SampleDesc.Count = 1;
        desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        desc.BufferCount = 2;
        desc.Scaling = DXGI_SCALING_STRETCH;
        desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
        desc.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
        desc.Flags = 0;

        check_hresult(d3d.Factory()->CreateSwapChainForComposition(
            d3d.Device(), &desc, nullptr, m_swapChain.put()));
        auto setResult = m_panelNative->SetSwapChain(m_swapChain.get());
        Log(SUCCEEDED(setResult)
            ? L"Preview: swap chain set " + std::to_wstring(m_width) + L"x" + std::to_wstring(m_height)
            : L"Preview: SetSwapChain failed");
        check_hresult(setResult);

        com_ptr<ID3D11Texture2D> backBuffer;
        check_hresult(m_swapChain->GetBuffer(0, IID_PPV_ARGS(backBuffer.put())));
        check_hresult(d3d.Device()->CreateRenderTargetView(
            backBuffer.get(), nullptr, m_rtv.put()));
        Log(L"Preview: render target ready");
    }

    void PreviewRenderer::EnsureShaders()
    {
        if (m_vertexShader)
            return;

        auto& d3d = D3DContext::Instance();
        auto vs = Compile("VSMain", "vs_5_0");
        auto ps = Compile("PSMain", "ps_5_0");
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
    }

    void PreviewRenderer::EnsureFrameTexture(ID3D11Texture2D* source)
    {
        D3D11_TEXTURE2D_DESC description{};
        source->GetDesc(&description);
        if (m_frameTexture)
        {
            D3D11_TEXTURE2D_DESC current{};
            m_frameTexture->GetDesc(&current);
            if (current.Width == description.Width && current.Height == description.Height &&
                current.Format == description.Format)
                return;
        }

        m_frameSrv = nullptr;
        m_frameTexture = nullptr;

        D3D11_TEXTURE2D_DESC target{};
        target.Width = description.Width;
        target.Height = description.Height;
        target.MipLevels = 1;
        target.ArraySize = 1;
        target.Format = description.Format;
        target.SampleDesc.Count = 1;
        target.Usage = D3D11_USAGE_DEFAULT;
        target.BindFlags = D3D11_BIND_SHADER_RESOURCE;

        auto& d3d = D3DContext::Instance();
        check_hresult(d3d.Device()->CreateTexture2D(&target, nullptr, m_frameTexture.put()));
        check_hresult(d3d.Device()->CreateShaderResourceView(
            m_frameTexture.get(), nullptr, m_frameSrv.put()));
    }

    void PreviewRenderer::CopyFrame(ID3D11Texture2D* texture)
    {
        if (!texture)
            return;

        std::lock_guard lock(m_mutex);
        auto& d3d = D3DContext::Instance();
        std::lock_guard command(d3d.CommandMutex());
        EnsureFrameTexture(texture);
        d3d.Context()->CopyResource(m_frameTexture.get(), texture);
        if (!m_hasFrame)
        {
            D3D11_TEXTURE2D_DESC description{};
            texture->GetDesc(&description);
            Log(L"Preview: first frame " + std::to_wstring(description.Width) + L"x" +
                std::to_wstring(description.Height));
        }
        m_hasFrame = true;
    }

    void PreviewRenderer::ReleaseFrame()
    {
        std::lock_guard lock(m_mutex);
        m_frameSrv = nullptr;
        m_frameTexture = nullptr;
        m_hasFrame = false;
    }

    void PreviewRenderer::Render()
    {
        std::lock_guard lock(m_mutex);
        if (!m_hasFrame || !m_swapChain || !m_rtv)
        {
            static bool logged = false;
            if (!logged)
            {
                logged = true;
                Log(L"Preview: render skipped (frame=" + std::to_wstring(m_hasFrame) +
                    L" swap=" + std::to_wstring(static_cast<bool>(m_swapChain)) +
                    L" rtv=" + std::to_wstring(static_cast<bool>(m_rtv)) + L")");
            }
            return;
        }

        EnsureShaders();

        auto& d3d = D3DContext::Instance();
        std::lock_guard command(d3d.CommandMutex());
        auto context = d3d.Context();

        // Letterbox the frame inside the panel so it keeps its aspect ratio.
        auto viewportWidth = static_cast<float>(m_width);
        auto viewportHeight = static_cast<float>(m_height);
        auto viewportX = 0.0f;
        auto viewportY = 0.0f;
        if (m_frameTexture)
        {
            D3D11_TEXTURE2D_DESC frameDescription{};
            m_frameTexture->GetDesc(&frameDescription);
            if (frameDescription.Width > 0 && frameDescription.Height > 0)
            {
                auto frameAspect = static_cast<float>(frameDescription.Width) /
                    static_cast<float>(frameDescription.Height);
                auto panelAspect = static_cast<float>(m_width) /
                    static_cast<float>(m_height);
                if (frameAspect > panelAspect)
                {
                    viewportHeight = m_width / frameAspect;
                    viewportY = (m_height - viewportHeight) / 2.0f;
                }
                else
                {
                    viewportWidth = m_height * frameAspect;
                    viewportX = (m_width - viewportWidth) / 2.0f;
                }
            }
        }

        D3D11_VIEWPORT viewport{};
        viewport.TopLeftX = viewportX;
        viewport.TopLeftY = viewportY;
        viewport.Width = viewportWidth;
        viewport.Height = viewportHeight;
        viewport.MinDepth = 0.0f;
        viewport.MaxDepth = 1.0f;

        auto rtv = m_rtv.get();
        auto srv = m_frameSrv.get();
        auto sampler = m_sampler.get();
        context->OMSetRenderTargets(1, &rtv, nullptr);
        context->RSSetViewports(1, &viewport);
        const float clear[4] = { 0.05f, 0.03f, 0.08f, 1.0f };
        context->ClearRenderTargetView(m_rtv.get(), clear);
        context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        context->IASetInputLayout(nullptr);
        context->RSSetState(m_rasterizer.get());
        context->VSSetShader(m_vertexShader.get(), nullptr, 0);
        context->PSSetShader(m_pixelShader.get(), nullptr, 0);
        context->PSSetShaderResources(0, 1, &srv);
        context->PSSetSamplers(0, 1, &sampler);
        context->Draw(3, 0);

        m_swapChain->Present(0, 0);
    }
}
