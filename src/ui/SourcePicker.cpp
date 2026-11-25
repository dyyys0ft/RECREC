#include "ui/SourcePicker.h"

#include "app/Localization.h"
#include "util/Log.h"

#include <algorithm>
#include <string>
#include <thread>
#include <vector>
#include <dwmapi.h>
#include <objbase.h>
#include <windowsx.h>

namespace recrec
{
    namespace
    {
        constexpr wchar_t kClassName[] = L"RecrecSourcePicker";
        constexpr int kWidth = 920;
        constexpr int kHeight = 620;
        constexpr int kCardWidth = 284;
        constexpr int kCardHeight = 190;
        constexpr int kColumns = 3;
        constexpr int kPadding = 20;
        constexpr int kGap = 14;
        constexpr int kTabsTop = 14;
        constexpr int kTabsHeight = 34;
        constexpr int kContentTop = 62;
        constexpr int kThumbHeight = 140;

        struct PickerState
        {
            std::vector<SourceInfo> sets[4];
            std::vector<HBITMAP> thumbs[4];
            // Filled by the background tab worker; moved into sets[2]/thumbs[2]
            // on the UI thread when WM_APP_TABS_READY arrives.
            std::vector<SourceInfo> pendingTabs;
            std::vector<HBITMAP> pendingTabThumbs;
            int active = 0;
            int hover = -1;
            int selected = -1;
            int selectedCard = -1;
            bool regionSelected = false;
            bool done = false;
            bool region = false;
            RECT okRect{};
            RECT cancelRect{};
            int scroll = 0;
            RECT tabs[4]{};
            bool tabHover[4]{};
        };

        constexpr UINT WM_APP_TABS_READY = WM_APP + 1;

        RECT CardRect(int index, int scroll)
        {
            auto column = index % kColumns;
            auto row = index / kColumns;
            auto x = kPadding + column * (kCardWidth + kGap);
            auto y = kContentTop + row * (kCardHeight + kGap) - scroll;
            return RECT{ x, y, x + kCardWidth, y + kCardHeight };
        }

        HBITMAP CaptureThumbnail(SourceInfo const& source, int width, int height)
        {
            auto screenDc = GetDC(nullptr);
            auto memoryDc = CreateCompatibleDC(screenDc);
            BITMAPINFO info{};
            info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
            info.bmiHeader.biWidth = width;
            info.bmiHeader.biHeight = -height;
            info.bmiHeader.biPlanes = 1;
            info.bmiHeader.biBitCount = 32;
            info.bmiHeader.biCompression = BI_RGB;
            void* pixels = nullptr;
            auto bitmap = CreateDIBSection(memoryDc, &info, DIB_RGB_COLORS, &pixels, nullptr, 0);
            if (!bitmap)
            {
                DeleteDC(memoryDc);
                ReleaseDC(nullptr, screenDc);
                return nullptr;
            }
            auto oldBitmap = SelectObject(memoryDc, bitmap);

            auto fill = CreateSolidBrush(RGB(32, 22, 52));
            RECT area{ 0, 0, width, height };
            FillRect(memoryDc, &area, fill);
            DeleteObject(fill);

            RECT capture{};
            bool hasCapture = false;
            if (source.kind == SourceKind::Display && source.monitor)
            {
                MONITORINFO monitorInfo{};
                monitorInfo.cbSize = sizeof(monitorInfo);
                if (GetMonitorInfoW(source.monitor, &monitorInfo))
                {
                    capture = monitorInfo.rcMonitor;
                    hasCapture = true;
                }
            }
            else if (source.hwnd)
            {
                RECT windowRect{};
                if (GetWindowRect(source.hwnd, &windowRect))
                {
                    auto windowWidth = windowRect.right - windowRect.left;
                    auto windowHeight = windowRect.bottom - windowRect.top;
                    if (windowWidth > 0 && windowHeight > 0)
                    {
                        auto tempDc = CreateCompatibleDC(screenDc);
                        auto tempBitmap = CreateCompatibleBitmap(screenDc, windowWidth, windowHeight);
                        auto oldTemp = SelectObject(tempDc, tempBitmap);
                        if (PrintWindow(source.hwnd, tempDc, 2))
                        {
                            SetStretchBltMode(memoryDc, HALFTONE);
                            SetBrushOrgEx(memoryDc, 0, 0, nullptr);
                            StretchBlt(memoryDc, 0, 0, width, height,
                                tempDc, 0, 0, windowWidth, windowHeight, SRCCOPY);
                            hasCapture = true;
                        }
                        SelectObject(tempDc, oldTemp);
                        DeleteObject(tempBitmap);
                        DeleteDC(tempDc);
                    }

                    if (!hasCapture)
                    {
                        capture = windowRect;
                        hasCapture = true;
                    }
                }
            }

            if (hasCapture)
            {
                SetStretchBltMode(memoryDc, HALFTONE);
                SetBrushOrgEx(memoryDc, 0, 0, nullptr);
                StretchBlt(memoryDc, 0, 0, width, height,
                    screenDc, capture.left, capture.top,
                    capture.right - capture.left, capture.bottom - capture.top, SRCCOPY);
            }

            SelectObject(memoryDc, oldBitmap);
            DeleteDC(memoryDc);
            ReleaseDC(nullptr, screenDc);
            return bitmap;
        }

