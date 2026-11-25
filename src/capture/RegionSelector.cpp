#include "capture/RegionSelector.h"

#include "app/Localization.h"
#include "util/Log.h"

#include <algorithm>
#include <string>

namespace recrec
{
    namespace
    {
        constexpr wchar_t kDimmerClass[] = L"RecrecRegionDimmer";
        constexpr wchar_t kFrameClass[] = L"RecrecRegionFrame";
        constexpr COLORREF kAccent = RGB(139, 92, 246);
        constexpr COLORREF kPlate = RGB(18, 13, 30);

        struct State
        {
            bool dragging = false;
            POINT start{};
            POINT current{};
            RECT result{};        // screen coordinates
            bool selected = false;
            HWND dimmer = nullptr;
            HWND frame = nullptr;
            int screenX = 0;
            int screenY = 0;
            int screenW = 0;
            int screenH = 0;
            bool hasSelection = false;
            RECT selection{};     // screen coordinates
        };

        RECT NormalizedSelection(State const& state)
        {
            auto left = std::min(state.start.x, state.current.x);
            auto top = std::min(state.start.y, state.current.y);
            auto right = std::max(state.start.x, state.current.x);
            auto bottom = std::max(state.start.y, state.current.y);
            return RECT{ left, top, right, bottom };
        }

        // The dimmer is visible everywhere except the selection, so the area
        // being recorded stays perfectly clear.
        void ApplyDimmerRegion(State& state)
        {
            if (!state.dimmer)
                return;

            auto full = CreateRectRgn(0, 0, state.screenW, state.screenH);
            if (!full)
                return;

            if (state.hasSelection)
            {
                auto& sel = state.selection;
                auto hole = CreateRectRgn(
                    sel.left - state.screenX, sel.top - state.screenY,
                    sel.right - state.screenX, sel.bottom - state.screenY);
                if (hole)
                {
                    CombineRgn(full, full, hole, RGN_DIFF);
                    DeleteObject(hole);
                }
            }

            // SetWindowRgn takes ownership of the region.
            SetWindowRgn(state.dimmer, full, TRUE);
        }

        void UpdateSelection(State& state)
        {
            state.selection = NormalizedSelection(state);
            state.hasSelection =
                state.selection.right - state.selection.left >= 1 &&
                state.selection.bottom - state.selection.top >= 1;
            ApplyDimmerRegion(state);
            if (state.frame)
                InvalidateRect(state.frame, nullptr, FALSE);
        }

        void FillRounded(HDC dc, RECT const& rect, int radius, COLORREF fill,
            COLORREF border)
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

        void PaintDimmer(HWND hwnd, State&)
        {
            PAINTSTRUCT paint{};
            auto dc = BeginPaint(hwnd, &paint);
            if (!dc)
                return;

            RECT client{};
            GetClientRect(hwnd, &client);
            auto background = CreateSolidBrush(RGB(0, 0, 0));
            FillRect(dc, &client, background);
            DeleteObject(background);

            EndPaint(hwnd, &paint);
        }

