#include "ui/CloudflareSetupDialog.h"

#include "app/CloudflareSetup.h"
#include "app/Localization.h"

#include <windows.h>
#include <dwmapi.h>
#include <shellapi.h>

#include <string>

namespace recrec
{
    namespace
    {
        constexpr wchar_t kClassName[] = L"RecrecCloudflareSetupDialog";
        constexpr int kOkId = 1;
        constexpr int kCancelId = 2;
        constexpr int kTokenId = 3;

        struct DialogState
        {
            HWND window = nullptr;
            HWND tokenEdit = nullptr;
            HFONT font = nullptr;
            HFONT titleFont = nullptr;
            HBRUSH background = nullptr;
            HBRUSH fieldBackground = nullptr;
            std::wstring apiToken;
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

                state->font = CreateFontW(-sx(12), 0, 0, 0, FW_NORMAL, FALSE,
                    FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                    CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH,
                    L"Segoe UI");
                state->titleFont = CreateFontW(-sx(17), 0, 0, 0, FW_SEMIBOLD,
                    FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                    CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH,
                    L"Segoe UI");

                RECT client{};
                GetClientRect(hwnd, &client);
                int margin = sx(24);
                int width = client.right - margin * 2;
                int y = sx(18);

                auto titleText = Tr(L"Create your admin site",
                    L"Crea tu panel de administración");
                auto title = CreateWindowExW(0, L"STATIC",
                    titleText.c_str(),
                    WS_CHILD | WS_VISIBLE | SS_LEFT, margin, y, width, sx(28),
                    hwnd, nullptr, nullptr, nullptr);
                SendMessageW(title, WM_SETFONT,
                    reinterpret_cast<WPARAM>(state->titleFont), TRUE);
                y += sx(36);

                auto hintText = Tr(L"RECREC will create the R2 bucket, deploy the admin site to Cloudflare Pages and generate the admin password.\r\n\r\n1. Click \"Create token\" and approve the permissions.\r\n2. Copy the token and paste it below.",
                        L"RECREC creará el bucket de R2, desplegará el panel en Cloudflare Pages y generará la contraseña.\r\n\r\n1. Pulsa \"Crear token\" y aprueba los permisos.\r\n2. Copia el token y pégalo abajo.");
                auto hint = CreateWindowExW(0, L"STATIC", hintText.c_str(),
                    WS_CHILD | WS_VISIBLE | SS_LEFT, margin, y, width, sx(112),
                    hwnd, nullptr, nullptr, nullptr);
                SendMessageW(hint, WM_SETFONT,
                    reinterpret_cast<WPARAM>(state->font), TRUE);
                y += sx(120);

                auto tokenText = Tr(L"Create token...", L"Crear token...");
                auto tokenButton = CreateWindowExW(0, L"BUTTON",
                    tokenText.c_str(),
                    WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
                    margin, y, sx(150), sx(32), hwnd,
                    reinterpret_cast<HMENU>(static_cast<INT_PTR>(kTokenId)),
                    nullptr, nullptr);
                SendMessageW(tokenButton, WM_SETFONT,
                    reinterpret_cast<WPARAM>(state->font), TRUE);
                y += sx(48);

                auto labelText = Tr(L"API token", L"Token de API");
                auto label = CreateWindowExW(0, L"STATIC",
                    labelText.c_str(), WS_CHILD | WS_VISIBLE | SS_LEFT,
                    margin, y, width, sx(18), hwnd, nullptr, nullptr,
                    nullptr);
                SendMessageW(label, WM_SETFONT,
                    reinterpret_cast<WPARAM>(state->font), TRUE);

                state->tokenEdit = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT",
                    L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL |
                        ES_PASSWORD,
                    margin, y + sx(22), width, sx(30), hwnd,
                    reinterpret_cast<HMENU>(100), nullptr, nullptr);
                SendMessageW(state->tokenEdit, WM_SETFONT,
                    reinterpret_cast<WPARAM>(state->font), TRUE);

                int buttonWidth = sx(110);
                int buttonHeight = sx(32);
                int buttonY = client.bottom - buttonHeight - sx(20);
                int cancelX = client.right - margin - buttonWidth;
                int okX = cancelX - sx(10) - buttonWidth;

                auto okText = Tr(L"Create", L"Crear");
                auto ok = CreateWindowExW(0, L"BUTTON",
                    okText.c_str(),
                    WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON,
                    okX, buttonY, buttonWidth, buttonHeight, hwnd,
                    reinterpret_cast<HMENU>(static_cast<INT_PTR>(kOkId)),
                    nullptr, nullptr);
                SendMessageW(ok, WM_SETFONT,
                    reinterpret_cast<WPARAM>(state->font), TRUE);

                auto cancelText = Tr(L"Cancel", L"Cancelar");
                auto cancel = CreateWindowExW(0, L"BUTTON",
                    cancelText.c_str(),
                    WS_CHILD | WS_VISIBLE | WS_TABSTOP,
                    cancelX, buttonY, buttonWidth, buttonHeight, hwnd,
                    reinterpret_cast<HMENU>(static_cast<INT_PTR>(kCancelId)),
                    nullptr, nullptr);
                SendMessageW(cancel, WM_SETFONT,
                    reinterpret_cast<WPARAM>(state->font), TRUE);

                SetFocus(state->tokenEdit);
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
                FillRect(reinterpret_cast<HDC>(wparam), &area,
                    state->background);
                return 1;
            }

            case WM_COMMAND:
            {
                auto id = LOWORD(wparam);
                if (id == kTokenId)
                {
                    auto url = CloudflareTokenTemplateUrl();
                    ShellExecuteW(nullptr, L"open", url.c_str(), nullptr,
                        nullptr, SW_SHOWNORMAL);
                    return 0;
                }
                if (id == kOkId)
                {
                    if (!state)
                        return 0;
                    auto token = GetText(state->tokenEdit);
                    if (token.empty())
                    {
                        auto message = Tr(L"Paste the API token first.",
                            L"Pega primero el token de API.");
                        auto title = Tr(L"Create admin site",
                            L"Crear panel");
                        MessageBoxW(hwnd, message.c_str(), title.c_str(),
                            MB_OK | MB_ICONINFORMATION);
                        SetFocus(state->tokenEdit);
                        return 0;
                    }
                    state->apiToken = token;
                    state->accepted = true;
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
                if (state)
                {
                    if (state->font)
                    {
                        DeleteObject(state->font);
                        state->font = nullptr;
                    }
                    if (state->titleFont)
                    {
                        DeleteObject(state->titleFont);
                        state->titleFont = nullptr;
                    }
                }
                return 0;
            }

            return DefWindowProcW(hwnd, message, wparam, lparam);
        }
    }

    bool ShowCloudflareSetupDialog(void* ownerPointer,
        CloudflareSetupDialogResult& result)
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

        RECT frame{ 0, 0, sx(680), sx(400) };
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

        auto titleText = Tr(L"Create admin site", L"Crear panel de administración");
        auto hwnd = CreateWindowExW(WS_EX_DLGMODALFRAME, kClassName,
            titleText.c_str(), WS_POPUP | WS_CAPTION | WS_SYSMENU, x, y,
            width, height, owner, nullptr, instance, &state);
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
            result = { true, state.apiToken };
        return state.accepted;
    }
}