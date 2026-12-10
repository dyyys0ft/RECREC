#pragma once

#include "app/Settings.h"

#include <functional>
#include <memory>
#include <string>
#include <windows.h>

namespace recrec
{
    // Lightweight HUD: a layered Win32 window drawn with GDI. It avoids the
    // XAML/compositor cost of a WinUI window and can be as narrow as the icons.
    class HudWindow
    {
    public:
        using StringFn = std::function<std::wstring()>;
        using VoidFn = std::function<void()>;
        using BoolFn = std::function<bool()>;
        using LevelFn = std::function<float()>;

        HudWindow(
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
            LevelFn systemLevel);
        ~HudWindow();

        void Show();
        void Close();
        HWND Handle() const { return m_hwnd; }

    private:
        static LRESULT CALLBACK WindowProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam);
        void Render();
        void SetMinimized(bool minimized);
        void SavePosition();
        void ApplyPosition();

        enum class Action
        {
            None,
            Mic,
            System,
            Pause,
            Stop,
            Screenshot,
            Minimize,
            Expand
        };

        std::shared_ptr<Settings> m_settings;
        HWND m_hwnd = nullptr;
        HDC m_memoryDc = nullptr;
        HBITMAP m_bitmap = nullptr;
        HGDIOBJ m_oldBitmap = nullptr;
        void* m_pixels = nullptr;
        HFONT m_timeFont = nullptr;
        HFONT m_iconFont = nullptr;

        StringFn m_elapsed;
        VoidFn m_stop;
        BoolFn m_togglePause;
        BoolFn m_toggleMic;
        BoolFn m_toggleSystem;
        VoidFn m_screenshot;
        BoolFn m_isPaused;
        BoolFn m_micEnabled;
        BoolFn m_systemEnabled;
        LevelFn m_micLevel;
        LevelFn m_systemLevel;

        int m_width = 56;
        int m_height = 278;
        bool m_minimized = false;
        float m_phase = 0.0f;

        RECT m_hit[8]{};
        Action m_hitAction[8]{};
        int m_hitCount = 0;

        bool m_dragging = false;
        POINT m_dragCursor{};
        RECT m_dragWindow{};
        Action m_pressed = Action::None;
    };
}