        // The frame window is fully transparent except for the purple border
        // and the labels, so it can be a full-screen click-through overlay.
        void PaintFrame(HWND hwnd, State& state)
        {
            PAINTSTRUCT paint{};
            auto dc = BeginPaint(hwnd, &paint);
            if (!dc)
                return;

            RECT client{};
            GetClientRect(hwnd, &client);
            auto background = CreateSolidBrush(RGB(0, 0, 0));
            FillRect(dc, &client, background);
            DeleteObject(background);

            SetBkMode(dc, TRANSPARENT);

            auto hintFont = CreateFontW(-16, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
                DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
            auto hint = Tr(
                L"Drag to select a region. Esc or right-click to cancel.",
                L"Arrastra para seleccionar una region. Esc o clic derecho para cancelar.");

            auto oldFont = SelectObject(dc, hintFont);
            SIZE hintSize{};
            GetTextExtentPoint32W(dc, hint.c_str(), static_cast<int>(hint.size()), &hintSize);
            RECT hintPlate{ 20, 18, 20 + hintSize.cx + 28, 18 + hintSize.cy + 16 };
            FillRounded(dc, hintPlate, 10, kPlate, RGB(70, 54, 96));
            SetTextColor(dc, RGB(241, 236, 250));
            DrawTextW(dc, hint.c_str(), -1, &hintPlate,
                DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
            SelectObject(dc, oldFont);
            DeleteObject(hintFont);

            if (state.hasSelection)
            {
                RECT sel{
                    state.selection.left - state.screenX,
                    state.selection.top - state.screenY,
                    state.selection.right - state.screenX,
                    state.selection.bottom - state.screenY };

                auto pen = CreatePen(PS_SOLID, 3, kAccent);
                auto oldPen = SelectObject(dc, pen);
                auto oldBrush = SelectObject(dc, GetStockObject(NULL_BRUSH));
                Rectangle(dc, sel.left, sel.top, sel.right, sel.bottom);
                SelectObject(dc, oldBrush);
                SelectObject(dc, oldPen);
                DeleteObject(pen);

                auto width = state.selection.right - state.selection.left;
                auto height = state.selection.bottom - state.selection.top;
                auto label = std::to_wstring(width) + L" x " + std::to_wstring(height);

                auto labelFont = CreateFontW(-13, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
                    DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                    CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
                auto oldLabelFont = SelectObject(dc, labelFont);
                SIZE labelSize{};
                GetTextExtentPoint32W(dc, label.c_str(),
                    static_cast<int>(label.size()), &labelSize);

                auto plateWidth = labelSize.cx + 20;
                auto plateHeight = labelSize.cy + 10;
                RECT plate{ sel.left + 8, sel.top + 8,
                    sel.left + 8 + plateWidth, sel.top + 8 + plateHeight };
                if (plate.right > sel.right - 4)
                    plate.right = sel.right - 4;
                if (plate.bottom > sel.bottom - 4)
                    plate.bottom = sel.bottom - 4;

                FillRounded(dc, plate, 8, kPlate, kAccent);
                SetTextColor(dc, RGB(241, 236, 250));
                DrawTextW(dc, label.c_str(), -1, &plate,
                    DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
                SelectObject(dc, oldLabelFont);
                DeleteObject(labelFont);
            }

            EndPaint(hwnd, &paint);
        }

        void DestroySelector(State& state)
        {
            if (state.frame)
            {
                auto frame = state.frame;
                state.frame = nullptr;
                DestroyWindow(frame);
            }
            if (state.dimmer)
            {
                auto dimmer = state.dimmer;
                state.dimmer = nullptr;
                DestroyWindow(dimmer);
            }
        }

        LRESULT CALLBACK DimmerProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam)
        {
            auto state = reinterpret_cast<State*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));

            switch (message)
            {
            case WM_NCCREATE:
            {
                auto create = reinterpret_cast<CREATESTRUCTW*>(lParam);
                SetWindowLongPtrW(hwnd, GWLP_USERDATA,
                    reinterpret_cast<LONG_PTR>(create->lpCreateParams));
                return TRUE;
            }
            case WM_SETCURSOR:
                SetCursor(LoadCursorW(nullptr, IDC_CROSS));
                return TRUE;
            case WM_LBUTTONDOWN:
                if (state)
                {
                    GetCursorPos(&state->start);
                    state->current = state->start;
                    state->dragging = true;
                    SetCapture(hwnd);
                    UpdateSelection(*state);
                }
                return 0;
            case WM_MOUSEMOVE:
                if (state && state->dragging)
                {
                    GetCursorPos(&state->current);
                    UpdateSelection(*state);
                }
                return 0;
            case WM_LBUTTONUP:
                if (state && state->dragging)
                {
                    GetCursorPos(&state->current);
                    state->dragging = false;
                    ReleaseCapture();

                    auto selection = NormalizedSelection(*state);
                    Log(L"Region: up " + std::to_wstring(selection.left) + L"," +
                        std::to_wstring(selection.top) + L" " +
                        std::to_wstring(selection.right - selection.left) + L"x" +
                        std::to_wstring(selection.bottom - selection.top));
                    if (selection.right - selection.left >= 16 &&
                        selection.bottom - selection.top >= 16)
                    {
                        state->result = selection;
                        state->selected = true;
                    }
                    DestroySelector(*state);
                }
                return 0;
            case WM_KEYDOWN:
                if (wParam == VK_ESCAPE && state)
                    DestroySelector(*state);
                return 0;
            case WM_RBUTTONUP:
                if (state)
                    DestroySelector(*state);
                return 0;
            case WM_TIMER:
                if (state)
                    DestroySelector(*state);
                return 0;
            case WM_PAINT:
                if (state)
                    PaintDimmer(hwnd, *state);
                return 0;
            case WM_ERASEBKGND:
                return 1;
            }
            return DefWindowProcW(hwnd, message, wParam, lParam);
        }

        LRESULT CALLBACK FrameProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam)
        {
            auto state = reinterpret_cast<State*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));

