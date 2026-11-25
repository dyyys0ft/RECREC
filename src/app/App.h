#pragma once

#include "ui/MainWindow.h"

#include <memory>
#include <winrt/Microsoft.UI.Xaml.h>

namespace recrec
{
    struct App : winrt::Microsoft::UI::Xaml::ApplicationT<App>
    {
        App() = default;
        ~App();
        void OnLaunched(winrt::Microsoft::UI::Xaml::LaunchActivatedEventArgs const& args);

    private:
        std::unique_ptr<MainWindow> m_main;
    };
}