        void FillRoundRect(HDC dc, RECT const& rect, int radius, COLORREF fill, COLORREF border)
        {
            auto pen = CreatePen(PS_SOLID, 1, border);
            auto oldPen = SelectObject(dc, pen);
            auto brush = CreateSolidBrush(fill);
            auto oldBrush = SelectObject(dc, brush);
            RoundRect(dc, rect.left, rect.top, rect.right, rect.bottom, radius, radius);
            SelectObject(dc, oldBrush);
            DeleteObject(brush);
            SelectObject(dc, oldPen);
            DeleteObject(pen);
        }

        void PaintContent(HDC dc, RECT const& client, PickerState& state)
        {
            auto background = CreateSolidBrush(RGB(18, 13, 30));
            FillRect(dc, &client, background);
            DeleteObject(background);

            SetBkMode(dc, TRANSPARENT);
            SetTextColor(dc, RGB(241, 236, 250));
            auto titleFont = CreateFontW(-20, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
                DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
            auto oldFont = SelectObject(dc, titleFont);
            auto title = Tr(L"Choose what to share", L"Elige qué compartir");
            TextOutW(dc, kPadding, 12, title.c_str(), static_cast<int>(title.size()));
            SelectObject(dc, oldFont);
            DeleteObject(titleFont);

            // Tabs.
            static wchar_t const* namesEn[] = { L"Screens", L"Apps & programs", L"Browser tabs", L"Region" };
            static wchar_t const* namesEs[] = { L"Pantallas", L"Aplicaciones", L"Navegadores", L"Región" };
            auto tabFont = CreateFontW(-13, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
                DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
            auto oldTabFont = SelectObject(dc, tabFont);
            for (int i = 0; i < 4; ++i)
            {
                auto active = i == state.active;
                auto hovered = state.tabHover[i];
                FillRoundRect(dc, state.tabs[i], 8,
                    active ? RGB(139, 92, 246) : (hovered ? RGB(60, 44, 88) : RGB(36, 27, 52)),
                    active ? RGB(139, 92, 246) : RGB(70, 54, 96));
                SetTextColor(dc, active ? RGB(18, 10, 34) : RGB(241, 236, 250));
                auto text = CurrentLanguage() == Language::Spanish ? namesEs[i] : namesEn[i];
                DrawTextW(dc, text, -1, &state.tabs[i],
                    DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
            }
            SelectObject(dc, oldTabFont);
            DeleteObject(tabFont);

            // Confirm / cancel buttons (bottom right of the client area).
            state.okRect = RECT{ client.right - 230, client.bottom - 54, client.right - 130, client.bottom - 18 };
            state.cancelRect = RECT{ client.right - 120, client.bottom - 54, client.right - 20, client.bottom - 18 };
            FillRoundRect(dc, state.cancelRect, 8, RGB(46, 34, 66), RGB(70, 54, 96));
            SetTextColor(dc, RGB(241, 236, 250));
            auto buttonFont = CreateFontW(-13, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
                DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
            auto oldButtonFont = SelectObject(dc, buttonFont);
            auto cancelText = Tr(L"Cancel", L"Cancelar");
            DrawTextW(dc, cancelText.c_str(), -1, &state.cancelRect,
                DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
            FillRoundRect(dc, state.okRect, 8, RGB(139, 92, 246), RGB(139, 92, 246));
            SetTextColor(dc, RGB(18, 10, 34));
            DrawTextW(dc, L"OK", -1, &state.okRect,
                DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
            SelectObject(dc, oldButtonFont);
            DeleteObject(buttonFont);

            if (state.active == 3)
            {
                auto card = RECT{ kPadding, kContentTop, kWidth - kPadding,
                    kContentTop + kCardHeight };
                FillRoundRect(dc, card, 12, RGB(30, 21, 48), RGB(139, 92, 246));
                SetTextColor(dc, RGB(241, 236, 250));
                auto bigFont = CreateFontW(-18, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
                    DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                    CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
                auto oldBig = SelectObject(dc, bigFont);
                auto heading = Tr(L"Draw the area to record", L"Dibuja la zona a grabar");
                RECT headingRect{ card.left + 20, card.top + 30, card.right - 20, card.top + 70 };
                DrawTextW(dc, heading.c_str(), -1, &headingRect,
                    DT_LEFT | DT_SINGLELINE | DT_NOPREFIX);
                SelectObject(dc, oldBig);
                DeleteObject(bigFont);

                auto smallFont = CreateFontW(-13, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                    DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                    CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
                auto oldSmall = SelectObject(dc, smallFont);
                SetTextColor(dc, RGB(169, 156, 194));
                auto hint = Tr(L"Click here, then drag a rectangle on the screen. Esc cancels.",
                    L"Haz clic aquí y arrastra un rectángulo en la pantalla. Esc cancela.");
                RECT hintRect{ card.left + 20, card.top + 78, card.right - 20, card.top + 120 };
                DrawTextW(dc, hint.c_str(), -1, &hintRect,
                    DT_LEFT | DT_WORDBREAK | DT_NOPREFIX);
                SelectObject(dc, oldSmall);
                DeleteObject(smallFont);
                return;
            }

            auto& sources = state.sets[state.active];
            if (sources.empty())
            {
                SetTextColor(dc, RGB(169, 156, 194));
                auto empty = state.active == 2
                    ? Tr(L"No browser tabs found. Open a browser first.",
                         L"No hay pestañas. Abre un navegador primero.")
                    : Tr(L"No sources found.", L"No hay fuentes disponibles.");
                RECT emptyRect{ kPadding, kContentTop, kWidth - kPadding, kContentTop + 80 };
                DrawTextW(dc, empty.c_str(), -1, &emptyRect, DT_LEFT | DT_WORDBREAK | DT_NOPREFIX);
                return;
            }

            for (int i = 0; i < static_cast<int>(sources.size()); ++i)
            {
                auto card = CardRect(i, state.scroll);
                if (card.bottom < kContentTop || card.top > client.bottom)
                    continue;

                auto hovered = i == state.hover || i == state.selectedCard;
                FillRoundRect(dc, card, 12, RGB(30, 21, 48),
                    hovered ? RGB(139, 92, 246) : RGB(70, 54, 96));

                if (i < static_cast<int>(state.thumbs[state.active].size()) &&
                    state.thumbs[state.active][i])
                {
                    auto imageDc = CreateCompatibleDC(dc);
                    auto oldImage = SelectObject(imageDc, state.thumbs[state.active][i]);
                    RECT thumbRect{ card.left + 8, card.top + 8,
                        card.right - 8, card.top + 8 + kThumbHeight };
                    SetStretchBltMode(dc, HALFTONE);
                    SetBrushOrgEx(dc, 0, 0, nullptr);
                    StretchBlt(dc, thumbRect.left, thumbRect.top,
                        thumbRect.right - thumbRect.left, thumbRect.bottom - thumbRect.top,
                        imageDc, 0, 0, kCardWidth - 16, kThumbHeight, SRCCOPY);
                    SelectObject(imageDc, oldImage);
                    DeleteDC(imageDc);
                }

                SetTextColor(dc, RGB(241, 236, 250));
                auto textFont = CreateFontW(-12, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                    DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                    CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
                auto oldText = SelectObject(dc, textFont);
                auto name = sources[i].title;
                if (!sources[i].subtitle.empty())
                    name += L"  -  " + sources[i].subtitle;
                RECT textRect{ card.left + 10, card.top + kThumbHeight + 14,
                    card.right - 10, card.bottom - 8 };
                DrawTextW(dc, name.c_str(), -1, &textRect,
                    DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS);
                SelectObject(dc, oldText);
                DeleteObject(textFont);
            }

        }

        // Double buffered paint: everything is composed off-screen and copied
        // to the window in one BitBlt, so hover changes never flicker.
        void Paint(HWND hwnd, PickerState& state)
        {
            PAINTSTRUCT paint{};
            auto windowDc = BeginPaint(hwnd, &paint);
            if (!windowDc)
                return;

            RECT client{};
            GetClientRect(hwnd, &client);
            auto width = std::max(1L, client.right - client.left);
            auto height = std::max(1L, client.bottom - client.top);

            auto memoryDc = CreateCompatibleDC(windowDc);
            BITMAPINFO info{};
            info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
            info.bmiHeader.biWidth = width;
            info.bmiHeader.biHeight = -height;
            info.bmiHeader.biPlanes = 1;
            info.bmiHeader.biBitCount = 32;
            info.bmiHeader.biCompression = BI_RGB;
            void* pixels = nullptr;
            auto bitmap = CreateDIBSection(
                memoryDc, &info, DIB_RGB_COLORS, &pixels, nullptr, 0);
            if (bitmap)
            {
                auto oldBitmap = SelectObject(memoryDc, bitmap);
                PaintContent(memoryDc, client, state);
                BitBlt(windowDc, 0, 0, width, height, memoryDc, 0, 0, SRCCOPY);
                SelectObject(memoryDc, oldBitmap);
                DeleteObject(bitmap);
            }
            else
            {
                PaintContent(windowDc, client, state);
            }

            DeleteDC(memoryDc);
            EndPaint(hwnd, &paint);
        }

        LRESULT CALLBACK WindowProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam)
        {
            auto state = reinterpret_cast<PickerState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));

            switch (message)
            {
            case WM_NCCREATE:
            {
                auto create = reinterpret_cast<CREATESTRUCTW*>(lParam);
                SetWindowLongPtrW(hwnd, GWLP_USERDATA,
                    reinterpret_cast<LONG_PTR>(create->lpCreateParams));
                return TRUE;
            }
            case WM_MOUSEMOVE:
                if (state)
                {
                    auto x = GET_X_LPARAM(lParam);
                    auto y = GET_Y_LPARAM(lParam);
                    auto changed = false;
                    for (int i = 0; i < 4; ++i)
                    {
                        auto inside = x >= state->tabs[i].left && x < state->tabs[i].right &&
                            y >= state->tabs[i].top && y < state->tabs[i].bottom;
                        if (inside != state->tabHover[i])
                        {
                            state->tabHover[i] = inside;
                            changed = true;
                        }
                    }

                    auto hover = -1;
                    if (state->active == 3)
                    {
                        if (y >= kContentTop && y < kContentTop + kCardHeight &&
                            x >= kPadding && x < kWidth - kPadding)
                            hover = 0;
                    }
                    else
                    {
                        for (int i = 0; i < static_cast<int>(state->sets[state->active].size()); ++i)
                        {
                            auto card = CardRect(i, state->scroll);
                            if (x >= card.left && x < card.right &&
                                y >= card.top && y < card.bottom)
                            {
                                hover = i;
                                break;
                            }
                        }
                    }
                    if (hover != state->hover)
                    {
                        auto old = state->hover;
                        state->hover = hover;
                        // Repaint only the cards that change state: repainting
                        // every thumbnail on each mouse move made the picker
                        // flicker.
                        if (state->active == 3)
                        {
                            InvalidateRect(hwnd, nullptr, FALSE);
                        }
                        else
                        {
                            auto invalidateCard = [hwnd, state](int index)
                            {
                                if (index < 0)
                                    return;
                                auto rect = CardRect(index, state->scroll);
                                InflateRect(&rect, 2, 2);
                                InvalidateRect(hwnd, &rect, FALSE);
                            };
                            invalidateCard(old);
                            invalidateCard(hover);
                        }
                        changed = false;
                    }
                    if (changed)
                        InvalidateRect(hwnd, nullptr, FALSE);
                }
                return 0;
            case WM_LBUTTONUP:
                if (state)
                {
                    auto x = GET_X_LPARAM(lParam);
                    auto y = GET_Y_LPARAM(lParam);

                    auto inside = [x, y](RECT const& rect)
                    {
                        return x >= rect.left && x < rect.right &&
                            y >= rect.top && y < rect.bottom;
                    };

                    if (inside(state->okRect))
                    {
                        if (state->regionSelected)
                        {
                            state->region = true;
                            state->done = true;
                            DestroyWindow(hwnd);
                        }
                        else if (state->selectedCard >= 0)
                        {
                            state->selected = state->selectedCard;
                            state->done = true;
                            DestroyWindow(hwnd);
                        }
                        return 0;
                    }
                    if (inside(state->cancelRect))
                    {
                        DestroyWindow(hwnd);
                        return 0;
                    }

                    for (int i = 0; i < 4; ++i)
                    {
                        if (inside(state->tabs[i]))
                        {
                            state->active = i;
                            state->scroll = 0;
                            state->hover = -1;
                            state->selectedCard = -1;
                            state->regionSelected = false;
                            InvalidateRect(hwnd, nullptr, FALSE);
                            return 0;
                        }
                    }

                    if (state->hover >= 0)
                    {
                        if (state->active == 3)
                        {
                            state->regionSelected = true;
                            state->selectedCard = -1;
                        }
                        else
                        {
                            state->selectedCard = state->hover;
                            state->regionSelected = false;
                        }
                        InvalidateRect(hwnd, nullptr, FALSE);
                    }
                }
                return 0;
            case WM_KEYDOWN:
                if (wParam == VK_ESCAPE)
                    DestroyWindow(hwnd);
                return 0;
            case WM_MOUSEWHEEL:
                if (state && state->active != 3)
                {
                    auto delta = GET_WHEEL_DELTA_WPARAM(wParam);
                    auto rows = (static_cast<int>(state->sets[state->active].size()) +
                        kColumns - 1) / kColumns;
                    auto content = kContentTop + rows * (kCardHeight + kGap);
                    auto maxScroll = std::max(0, content - kHeight + kPadding);
                    state->scroll = std::clamp(state->scroll - delta / 3, 0, maxScroll);
                    InvalidateRect(hwnd, nullptr, FALSE);
                }
                return 0;
            case WM_PAINT:
                if (state)
                    Paint(hwnd, *state);
                return 0;
            case WM_APP_TABS_READY:
                if (state)
                {
                    // The worker finished: publish its results and repaint.
                    state->sets[2] = std::move(state->pendingTabs);
                    for (auto bitmap : state->thumbs[2])
                    {
                        if (bitmap)
                            DeleteObject(bitmap);
                    }
                    state->thumbs[2] = std::move(state->pendingTabThumbs);
                    state->pendingTabs.clear();
                    state->pendingTabThumbs.clear();
                    if (state->active == 2)
                    {
                        state->scroll = 0;
                        state->hover = -1;
                        state->selectedCard = -1;
                    }
                    InvalidateRect(hwnd, nullptr, TRUE);
                }
                return 0;
            case WM_ERASEBKGND:
                return 1;
            case WM_DESTROY:
                PostQuitMessage(0);
                return 0;
            }
            return DefWindowProcW(hwnd, message, wParam, lParam);
        }
    }

    bool SourcePicker::Pick(HWND owner, SourceInfo& selected, bool& wantsRegion)
    {
        WNDCLASSEXW windowClass{};
        windowClass.cbSize = sizeof(windowClass);
        windowClass.lpfnWndProc = WindowProc;
        windowClass.hInstance = GetModuleHandleW(nullptr);
        windowClass.hCursor = LoadCursorW(nullptr, IDC_HAND);
        windowClass.lpszClassName = kClassName;
        RegisterClassExW(&windowClass);

        // Hide the app while capturing thumbnails so the previews show the
        // real screen/windows, not recrec on top.
        if (owner)
            ShowWindow(owner, SW_HIDE);

        auto state = new PickerState();
        auto pickerStart = GetTickCount64();
        state->sets[0] = SourceEnumerator::EnumerateDisplays();
        state->sets[1] = SourceEnumerator::EnumerateWindows();
        Log(L"Picker: windows enumerated in " +
            std::to_wstring(GetTickCount64() - pickerStart) + L" ms");

        // Screens and windows are captured before the picker is shown, so the
        // picker itself never appears inside its own thumbnails.
        for (int set = 0; set < 2; ++set)
        {
            for (auto const& source : state->sets[set])
                state->thumbs[set].push_back(
                    CaptureThumbnail(source, kCardWidth - 16, kThumbHeight));
        }
        Log(L"Picker: window thumbnails ready in " +
            std::to_wstring(GetTickCount64() - pickerStart) + L" ms");

        auto screenWidth = GetSystemMetrics(SM_CXSCREEN);
        auto screenHeight = GetSystemMetrics(SM_CYSCREEN);
        auto x = (screenWidth - kWidth) / 2;
        auto y = (screenHeight - kHeight) / 2;

        auto hwnd = CreateWindowExW(
            WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_DLGMODALFRAME,
            kClassName, L"recrec",
            WS_POPUP | WS_CAPTION | WS_SYSMENU,
            x, y, kWidth, kHeight,
            owner, nullptr, GetModuleHandleW(nullptr), state);
        if (!hwnd)
        {
            delete state;
            return false;
        }

        // Dark caption to match the app instead of the system accent colour.
        {
            auto title = Tr(L"Choose what to share", L"Elige qu\u00e9 compartir");
            SetWindowTextW(hwnd, title.c_str());
            BOOL dark = TRUE;
            DwmSetWindowAttribute(hwnd, 20 /*DWMWA_USE_IMMERSIVE_DARK_MODE*/,
                &dark, sizeof(dark));
            COLORREF caption = RGB(18, 13, 30);
            DwmSetWindowAttribute(hwnd, 35 /*DWMWA_CAPTION_COLOR*/,
                &caption, sizeof(caption));
            COLORREF text = RGB(241, 236, 250);
            DwmSetWindowAttribute(hwnd, 36 /*DWMWA_TEXT_COLOR*/,
                &text, sizeof(text));
        }

        // Tab rectangles.
        auto tabWidth = (kWidth - kPadding * 2 - 3 * 8) / 4;
        for (int i = 0; i < 4; ++i)
        {
            auto left = kPadding + i * (tabWidth + 8);
            state->tabs[i] = RECT{ left, kTabsTop, left + tabWidth, kTabsTop + kTabsHeight };
        }

        if (owner)
        {
            ShowWindow(owner, SW_SHOWNOACTIVATE);
            EnableWindow(owner, FALSE);
        }
        ShowWindow(hwnd, SW_SHOW);
        UpdateWindow(hwnd);
        SetForegroundWindow(hwnd);

        // Browser tabs need UI Automation across every browser window, which
        // can take seconds. Do it on a worker thread so the picker stays
        // responsive and never shows "not responding".
        std::thread tabsWorker([state, hwnd]
        {
            auto coInit = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
            auto tabs = SourceEnumerator::EnumerateTabs();
            std::vector<HBITMAP> thumbs;
            thumbs.reserve(tabs.size());
            for (auto const& source : tabs)
                thumbs.push_back(CaptureThumbnail(source, kCardWidth - 16, kThumbHeight));

            state->pendingTabs = std::move(tabs);
            state->pendingTabThumbs = std::move(thumbs);
            PostMessageW(hwnd, WM_APP_TABS_READY, 0, 0);
            if (SUCCEEDED(coInit))
                CoUninitialize();
        });

        MSG message{};
        while (GetMessageW(&message, nullptr, 0, 0) > 0)
        {
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }

        if (owner)
        {
            EnableWindow(owner, TRUE);
            ShowWindow(owner, SW_SHOW);
            SetForegroundWindow(owner);
        }

        // Bring the app back first, then wait for the tab worker (it may still
        // be inside a UI Automation call with its 2.5 s timeout).
        if (tabsWorker.joinable())
            tabsWorker.join();

        auto result = state->done;
        if (result)
        {
            if (state->region)
            {
                wantsRegion = true;
            }
            else if (state->selected >= 0 &&
                state->selected < static_cast<int>(state->sets[state->active].size()))
            {
                selected = state->sets[state->active][state->selected];
            }
            else
            {
                result = false;
            }
        }

        for (int set = 0; set < 4; ++set)
        {
            for (auto bitmap : state->thumbs[set])
            {
                if (bitmap)
                    DeleteObject(bitmap);
            }
        }
        for (auto bitmap : state->pendingTabThumbs)
        {
            if (bitmap)
                DeleteObject(bitmap);
        }
        delete state;
        return result;
    }
}
