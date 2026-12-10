#include "ui/CloudSettingsDialog.h"

#include "app/Localization.h"
#include "util/Log.h"

#include <windows.h>
#include <dwmapi.h>

#include <algorithm>
#include <string>

namespace recrec
{
    namespace
    {
        constexpr wchar_t kClassName[] = L"RecrecCloudDialog";
        constexpr int kFieldCount = 6;
        constexpr int kOkId = 1;
        constexpr int kCancelId = 2;

        struct DialogState
        {
            HWND window = nullptr;
            HWND edits[kFieldCount]{};
            HFONT font = nullptr;
            HBRUSH background = nullptr;
            HBRUSH fieldBackground = nullptr;
            CloudDialogValues values;
            bool accepted = false;
        };

        std::wstring GetText(HWND edit)
        {
            auto length = GetWindowTextLengthW(edit);
            std::wstring text(static_cast<size_t>(length) + 1, L'\0');
            GetWindowTextW(edit, text.data(), length + 1);
            text.resize(static_cast<size_t>(length));
            return text;
        }

        void SetText(HWND edit, std::wstring const& text)
        {
            SetWindowTextW(edit, text.c_str());
        }

        LRESULT CALLBACK DialogProc(HWND hwnd, UINT message, WPARAM wparam,
            LPARAM lparam)
        {
            auto state = reinterpret_cast<DialogState*>(
                GetWindowLongPtrW(hwnd, GWLP_USERDATA));

            switch (message)
            {
            case WM_NCCREATE:
                SetWindowLongPtrW(hwnd, GWLP_USERDATA,
                    reinterpret_cast<LONG_PTR>(
                        reinterpret_cast<CREATESTRUCTW*>(lparam)->lpCreateParams));
                return TRUE;

            case WM_CREATE:
            {
                if (!state)
                    return -1;
                state->window = hwnd;

                auto dpi = GetDpiForWindow(hwnd);
                if (dpi == 0)
                    dpi = 96;
                auto scale = static_cast<double>(dpi) / 96.0;
                auto sx = [scale](int value)
                {
                    return static_cast<int>(value * scale + 0.5);
                };

                state->font = CreateFontW(-sx(11), 0, 0, 0, FW_NORMAL, FALSE,
                    FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                    CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH,
                    L"Segoe UI");

                std::wstring const labels[kFieldCount] = {
                    Tr(L"Endpoint (S3)", L"Endpoint (S3)"),
                    Tr(L"Bucket", L"Bucket"),
                    L"Access Key ID",
                    L"Secret Access Key",
                    Tr(L"Public URL", L"URL pública"),
                    Tr(L"Folder in the bucket", L"Carpeta dentro del bucket")
                };
                std::wstring const* initial[kFieldCount] = {
                    &state->values.endpoint,
                    &state->values.bucket,
                    &state->values.accessKey,
                    &state->values.secretKey,
                    &state->values.publicBase,
                    &state->values.prefix
                };

                RECT client{};
                GetClientRect(hwnd, &client);
                int margin = sx(24);
                int width = client.right - margin * 2;
                int y = sx(20);

                auto hintText = Tr(L"Cloudflare R2 - S3 API",
                    L"Cloudflare R2 - API S3");
                auto hint = CreateWindowExW(0, L"STATIC", hintText.c_str(),
                    WS_CHILD | WS_VISIBLE | SS_LEFT, margin, y, width, sx(18),
                    hwnd, nullptr, nullptr, nullptr);
                SendMessageW(hint, WM_SETFONT,
                    reinterpret_cast<WPARAM>(state->font), TRUE);
                y += sx(26);

                for (int i = 0; i < kFieldCount; ++i)
                {
                    auto label = CreateWindowExW(0, L"STATIC", labels[i].c_str(),
                        WS_CHILD | WS_VISIBLE | SS_LEFT, margin, y, width, sx(18),
                        hwnd, nullptr, nullptr, nullptr);
                    SendMessageW(label, WM_SETFONT,
                        reinterpret_cast<WPARAM>(state->font), TRUE);

                    DWORD style = WS_CHILD | WS_VISIBLE | WS_TABSTOP |
                        ES_AUTOHSCROLL;
                    if (i == 3)
                        style |= ES_PASSWORD;
                    state->edits[i] = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT",
                        L"", style, margin, y + sx(22), width, sx(26),
                        hwnd, reinterpret_cast<HMENU>(100 + i), nullptr, nullptr);
                    SendMessageW(state->edits[i], WM_SETFONT,
                        reinterpret_cast<WPARAM>(state->font), TRUE);
                    SetText(state->edits[i], *initial[i]);

                    y += sx(22) + sx(26) + sx(14);
                }

                int buttonWidth = sx(110);
                int buttonHeight = sx(32);
                int buttonY = client.bottom - buttonHeight - sx(20);
                int cancelX = client.right - margin - buttonWidth;
                int okX = cancelX - sx(10) - buttonWidth;

                auto okText = Tr(L"Save", L"Guardar");
                auto ok = CreateWindowExW(0, L"BUTTON", okText.c_str(),
                    WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON,
                    okX, buttonY, buttonWidth, buttonHeight,
                    hwnd, reinterpret_cast<HMENU>(kOkId), nullptr, nullptr);
                SendMessageW(ok, WM_SETFONT,
                    reinterpret_cast<WPARAM>(state->font), TRUE);

                auto cancelText = Tr(L"Cancel", L"Cancelar");
                auto cancel = CreateWindowExW(0, L"BUTTON", cancelText.c_str(),
                    WS_CHILD | WS_VISIBLE | WS_TABSTOP,
                    cancelX, buttonY, buttonWidth, buttonHeight,
                    hwnd, reinterpret_cast<HMENU>(kCancelId), nullptr, nullptr);
                SendMessageW(cancel, WM_SETFONT,
                    reinterpret_cast<WPARAM>(state->font), TRUE);

                SetFocus(state->edits[0]);
                return 0;
            }

            case WM_CTLCOLORSTATIC:
            {
                auto dc = reinterpret_cast<HDC>(wparam);
                if (!state)
                    return 0;
                SetTextColor(dc, RGB(245, 245, 247));
                SetBkMode(dc, TRANSPARENT);
                return reinterpret_cast<LRESULT>(state->background);
            }

            case WM_CTLCOLOREDIT:
            {
                auto dc = reinterpret_cast<HDC>(wparam);
                if (!state)
                    return 0;
                SetTextColor(dc, RGB(245, 245, 247));
                SetBkColor(dc, RGB(35, 35, 39));
                return reinterpret_cast<LRESULT>(state->fieldBackground);
            }

            case WM_ERASEBKGND:
            {
                if (!state)
                    break;
                RECT area{};
                GetClientRect(hwnd, &area);
                FillRect(reinterpret_cast<HDC>(wparam), &area, state->background);
                return 1;
            }

            case WM_COMMAND:
            {
                auto id = LOWORD(wparam);
                if (id == kOkId)
                {
                    if (state)
                    {
                        state->values.endpoint = GetText(state->edits[0]);
                        state->values.bucket = GetText(state->edits[1]);
                        state->values.accessKey = GetText(state->edits[2]);
                        state->values.secretKey = GetText(state->edits[3]);
                        state->values.publicBase = GetText(state->edits[4]);
                        state->values.prefix = GetText(state->edits[5]);
                        state->accepted = true;
                    }
                    DestroyWindow(hwnd);
                    return 0;
                }
                if (id == kCancelId)
                {
                    DestroyWindow(hwnd);
                    return 0;
                }
                break;
            }

            case WM_KEYDOWN:
                if (wparam == VK_ESCAPE)
                {
                    DestroyWindow(hwnd);
                    return 0;
                }
                break;

            case WM_CLOSE:
                DestroyWindow(hwnd);
                return 0;

            case WM_DESTROY:
                if (state && state->font)
                {
                    DeleteObject(state->font);
                    state->font = nullptr;
                }
                return 0;
            }

