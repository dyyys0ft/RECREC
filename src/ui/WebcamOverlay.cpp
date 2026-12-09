#include "ui/WebcamOverlay.h"

#include "app/Localization.h"
#include "capture/WebcamCapture.h"
#include "util/Log.h"

#include <algorithm>
#include <chrono>

namespace recrec
{
    namespace
    {
        constexpr wchar_t kClassName[] = L"RecrecWebcamOverlay";
        constexpr UINT kFrameMessage = WM_APP + 42;
    }

    WebcamOverlay::WebcamOverlay(std::shared_ptr<Settings> settings)
        : m_settings(std::move(settings))
    {
    }

    WebcamOverlay::~WebcamOverlay()
    {
        Stop();
    }

    bool WebcamOverlay::Start(std::wstring& error)
    {
        if (m_hwnd)
            return true;

        auto devices = WebcamCapture::Enumerate();
        if (devices.empty())
        {
            error = L"No camera was found.";
            return false;
        }

        std::wstring deviceId = m_settings->webcamDevice;
        auto selected = std::find_if(devices.begin(), devices.end(),
            [&](WebcamDevice const& device) { return device.id == deviceId; });
        if (selected == devices.end())
        {
            selected = devices.begin();
            deviceId = selected->id;
            m_settings->webcamDevice = deviceId;
            m_settings->Save();
        }

        WNDCLASSEXW windowClass{};
        windowClass.cbSize = sizeof(windowClass);
        windowClass.lpfnWndProc = WindowProc;
        windowClass.hInstance = GetModuleHandleW(nullptr);
        windowClass.hCursor = LoadCursorW(nullptr, IDC_HAND);
        windowClass.lpszClassName = kClassName;
        RegisterClassExW(&windowClass);

        m_size = std::clamp(m_settings->webcamSize, 120, 420);
        m_x = m_settings->webcamX;
        m_y = m_settings->webcamY;
        if (m_x <= 0 || m_y <= 0)
        {
            m_x = GetSystemMetrics(SM_CXSCREEN) - m_size - 40;
            m_y = GetSystemMetrics(SM_CYSCREEN) - m_size - 100;
        }

        m_hwnd = CreateWindowExW(
            WS_EX_LAYERED | WS_EX_TOPMOST | WS_EX_TOOLWINDOW,
            kClassName, L"recrec webcam",
            WS_POPUP,
            m_x, m_y, m_size, m_size,
            nullptr, nullptr, GetModuleHandleW(nullptr), this);
        if (!m_hwnd)
        {
            error = L"Could not create the webcam overlay.";
            return false;
        }

        auto screenDc = GetDC(nullptr);
        m_memoryDc = CreateCompatibleDC(screenDc);
        ReleaseDC(nullptr, screenDc);

        BITMAPINFO info{};
        info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        info.bmiHeader.biWidth = m_size;
        info.bmiHeader.biHeight = -m_size;
        info.bmiHeader.biPlanes = 1;
        info.bmiHeader.biBitCount = 32;
        info.bmiHeader.biCompression = BI_RGB;
        m_bitmap = CreateDIBSection(
            m_memoryDc, &info, DIB_RGB_COLORS, &m_pixels, nullptr, 0);
        if (!m_bitmap)
        {
            error = L"Could not create the webcam surface.";
            Stop();
            return false;
        }
        m_oldBitmap = SelectObject(m_memoryDc, m_bitmap);

        SetWindowPos(m_hwnd, HWND_TOPMOST, m_x, m_y, m_size, m_size,
            SWP_SHOWWINDOW | SWP_NOACTIVATE);

        m_capture = std::make_unique<WebcamCapture>(
            deviceId,
            [this](uint8_t const* data, int width, int height, int stride)
            {
                OnFrame(data, width, height, stride);
            });

        if (!m_capture->Start())
        {
            Log(L"Webcam overlay: capture start failed");
            error = L"Could not start the camera.";
            Stop();
            return false;
        }

        Log(L"Webcam overlay started");
        return true;
    }

