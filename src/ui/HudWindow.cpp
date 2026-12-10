#include "ui/HudWindow.h"

#include "app/Localization.h"
#include "util/Log.h"

#include <windows.h>
#include <windowsx.h>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace recrec
{
    namespace
    {
        constexpr wchar_t kClassName[] = L"RecrecHudWindow";
        constexpr UINT_PTR kTimerId = 1;
        constexpr int kWidth = 56;
        constexpr int kHeight = 278;
        constexpr int kMinHeight = 78;

        // Segoe MDL2 Assets glyphs.
        constexpr wchar_t kMicGlyph[] = L"\uE720";
        constexpr wchar_t kVolumeGlyph[] = L"\uE767";
        constexpr wchar_t kPauseGlyph[] = L"\uE769";
        constexpr wchar_t kPlayGlyph[] = L"\uE768";
        constexpr wchar_t kStopGlyph[] = L"\uE71A";
        constexpr wchar_t kCameraGlyph[] = L"\uE722";
        constexpr wchar_t kMinimizeGlyph[] = L"\uE921";
        constexpr wchar_t kExpandGlyph[] = L"\uE76C";

        uint32_t Color(uint8_t r, uint8_t g, uint8_t b, uint8_t a = 255)
        {
            return (static_cast<uint32_t>(a) << 24) |
                (static_cast<uint32_t>(r) << 16) |
                (static_cast<uint32_t>(g) << 8) |
                static_cast<uint32_t>(b);
        }

        uint32_t Mix(uint32_t from, uint32_t to, float amount)
        {
            amount = std::clamp(amount, 0.0f, 1.0f);
            auto blend = [amount](uint32_t a, uint32_t b)
            {
                return static_cast<uint32_t>(
                    (a & 0xFF) + (static_cast<int>(b & 0xFF) - static_cast<int>(a & 0xFF)) * amount);
            };
            return Color(
                static_cast<uint8_t>(blend((from >> 16) & 0xFF, (to >> 16) & 0xFF)),
                static_cast<uint8_t>(blend((from >> 8) & 0xFF, (to >> 8) & 0xFF)),
                static_cast<uint8_t>(blend(from & 0xFF, to & 0xFF)));
        }

        void FillRoundRect(
            uint32_t* pixels, int width, int height,
            int left, int top, int right, int bottom,
            int radius, uint32_t color)
        {
            left = std::max(0, left);
            top = std::max(0, top);
            right = std::min(width, right);
            bottom = std::min(height, bottom);
            if (left >= right || top >= bottom)
                return;

            auto radiusSquared = radius * radius;
            for (int y = top; y < bottom; ++y)
            {
                auto row = pixels + static_cast<size_t>(y) * width;
                for (int x = left; x < right; ++x)
                {
                    int dx = 0;
                    int dy = 0;
                    if (x < left + radius)
                        dx = left + radius - x;
                    else if (x >= right - radius)
                        dx = x - (right - radius - 1);
                    if (y < top + radius)
                        dy = top + radius - y;
                    else if (y >= bottom - radius)
                        dy = y - (bottom - radius - 1);
                    if (dx * dx + dy * dy > radiusSquared)
                        continue;
                    row[x] = color;
                }
            }
        }

        void FillCircle(
            uint32_t* pixels, int width, int height,
            int centerX, int centerY, int radius, uint32_t color)
        {
            auto radiusSquared = radius * radius;
            for (int y = centerY - radius; y <= centerY + radius; ++y)
            {
                if (y < 0 || y >= height)
                    continue;
                auto row = pixels + static_cast<size_t>(y) * width;
                for (int x = centerX - radius; x <= centerX + radius; ++x)
                {
                    if (x < 0 || x >= width)
                        continue;
                    auto dx = x - centerX;
                    auto dy = y - centerY;
                    if (dx * dx + dy * dy <= radiusSquared)
                        row[x] = color;
                }
            }
        }

        // A clear struck-through icon: much more visible than a dimmed glyph.
        void DrawStrike(
            uint32_t* pixels, int width, int height,
            int left, int top, int right, int bottom, uint32_t color)
        {
            auto firstX = std::max(0, left + 3);
            auto lastX = std::min(width - 1, right - 3);
            auto centerY = (top + bottom) / 2;
            for (auto y = std::max(0, centerY - 1); y <= std::min(height - 1, centerY); ++y)
            {
                auto row = pixels + static_cast<size_t>(y) * width;
                for (auto x = firstX; x <= lastX; ++x)
                    row[x] = color;
            }
        }
    }

    HudWindow::HudWindow(
        std::shared_ptr<Settings> settings,
        StringFn elapsed,
        VoidFn stop,
        BoolFn togglePause,
        BoolFn toggleMic,
        BoolFn toggleSystem,
        VoidFn screenshot,
        BoolFn isPaused,
        BoolFn micEnabled,
        BoolFn systemEnabled,
        LevelFn micLevel,
        LevelFn systemLevel)
        : m_settings(std::move(settings))
        , m_elapsed(std::move(elapsed))
        , m_stop(std::move(stop))
        , m_togglePause(std::move(togglePause))
        , m_toggleMic(std::move(toggleMic))
        , m_toggleSystem(std::move(toggleSystem))
        , m_screenshot(std::move(screenshot))
        , m_isPaused(std::move(isPaused))
        , m_micEnabled(std::move(micEnabled))
        , m_systemEnabled(std::move(systemEnabled))
        , m_micLevel(std::move(micLevel))
        , m_systemLevel(std::move(systemLevel))
    {
    }

    HudWindow::~HudWindow()
    {
        Close();
    }

    void HudWindow::Show()
    {
        if (m_hwnd)
            return;

        WNDCLASSEXW windowClass{};
        windowClass.cbSize = sizeof(windowClass);
        windowClass.lpfnWndProc = WindowProc;
        windowClass.hInstance = GetModuleHandleW(nullptr);
        windowClass.hCursor = LoadCursorW(nullptr, IDC_HAND);
        windowClass.lpszClassName = kClassName;
        RegisterClassExW(&windowClass);

        m_hwnd = CreateWindowExW(
            WS_EX_LAYERED | WS_EX_TOPMOST | WS_EX_TOOLWINDOW,
            kClassName, L"recrec HUD",
            WS_POPUP,
            0, 0, kWidth, kHeight,
            nullptr, nullptr, GetModuleHandleW(nullptr), this);
        if (!m_hwnd)
        {
            Log(L"HUD: window creation failed");
            return;
        }

        auto screenDc = GetDC(nullptr);
        m_memoryDc = CreateCompatibleDC(screenDc);
        ReleaseDC(nullptr, screenDc);

        BITMAPINFO info{};
        info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        info.bmiHeader.biWidth = kWidth;
        info.bmiHeader.biHeight = -kHeight;
        info.bmiHeader.biPlanes = 1;
        info.bmiHeader.biBitCount = 32;
        info.bmiHeader.biCompression = BI_RGB;
        m_bitmap = CreateDIBSection(m_memoryDc, &info, DIB_RGB_COLORS, &m_pixels, nullptr, 0);
        if (!m_bitmap)
        {
            Log(L"HUD: surface creation failed");
            Close();
            return;
        }
        m_oldBitmap = SelectObject(m_memoryDc, m_bitmap);

        m_timeFont = CreateFontW(
            -11, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
            DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
            ANTIALIASED_QUALITY, DEFAULT_PITCH, L"Segoe UI");
        m_iconFont = CreateFontW(
            -15, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
            DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
            ANTIALIASED_QUALITY, DEFAULT_PITCH, L"Segoe MDL2 Assets");

        ApplyPosition();
        if (!m_settings || !m_settings->recordHud)
            SetWindowDisplayAffinity(m_hwnd, WDA_EXCLUDEFROMCAPTURE);
        ShowWindow(m_hwnd, SW_SHOWNOACTIVATE);
        SetTimer(m_hwnd, kTimerId, 100, nullptr);
        Render();
    }

    void HudWindow::ApplyPosition()
    {
        if (!m_hwnd)
            return;

        auto x = m_settings ? m_settings->hudX : 0;
        auto y = m_settings ? m_settings->hudY : 0;
        if (x == 0 && y == 0)
        {
            auto work = RECT{};
            SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
            x = work.right - kWidth - 24;
            y = work.bottom - kHeight - 24;
        }

        m_width = kWidth;
        m_height = m_minimized ? kMinHeight : kHeight;
        SetWindowPos(m_hwnd, HWND_TOPMOST, x, y, m_width, m_height,
            SWP_NOACTIVATE | SWP_SHOWWINDOW);
    }

    void HudWindow::Render()
    {
        if (!m_hwnd || !m_memoryDc || !m_pixels)
            return;

        m_phase += 0.35f;
        if (m_phase > 1000.0f)
            m_phase = 0.0f;

        auto pixels = static_cast<uint32_t*>(m_pixels);
        auto total = static_cast<size_t>(m_width) * m_height;
        std::fill(pixels, pixels + total, 0u);

        auto paused = m_isPaused && m_isPaused();
        auto micOn = m_micEnabled && m_micEnabled();
        auto systemOn = m_systemEnabled && m_systemEnabled();
        auto time = m_elapsed ? m_elapsed() : std::wstring(L"00:00");

        // Panel: purple border + dark body.
        FillRoundRect(pixels, m_width, m_height, 0, 0, m_width, m_height, 10,
            Color(61, 220, 90));
        FillRoundRect(pixels, m_width, m_height, 3, 3, m_width - 3, m_height - 3, 8,
            Color(27, 27, 30));

        auto pulse = 0.35f + 0.65f * (0.5f + 0.5f * std::sin(m_phase));
        auto dotColor = paused ? Color(152, 152, 160) : Color(239, 68, 68);
        auto dotAlpha = paused ? 1.0f : pulse;

        m_hitCount = 0;
        auto addHit = [this](int left, int top, int right, int bottom, Action action)
        {
            if (m_hitCount >= 8)
                return;
            m_hit[m_hitCount] = RECT{ left, top, right, bottom };
            m_hitAction[m_hitCount] = action;
            ++m_hitCount;
        };

        auto centerX = m_width / 2;
        auto buttonSize = 34;
        auto buttonLeft = centerX - buttonSize / 2;
        auto buttonRight = buttonLeft + buttonSize;

        // Recording dot (pulsing) + time.
        auto dotColorWithAlpha = Color(
            static_cast<uint8_t>((dotColor >> 16) & 0xFF),
            static_cast<uint8_t>((dotColor >> 8) & 0xFF),
            static_cast<uint8_t>(dotColor & 0xFF),
            static_cast<uint8_t>(255 * dotAlpha));
        FillCircle(pixels, m_width, m_height, centerX, 14, 5, dotColorWithAlpha);

        // Drag handle covers the dot and the time.
        addHit(0, 0, m_width, 44, Action::None);

        auto drawText = [this](std::wstring const& text, HFONT font,
            int top, int bottom, COLORREF color)
        {
            auto previousFont = SelectObject(m_memoryDc, font);
            SetBkMode(m_memoryDc, TRANSPARENT);
            SetTextColor(m_memoryDc, color);
            RECT rect{ 0, top, m_width, bottom };
            DrawTextW(m_memoryDc, text.c_str(), -1, &rect,
                DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
            SelectObject(m_memoryDc, previousFont);
        };

        drawText(time, m_timeFont, 22, 40, RGB(245, 245, 247));

        if (m_minimized)
        {
            auto expandLeft = centerX - 14;
            FillRoundRect(pixels, m_width, m_height,
                expandLeft, 46, expandLeft + 28, 70, 6, Color(42, 42, 46));
            addHit(expandLeft, 46, expandLeft + 28, 70, Action::Expand);
            drawText(kExpandGlyph, m_iconFont, 46, 70, RGB(245, 245, 247));
        }
        else
        {
            auto micLevel = m_micLevel ? std::clamp(m_micLevel(), 0.0f, 1.0f) : 0.0f;
            auto systemLevel = m_systemLevel ? std::clamp(m_systemLevel(), 0.0f, 1.0f) : 0.0f;
            auto micAmount = micOn ? std::min(1.0f, micLevel * 3.5f) : 0.0f;
            auto systemAmount = systemOn ? std::min(1.0f, systemLevel * 3.5f) : 0.0f;

            auto micColor = micOn
                ? Mix(Color(42, 42, 46), Color(61, 220, 90), micAmount)
                : Color(35, 35, 39);
            auto systemColor = systemOn
                ? Mix(Color(42, 42, 46), Color(34, 197, 94), systemAmount)
                : Color(35, 35, 39);

            FillRoundRect(pixels, m_width, m_height,
                buttonLeft, 46, buttonRight, 80, 8, micColor);
            addHit(buttonLeft, 46, buttonRight, 80, Action::Mic);
            drawText(kMicGlyph, m_iconFont, 46, 80,
                micOn ? RGB(245, 245, 247) : RGB(120, 120, 128));
            if (!micOn)
                DrawStrike(pixels, m_width, m_height,
                    buttonLeft, 46, buttonRight, 80, Color(239, 68, 68));

            FillRoundRect(pixels, m_width, m_height,
                buttonLeft, 84, buttonRight, 118, 8, systemColor);
            addHit(buttonLeft, 84, buttonRight, 118, Action::System);
            drawText(kVolumeGlyph, m_iconFont, 84, 118,
                systemOn ? RGB(245, 245, 247) : RGB(120, 120, 128));
            if (!systemOn)
                DrawStrike(pixels, m_width, m_height,
                    buttonLeft, 84, buttonRight, 118, Color(239, 68, 68));

            auto pauseColor = paused ? Color(61, 220, 90) : Color(42, 42, 46);
            FillRoundRect(pixels, m_width, m_height,
                buttonLeft, 122, buttonRight, 156, 8, pauseColor);
            addHit(buttonLeft, 122, buttonRight, 156, Action::Pause);
            drawText(paused ? kPlayGlyph : kPauseGlyph, m_iconFont, 122, 156,
                paused ? RGB(12, 12, 14) : RGB(245, 245, 247));

            FillRoundRect(pixels, m_width, m_height,
                buttonLeft, 160, buttonRight, 194, 8, Color(239, 68, 68));
            addHit(buttonLeft, 160, buttonRight, 194, Action::Stop);
            drawText(kStopGlyph, m_iconFont, 160, 194, RGB(255, 255, 255));

            // Camera: save a screenshot into the recording folder.
            FillRoundRect(pixels, m_width, m_height,
                buttonLeft, 198, buttonRight, 232, 8, Color(42, 42, 46));
            addHit(buttonLeft, 198, buttonRight, 232, Action::Screenshot);
            drawText(kCameraGlyph, m_iconFont, 198, 232, RGB(245, 245, 247));

            auto minimizeLeft = centerX - 12;
            FillRoundRect(pixels, m_width, m_height,
                minimizeLeft, 236, minimizeLeft + 24, 260, 6, Color(35, 35, 39));
            addHit(minimizeLeft, 236, minimizeLeft + 24, 260, Action::Minimize);
            drawText(kMinimizeGlyph, m_iconFont, 236, 260, RGB(169, 156, 194));

            // Bottom grip.
            FillRoundRect(pixels, m_width, m_height, 8, 264, m_width - 8, 272, 4,
                Color(48, 48, 53));
            addHit(8, 264, m_width - 8, 272, Action::None);
        }

        // GDI text clears the alpha channel on a 32-bit DIB; restore opacity
        // inside the panel so the layered window stays visible.
        for (int y = 0; y < m_height; ++y)
        {
            auto row = pixels + static_cast<size_t>(y) * m_width;
            for (int x = 0; x < m_width; ++x)
            {
                if (row[x] != 0)
                    row[x] |= 0xFF000000;
            }
        }

        auto screenDc = GetDC(nullptr);
        POINT destination{};
        RECT windowRect{};
        GetWindowRect(m_hwnd, &windowRect);
        destination.x = windowRect.left;
        destination.y = windowRect.top;
        SIZE size{ m_width, m_height };
        POINT source{ 0, 0 };
        BLENDFUNCTION blend{ AC_SRC_OVER, 0, 255, AC_SRC_ALPHA };
        UpdateLayeredWindow(m_hwnd, screenDc, &destination, &size,
            m_memoryDc, &source, 0, &blend, ULW_ALPHA);
        ReleaseDC(nullptr, screenDc);
    }

    void HudWindow::SetMinimized(bool minimized)
    {
        if (minimized == m_minimized)
            return;

        m_minimized = minimized;
        RECT windowRect{};
        GetWindowRect(m_hwnd, &windowRect);
        m_height = minimized ? kMinHeight : kHeight;
        SetWindowPos(m_hwnd, HWND_TOPMOST, windowRect.left, windowRect.top,
            m_width, m_height, SWP_NOACTIVATE | SWP_SHOWWINDOW);
        Render();
    }

    void HudWindow::SavePosition()
    {
        if (!m_hwnd || !m_settings)
            return;
        RECT windowRect{};
        if (GetWindowRect(m_hwnd, &windowRect))
        {
            m_settings->hudX = windowRect.left;
            m_settings->hudY = windowRect.top;
            m_settings->Save();
        }
    }

    LRESULT CALLBACK HudWindow::WindowProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam)
    {
        auto self = reinterpret_cast<HudWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));

        switch (message)
        {
        case WM_NCCREATE:
        {
            auto create = reinterpret_cast<CREATESTRUCTW*>(lParam);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA,
                reinterpret_cast<LONG_PTR>(create->lpCreateParams));
            return TRUE;
        }
        case WM_TIMER:
            if (self && wParam == kTimerId)
                self->Render();
            return 0;
        case WM_LBUTTONDOWN:
            if (self)
            {
                auto x = GET_X_LPARAM(lParam);
                auto y = GET_Y_LPARAM(lParam);
                self->m_pressed = Action::None;
                for (int i = 0; i < self->m_hitCount; ++i)
                {
                    auto const& rect = self->m_hit[i];
                    if (x >= rect.left && x < rect.right &&
                        y >= rect.top && y < rect.bottom)
                    {
                        if (self->m_hitAction[i] == Action::None)
                        {
                            // Drag handle.
                            self->m_dragging = true;
                            GetCursorPos(&self->m_dragCursor);
                            GetWindowRect(hwnd, &self->m_dragWindow);
                            SetCapture(hwnd);
                        }
                        else
                        {
                            self->m_pressed = self->m_hitAction[i];
                        }
                        break;
                    }
                }
            }
            return 0;
        case WM_MOUSEMOVE:
            if (self && self->m_dragging)
            {
                POINT cursor{};
                GetCursorPos(&cursor);
                SetWindowPos(hwnd, HWND_TOPMOST,
                    self->m_dragWindow.left + cursor.x - self->m_dragCursor.x,
                    self->m_dragWindow.top + cursor.y - self->m_dragCursor.y,
                    0, 0, SWP_NOSIZE | SWP_NOACTIVATE);
            }
            return 0;
        case WM_LBUTTONUP:
            if (self)
            {
                if (self->m_dragging)
                {
                    self->m_dragging = false;
                    ReleaseCapture();
                    self->SavePosition();
                }
                else if (self->m_pressed != Action::None)
                {
                    auto action = self->m_pressed;
                    self->m_pressed = Action::None;
                    switch (action)
                    {
                    case Action::Mic:
                        if (self->m_toggleMic)
                            self->m_toggleMic();
                        break;
                    case Action::System:
                        if (self->m_toggleSystem)
                            self->m_toggleSystem();
                        break;
                    case Action::Pause:
                        if (self->m_togglePause)
                            self->m_togglePause();
                        break;
                    case Action::Stop:
                        if (self->m_stop)
                            self->m_stop();
                        break;
                    case Action::Screenshot:
                        if (self->m_screenshot)
                            self->m_screenshot();
                        break;
                    case Action::Minimize:
                        self->SetMinimized(true);
                        break;
                    case Action::Expand:
                        self->SetMinimized(false);
                        break;
                    default:
                        break;
                    }
                    self->Render();
                }
            }
            return 0;
        case WM_RBUTTONUP:
            return 0;
        case WM_DESTROY:
            KillTimer(hwnd, kTimerId);
            return 0;
        }
        return DefWindowProcW(hwnd, message, wParam, lParam);
    }

    void HudWindow::Close()
    {
        if (!m_hwnd)
            return;

        KillTimer(m_hwnd, kTimerId);
        DestroyWindow(m_hwnd);
        m_hwnd = nullptr;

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
        if (m_timeFont)
        {
            DeleteObject(m_timeFont);
            m_timeFont = nullptr;
        }
        if (m_iconFont)
        {
            DeleteObject(m_iconFont);
            m_iconFont = nullptr;
        }
    }
}