            switch (message)
            {
            case WM_NCCREATE:
            {
                auto create = reinterpret_cast<CREATESTRUCTW*>(lParam);
                SetWindowLongPtrW(hwnd, GWLP_USERDATA,
                    reinterpret_cast<LONG_PTR>(create->lpCreateParams));
                return TRUE;
            }
            case WM_NCHITTEST:
                return HTTRANSPARENT;
            case WM_PAINT:
                if (state)
                    PaintFrame(hwnd, *state);
                return 0;
            case WM_ERASEBKGND:
                return 1;
            }
            return DefWindowProcW(hwnd, message, wParam, lParam);
        }
    }

    bool RegionSelector::Select(HWND owner, RECT& result)
    {
        WNDCLASSEXW dimmerClass{};
        dimmerClass.cbSize = sizeof(dimmerClass);
        dimmerClass.lpfnWndProc = DimmerProc;
        dimmerClass.hInstance = GetModuleHandleW(nullptr);
        dimmerClass.hCursor = LoadCursorW(nullptr, IDC_CROSS);
        dimmerClass.lpszClassName = kDimmerClass;
        RegisterClassExW(&dimmerClass);

        WNDCLASSEXW frameClass{};
        frameClass.cbSize = sizeof(frameClass);
        frameClass.lpfnWndProc = FrameProc;
        frameClass.hInstance = GetModuleHandleW(nullptr);
        frameClass.hCursor = LoadCursorW(nullptr, IDC_CROSS);
        frameClass.lpszClassName = kFrameClass;
        RegisterClassExW(&frameClass);

        auto state = new State();
        state->screenX = GetSystemMetrics(SM_XVIRTUALSCREEN);
        state->screenY = GetSystemMetrics(SM_YVIRTUALSCREEN);
        state->screenW = GetSystemMetrics(SM_CXVIRTUALSCREEN);
        state->screenH = GetSystemMetrics(SM_CYVIRTUALSCREEN);

        auto dimmer = CreateWindowExW(
            WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_LAYERED,
            kDimmerClass, L"recrec region",
            WS_POPUP,
            state->screenX, state->screenY, state->screenW, state->screenH,
            owner, nullptr, GetModuleHandleW(nullptr), state);
        if (!dimmer)
        {
            delete state;
            return false;
        }
        state->dimmer = dimmer;
        SetLayeredWindowAttributes(dimmer, 0, 110, LWA_ALPHA);

        auto frame = CreateWindowExW(
            WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_LAYERED |
                WS_EX_TRANSPARENT | WS_EX_NOACTIVATE,
            kFrameClass, L"recrec region frame",
            WS_POPUP,
            state->screenX, state->screenY, state->screenW, state->screenH,
            owner, nullptr, GetModuleHandleW(nullptr), state);
        if (!frame)
        {
            DestroyWindow(dimmer);
            delete state;
            return false;
        }
        state->frame = frame;
        // Black is the transparent key; only the border and labels show.
        SetLayeredWindowAttributes(frame, RGB(0, 0, 0), 0, LWA_COLORKEY);

        ApplyDimmerRegion(*state);

        ShowWindow(dimmer, SW_SHOW);
        UpdateWindow(dimmer);
        ShowWindow(frame, SW_SHOW);
        UpdateWindow(frame);
        SetWindowPos(frame, HWND_TOPMOST, state->screenX, state->screenY,
            state->screenW, state->screenH, SWP_SHOWWINDOW | SWP_NOACTIVATE);
        SetForegroundWindow(dimmer);
        SetActiveWindow(dimmer);
        SetFocus(dimmer);
        SetCapture(dimmer);
        SetTimer(dimmer, 1, 120000, nullptr);

        MSG message{};
        while (state->dimmer && IsWindow(state->dimmer) &&
            GetMessageW(&message, nullptr, 0, 0) > 0)
        {
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }

        if (state->dimmer)
            DestroySelector(*state);

        // Flush any paint messages that were already queued for the destroyed
        // windows before the state is freed.
        MSG pending{};
        while (PeekMessageW(&pending, nullptr, 0, 0, PM_REMOVE))
        {
            TranslateMessage(&pending);
            DispatchMessageW(&pending);
        }

        bool selected = state->selected;
        if (selected)
            result = state->result;
        delete state;
        return selected;
    }
}