            return DefWindowProcW(hwnd, message, wparam, lparam);
        }
    }

    bool ShowCloudSettingsDialog(void* ownerPointer, CloudDialogValues& values)
    {
        static bool registered = false;
        auto instance = GetModuleHandleW(nullptr);
        if (!registered)
        {
            WNDCLASSEXW windowClass{};
            windowClass.cbSize = sizeof(windowClass);
            windowClass.style = CS_HREDRAW | CS_VREDRAW;
            windowClass.lpfnWndProc = DialogProc;
            windowClass.hInstance = instance;
            windowClass.hCursor = LoadCursorW(nullptr, IDC_ARROW);
            windowClass.lpszClassName = kClassName;
            if (!RegisterClassExW(&windowClass))
                return false;
            registered = true;
        }

        auto owner = reinterpret_cast<HWND>(ownerPointer);

        DialogState state;
        state.values = values;
        state.background = CreateSolidBrush(RGB(17, 17, 19));
        state.fieldBackground = CreateSolidBrush(RGB(35, 35, 39));

        auto dpi = owner ? GetDpiForWindow(owner) : 96;
        if (dpi == 0)
            dpi = 96;
        auto scale = static_cast<double>(dpi) / 96.0;
        auto sx = [scale](int value)
        {
            return static_cast<int>(value * scale + 0.5);
        };

        RECT frame{ 0, 0, sx(620), sx(540) };
        AdjustWindowRectEx(&frame, WS_POPUP | WS_CAPTION | WS_SYSMENU,
            FALSE, WS_EX_DLGMODALFRAME);
        auto width = frame.right - frame.left;
        auto height = frame.bottom - frame.top;

        int x = 0;
        int y = 0;
        if (owner)
        {
            RECT ownerRect{};
            GetWindowRect(owner, &ownerRect);
            x = ownerRect.left + ((ownerRect.right - ownerRect.left) - width) / 2;
            y = ownerRect.top + ((ownerRect.bottom - ownerRect.top) - height) / 2;
        }

        auto titleText = Tr(L"Cloudflare R2", L"Cloudflare R2");
        auto hwnd = CreateWindowExW(WS_EX_DLGMODALFRAME, kClassName,
            titleText.c_str(),
            WS_POPUP | WS_CAPTION | WS_SYSMENU,
            x, y, width, height, owner, nullptr, instance, &state);
        if (!hwnd)
        {
            DeleteObject(state.background);
            DeleteObject(state.fieldBackground);
            return false;
        }

        {
            BOOL dark = TRUE;
            DwmSetWindowAttribute(hwnd, 20, &dark, sizeof(dark));
            COLORREF caption = RGB(17, 17, 19);
            DwmSetWindowAttribute(hwnd, 35, &caption, sizeof(caption));
            COLORREF text = RGB(245, 245, 247);
            DwmSetWindowAttribute(hwnd, 36, &text, sizeof(text));
            COLORREF border = RGB(41, 41, 46);
            DwmSetWindowAttribute(hwnd, 34, &border, sizeof(border));
        }

        if (owner)
            EnableWindow(owner, FALSE);
        ShowWindow(hwnd, SW_SHOW);
        SetForegroundWindow(hwnd);

        MSG message{};
        while (IsWindow(hwnd) && GetMessageW(&message, nullptr, 0, 0) > 0)
        {
            if (!IsDialogMessageW(hwnd, &message))
            {
                TranslateMessage(&message);
                DispatchMessageW(&message);
            }
        }

        if (owner)
        {
            EnableWindow(owner, TRUE);
            SetForegroundWindow(owner);
        }

        DeleteObject(state.background);
        DeleteObject(state.fieldBackground);

        if (state.accepted)
            values = state.values;
        return state.accepted;
    }
}