    void WebcamOverlay::Stop()
    {
        if (m_capture)
        {
            m_capture->Stop();
            m_capture.reset();
        }

        if (m_hwnd)
        {
            DestroyWindow(m_hwnd);
            m_hwnd = nullptr;
        }

        if (m_memoryDc)
        {
            if (m_oldBitmap)
                SelectObject(m_memoryDc, m_oldBitmap);
            DeleteDC(m_memoryDc);
            m_memoryDc = nullptr;
            m_oldBitmap = nullptr;
        }
        if (m_bitmap)
        {
            DeleteObject(m_bitmap);
            m_bitmap = nullptr;
            m_pixels = nullptr;
        }
    }

    void WebcamOverlay::OnFrame(uint8_t const* data, int width, int height, int stride)
    {
        auto now = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count();
        if (m_lastFrameTick != 0 && now - m_lastFrameTick < 50)
            return;
        m_lastFrameTick = now;

        {
            std::lock_guard lock(m_mutex);
            m_frame.assign(data, data + static_cast<size_t>(stride) * height);
            m_frameWidth = width;
            m_frameHeight = height;
            m_frameStride = stride;
            m_hasFrame = true;
        }

        if (m_hwnd)
            PostMessageW(m_hwnd, kFrameMessage, 0, 0);
    }

    void WebcamOverlay::Render()
    {
        if (!m_hwnd || !m_memoryDc || !m_pixels)
            return;

        std::lock_guard lock(m_mutex);
        if (!m_hasFrame || m_frameWidth <= 0 || m_frameHeight <= 0)
            return;

        auto pixels = static_cast<uint32_t*>(m_pixels);
        auto side = std::min(m_frameWidth, m_frameHeight);
        auto startX = (m_frameWidth - side) / 2;
        auto startY = (m_frameHeight - side) / 2;
        auto radius = m_size / 2;
        auto radiusSquared = radius * radius;
        auto ringSquared = (radius - 3) * (radius - 3);
        uint64_t brightness = 0;
        uint32_t samples = 0;

        for (int y = 0; y < m_size; ++y)
        {
            for (int x = 0; x < m_size; ++x)
            {
                auto dx = x - radius;
                auto dy = y - radius;
                auto distance = dx * dx + dy * dy;
                auto index = y * m_size + x;

                if (distance > radiusSquared)
                {
                    pixels[index] = 0;
                    continue;
                }

                if (distance >= ringSquared)
                {
                    pixels[index] = 0xFF8B5CF6; // ABGR purple ring
                    continue;
                }

                auto sourceX = startX + x * side / m_size;
                auto sourceY = startY + y * side / m_size;
                auto source = reinterpret_cast<uint32_t const*>(
                    m_frame.data() + static_cast<size_t>(sourceY) * m_frameStride +
                    sourceX * 4);
                auto color = *source;
                pixels[index] = (color & 0x00FFFFFF) | 0xFF000000;

                if ((x & 3) == 0 && (y & 3) == 0)
                {
                    brightness += (color & 0xFF) + ((color >> 8) & 0xFF) +
                        ((color >> 16) & 0xFF);
                    ++samples;
                }
            }
        }

        // A covered lens or a closed privacy shutter delivers frames that are
        // almost pure black. Say so on the bubble instead of showing a mystery
        // black circle.
        auto average = samples > 0 ? brightness / (samples * 3.0) : 255.0;
        if (average < 8.0)
        {
            if (!m_reportedDark)
            {
                m_reportedDark = true;
                Log(L"Webcam overlay: frames are nearly black");
            }
            DrawDarkHint();
        }
        else
        {
            m_reportedDark = false;
        }

        auto screenDc = GetDC(nullptr);
        POINT destination{ m_x, m_y };
        SIZE size{ m_size, m_size };
        POINT source{ 0, 0 };
        BLENDFUNCTION blend{ AC_SRC_OVER, 0, 255, AC_SRC_ALPHA };
        UpdateLayeredWindow(
            m_hwnd, screenDc, &destination, &size,
            m_memoryDc, &source, 0, &blend, ULW_ALPHA);
        ReleaseDC(nullptr, screenDc);
    }

