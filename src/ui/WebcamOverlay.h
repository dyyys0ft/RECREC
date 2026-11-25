#pragma once

#include "app/Settings.h"

#include <memory>
#include <mutex>
#include <string>
#include <vector>
#include <windows.h>

namespace recrec
{
    class WebcamCapture;

    class WebcamOverlay
    {
    public:
        explicit WebcamOverlay(std::shared_ptr<Settings> settings);
        ~WebcamOverlay();

        bool Start(std::wstring& error);
        void Stop();
        bool IsRunning() const { return m_hwnd != nullptr; }

    private:
        static LRESULT CALLBACK WindowProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam);
        void OnFrame(uint8_t const* data, int width, int height, int stride);
        void Render();
        void DrawDarkHint();
        void SavePosition();

        std::shared_ptr<Settings> m_settings;
        std::unique_ptr<WebcamCapture> m_capture;
        HWND m_hwnd = nullptr;
        HDC m_memoryDc = nullptr;
        HBITMAP m_bitmap = nullptr;
        HGDIOBJ m_oldBitmap = nullptr;
        void* m_pixels = nullptr;
        int m_size = 220;
        int m_x = 0;
        int m_y = 0;
        bool m_dragging = false;
        bool m_reportedDark = false;
        POINT m_dragStart{};
        RECT m_dragWindow{};
        int64_t m_lastFrameTick = 0;

        std::mutex m_mutex;
        std::vector<uint8_t> m_frame;
        int m_frameWidth = 0;
        int m_frameHeight = 0;
        int m_frameStride = 0;
        bool m_hasFrame = false;
    };
}
