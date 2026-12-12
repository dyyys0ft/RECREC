#pragma once

#include <functional>
#include <string>
#include <windows.h>

namespace recrec
{
    // Notification-area icon. Closing the main window hides it; only the
    // tray menu can really quit, so background uploads/transcription keep
    // running.
    class TrayIcon
    {
    public:
        using Callback = std::function<void()>;

        TrayIcon() = default;
        ~TrayIcon();

        bool Create(HINSTANCE instance, std::wstring const& iconPath,
            std::wstring const& tooltip, Callback onOpen, Callback onExit);
        void Destroy();
        void ShowBalloon(std::wstring const& title, std::wstring const& text);

    private:
        static LRESULT CALLBACK WndProc(HWND hwnd, UINT message,
            WPARAM wParam, LPARAM lParam);
        LRESULT HandleMessage(UINT message, WPARAM wParam, LPARAM lParam);
        void AddIcon();
        void RemoveIcon();
        void ShowMenu();

        HWND m_hwnd = nullptr;
        HICON m_icon = nullptr;
        UINT m_taskbarCreated = 0;
        UINT m_callbackMessage = WM_APP + 0x52;
        Callback m_onOpen;
        Callback m_onExit;
        std::wstring m_tooltip;
        bool m_created = false;
    };
}