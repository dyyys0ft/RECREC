#include "app/App.h"
#include "app/Localization.h"
#include "app/Settings.h"
#include "ui/MainWindow.h"
#include "util/Log.h"

#include <mfapi.h>
#include <winrt/Microsoft.UI.Xaml.Controls.h>
#include <winrt/Microsoft.UI.Xaml.h>
#include <winrt/Windows.Foundation.Collections.h>

using namespace winrt::Microsoft::UI::Xaml;

namespace recrec
{

    void App::OnLaunched(LaunchActivatedEventArgs const&)
    {
        MFStartup(MF_VERSION, MFSTARTUP_LITE);

        Application::Current().UnhandledException(
            [](auto const&, winrt::Microsoft::UI::Xaml::UnhandledExceptionEventArgs const& args)
            {
                Log(L"UNHANDLED XAML: " + std::wstring(args.Message().c_str()));
                args.Handled(true);
            });

        auto settings = std::make_shared<Settings>(Settings::Load());
        SetLanguage(settings->language);
        m_main = std::make_unique<MainWindow>(settings);
        m_main->Show();
    }

    App::~App() = default;
}
