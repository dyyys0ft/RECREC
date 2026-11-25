#pragma once

#include <windows.h>
#include <winrt/Windows.Graphics.Capture.h>
#include <winrt/base.h>

#include <string>
#include <vector>

namespace recrec
{
    enum class SourceKind
    {
        Display,
        Window,
        Tab,
        Region
    };

    struct SourceInfo
    {
        SourceKind kind = SourceKind::Display;
        std::wstring title;
        std::wstring subtitle;
        HWND hwnd = nullptr;
        HMONITOR monitor = nullptr;
        int width = 0;
        int height = 0;
        int tabIndex = -1;
        std::wstring processName;
        int cropX = 0;
        int cropY = 0;
        int cropW = 0;
        int cropH = 0;
    };

    class SourceEnumerator
    {
    public:
        static std::vector<SourceInfo> EnumerateDisplays();
        static std::vector<SourceInfo> EnumerateWindows();
        static std::vector<SourceInfo> EnumerateTabs();
        static void ActivateTab(SourceInfo const& source);
        // Content rectangle of the active tab, relative to the window.
        static RECT TabContentRect(SourceInfo const& source);
        static winrt::Windows::Graphics::Capture::GraphicsCaptureItem CreateItem(SourceInfo const& source);
    };
}
