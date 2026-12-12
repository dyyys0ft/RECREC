#include "ui/TrayIcon.h"

#include <shellapi.h>
#include <strsafe.h>

#include <utility>

namespace recrec
{
    namespace
    {
        constexpr UINT kMenuOpen = 1;
        constexpr UINT kMenuExit = 2;
        constexpr wchar_t kClassName[] = L"RecrecTrayWindow";
    }

    TrayIcon::~TrayIcon()
    {
        Destroy();
    }

    bool TrayIcon::Create(HINSTANCE instance, std::wstring const& iconPath,
        std::wstring const& tooltip, Callback onOpen, Callback onExit)
    {
        Destroy();
        m_onOpen = std::move(onOpen);
        m_onExit = std::move(onExit);
        m_tooltip = tooltip;

        WNDCLASSEXW windowClass{};
        windowClass.cbSize = sizeof(windowClass);
        windowClass.lpfnWndProc = WndProc;
        windowClass.hInstance = instance;
        windowClass.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        windowClass.lpszClassName = kClassName;
        RegisterClassExW(&windowClass);

        m_hwnd = CreateWindowExW(WS_EX_TOOLWINDOW, kClassName, L"",
            WS_OVERLAPPED, 0, 0, 0, 0, nullptr, nullptr, instance, this);
        if (!m_hwnd)
            return false;

        m_icon = static_cast<HICON>(LoadImageW(nullptr, iconPath.c_str(),
            IMAGE_ICON, 0, 0, LR_LOADFROMFILE | LR_DEFAULTSIZE));
        if (!m_icon)
            m_icon = LoadIconW(instance, MAKEINTRESOURCEW(1));
        if (!m_icon)
            m_icon = LoadIconW(nullptr, IDI_APPLICATION);

        m_taskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");
        AddIcon();
        m_created = true;
        return true;
    }

    void TrayIcon::Destroy()
    {
        if (m_hwnd)
        {
            RemoveIcon();
            DestroyWindow(m_hwnd);
            m_hwnd = nullptr;
        }
        if (m_icon)
        {
            DestroyIcon(m_icon);
            m_icon = nullptr;
        }
        m_created = false;
        m_onOpen = {};
        m_onExit = {};
    }

    void TrayIcon::AddIcon()
    {
        if (!m_hwnd)
            return;
        NOTIFYICONDATAW data{};
        data.cbSize = sizeof(data);
        data.hWnd = m_hwnd;
        data.uID = 1;
        data.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP | NIF_SHOWTIP;
        data.uCallbackMessage = m_callbackMessage;
        data.hIcon = m_icon;
        StringCchCopyW(data.szTip, ARRAYSIZE(data.szTip),
            m_tooltip.empty() ? L"RECREC" : m_tooltip.c_str());
        Shell_NotifyIconW(NIM_ADD, &data);
        data.uVersion = NOTIFYICON_VERSION_4;
        Shell_NotifyIconW(NIM_SETVERSION, &data);
    }

    void TrayIcon::RemoveIcon()
    {
        if (!m_hwnd)
            return;
        NOTIFYICONDATAW data{};
        data.cbSize = sizeof(data);
        data.hWnd = m_hwnd;
        data.uID = 1;
        Shell_NotifyIconW(NIM_DELETE, &data);
    }

    void TrayIcon::ShowBalloon(std::wstring const& title,
        std::wstring const& text)
    {
        if (!m_hwnd || !m_created)
            return;
        NOTIFYICONDATAW data{};
        data.cbSize = sizeof(data);
        data.hWnd = m_hwnd;
        data.uID = 1;
        data.uFlags = NIF_INFO;
        data.dwInfoFlags = NIIF_INFO;
        StringCchCopyW(data.szInfoTitle, ARRAYSIZE(data.szInfoTitle),
            title.c_str());
        StringCchCopyW(data.szInfo, ARRAYSIZE(data.szInfo), text.c_str());
        Shell_NotifyIconW(NIM_MODIFY, &data);
    }

    void TrayIcon::ShowMenu()
    {
        if (!m_hwnd)
            return;
        SetForegroundWindow(m_hwnd);
        HMENU menu = CreatePopupMenu();
        if (!menu)
            return;
        AppendMenuW(menu, MF_STRING, kMenuOpen, L"Open RECREC");
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(menu, MF_STRING, kMenuExit, L"Exit RECREC");

        POINT point{};
        GetCursorPos(&point);
        auto command = TrackPopupMenu(menu,
            TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_NONOTIFY,
            point.x, point.y, 0, m_hwnd, nullptr);
        DestroyMenu(menu);
        PostMessageW(m_hwnd, WM_NULL, 0, 0);

        if (command == kMenuOpen && m_onOpen)
            m_onOpen();
        else if (command == kMenuExit && m_onExit)
            m_onExit();
    }

    LRESULT CALLBACK TrayIcon::WndProc(HWND hwnd, UINT message,
        WPARAM wParam, LPARAM lParam)
    {
        if (message == WM_NCCREATE)
        {
            auto create = reinterpret_cast<CREATESTRUCTW*>(lParam);
            auto self = reinterpret_cast<TrayIcon*>(create->lpCreateParams);
            if (self)
                self->m_hwnd = hwnd;
            SetWindowLongPtrW(hwnd, GWLP_USERDATA,
                reinterpret_cast<LONG_PTR>(self));
        }

        auto self = reinterpret_cast<TrayIcon*>(
            GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        if (self)
            return self->HandleMessage(message, wParam, lParam);
        return DefWindowProcW(hwnd, message, wParam, lParam);
    }

    LRESULT TrayIcon::HandleMessage(UINT message, WPARAM wParam,
        LPARAM lParam)
    {
        if (m_taskbarCreated && message == m_taskbarCreated)
        {
            AddIcon();
            return 0;
        }
        if (message == m_callbackMessage)
        {
            auto event = LOWORD(lParam);
            if (event == WM_LBUTTONUP || event == NIN_SELECT ||
                event == NIN_KEYSELECT || event == NIN_BALLOONUSERCLICK)
            {
                if (m_onOpen)
                    m_onOpen();
                return 0;
            }
            if (event == WM_RBUTTONUP || event == WM_CONTEXTMENU)
            {
                ShowMenu();
                return 0;
            }
        }
        return DefWindowProcW(m_hwnd, message, wParam, lParam);
    }
}