    void WebcamOverlay::DrawDarkHint()
    {
        if (!m_memoryDc || !m_pixels)
            return;

        auto title = Tr(L"No image", L"Sin imagen");
        auto hint = Tr(L"Camera covered", L"Camara tapada");

        SetBkMode(m_memoryDc, TRANSPARENT);
        SetTextColor(m_memoryDc, RGB(245, 245, 247));
        auto titleFont = CreateFontW(
            -15, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
            DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
            ANTIALIASED_QUALITY, DEFAULT_PITCH, L"Segoe UI");
        auto oldFont = SelectObject(m_memoryDc, titleFont);

        auto radius = m_size / 2;
        RECT titleRect{ 0, radius - 22, m_size, radius + 2 };
        DrawTextW(m_memoryDc, title.c_str(), -1, &titleRect,
            DT_CENTER | DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);

        auto hintFont = CreateFontW(
            -11, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
            DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
            ANTIALIASED_QUALITY, DEFAULT_PITCH, L"Segoe UI");
        auto oldHintFont = SelectObject(m_memoryDc, hintFont);
        SetTextColor(m_memoryDc, RGB(152, 152, 160));
        RECT hintRect{ 0, radius + 2, m_size, radius + 22 };
        DrawTextW(m_memoryDc, hint.c_str(), -1, &hintRect,
            DT_CENTER | DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);

        SelectObject(m_memoryDc, oldHintFont);
        DeleteObject(hintFont);
        SelectObject(m_memoryDc, oldFont);
        DeleteObject(titleFont);

        // GDI text clears the alpha channel on a 32-bit DIB, which would punch
        // transparent holes in the layered window. Restore opacity in the disc.
        auto pixels = static_cast<uint32_t*>(m_pixels);
        auto ringSquared = (radius - 3) * (radius - 3);
        for (int y = 0; y < m_size; ++y)
        {
            for (int x = 0; x < m_size; ++x)
            {
                auto dx = x - radius;
                auto dy = y - radius;
                if (dx * dx + dy * dy <= ringSquared)
                    pixels[y * m_size + x] |= 0xFF000000;
            }
        }
    }

    void WebcamOverlay::SavePosition()
    {
        if (!m_hwnd || !m_settings)
            return;
        RECT rect{};
        if (GetWindowRect(m_hwnd, &rect))
        {
            m_settings->webcamX = rect.left;
            m_settings->webcamY = rect.top;
            m_settings->webcamSize = m_size;
            m_settings->Save();
        }
    }

    LRESULT CALLBACK WebcamOverlay::WindowProc(
        HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam)
    {
        auto self = reinterpret_cast<WebcamOverlay*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));

        switch (message)
        {
        case WM_NCCREATE:
        {
            auto create = reinterpret_cast<CREATESTRUCTW*>(lParam);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA,
                reinterpret_cast<LONG_PTR>(create->lpCreateParams));
            return TRUE;
        }
        case WM_LBUTTONDOWN:
            if (self)
            {
                self->m_dragging = true;
                GetCursorPos(&self->m_dragStart);
                GetWindowRect(hwnd, &self->m_dragWindow);
                SetCapture(hwnd);
            }
            return 0;
        case WM_MOUSEMOVE:
            if (self && self->m_dragging)
            {
                POINT cursor{};
                GetCursorPos(&cursor);
                auto x = self->m_dragWindow.left + cursor.x - self->m_dragStart.x;
                auto y = self->m_dragWindow.top + cursor.y - self->m_dragStart.y;
                self->m_x = x;
                self->m_y = y;
                MoveWindow(hwnd, x, y, self->m_size, self->m_size, TRUE);
                self->Render();
            }
            return 0;
        case WM_LBUTTONUP:
            if (self)
            {
                self->m_dragging = false;
                ReleaseCapture();
                self->SavePosition();
            }
            return 0;
        case kFrameMessage:
            if (self)
                self->Render();
            return 0;
        case WM_ERASEBKGND:
            return 1;
        }
        return DefWindowProcW(hwnd, message, wParam, lParam);
    }
}
