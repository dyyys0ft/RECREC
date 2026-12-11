#include "app/App.h"
#include "app/Transcriber.h"
#include "app/VideoTools.h"
#include "util/Log.h"

#include <windows.h>
#include <MddBootstrap.h>
#include <shellapi.h>
#include <winrt/base.h>

#include <string>

namespace
{
    // Hidden command used by the automated tests and by support:
    //   recrec.exe --transcribe "video.mp4" [--lang es|en]
    // It writes <video>.txt and <video>.json next to the input and exits
    // with 0 on success.
    int RunTranscribeCommand(int argc, wchar_t** argv)
    {
        if (argc < 3)
            return 2;

        std::wstring input = argv[2];

        auto engine = recrec::FindTranscriptionEngine();
        recrec::Log(L"CLI: transcribe " + input +
            L" hex=" + engine.hex + L" ffmpeg=" + engine.ffmpeg);
        if (!engine.IsReady())
        {
            recrec::Log(L"CLI: transcription engine not installed");
            return 3;
        }

        std::wstring text;
        std::wstring json;
        std::wstring error;
        if (!recrec::TranscribeFile(engine, input, L"", {},
                text, json, error))
        {
            recrec::Log(L"CLI: transcription failed: " + error);
            return 1;
        }

        recrec::Log(L"CLI: transcription saved " + text + L" and " + json);
        return 0;
    }
}

int APIENTRY wWinMain(HINSTANCE, HINSTANCE, PWSTR, int)
{
    int argc = 0;
    auto argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (argv && argc >= 4 && std::wstring(argv[1]) == L"--webversion")
    {
        winrt::init_apartment(winrt::apartment_type::multi_threaded);
        std::wstring error;
        auto ok = recrec::CreateWebVersion(argv[2], argv[3], error);
        recrec::Log(ok ? L"CLI: web version saved"
                       : L"CLI: web version failed: " + error);
        LocalFree(argv);
        return ok ? 0 : 1;
    }
    if (argv && argc >= 2 && std::wstring(argv[1]) == L"--transcribe")
    {
        // COM must be initialised (Media Foundation decodes the audio).
        winrt::init_apartment(winrt::apartment_type::multi_threaded);
        auto code = RunTranscribeCommand(argc, argv);
        LocalFree(argv);
        return code;
    }
    if (argv)
        LocalFree(argv);

    // Single instance: bring the existing window to the front instead of
    // opening a second copy.
    auto instanceMutex = CreateMutexW(nullptr, TRUE, L"Local\\recrec-single-instance");
    if (instanceMutex && GetLastError() == ERROR_ALREADY_EXISTS)
    {
        if (auto existing = FindWindowW(L"WinUIDesktopWin32WindowClass", L"RECREC"))
        {
            ShowWindow(existing, SW_RESTORE);
            SetForegroundWindow(existing);
        }
        return 0;
    }

    winrt::init_apartment(winrt::apartment_type::single_threaded);

    auto hr = MddBootstrapInitialize2(
        0x00010007,
        nullptr,
        PACKAGE_VERSION{},
        MddBootstrapInitializeOptions_OnNoMatch_ShowUI);
    if (FAILED(hr))
        return 1;

    winrt::Microsoft::UI::Xaml::Application::Start([](auto&&)
    {
        winrt::make<recrec::App>();
    });

    MddBootstrapShutdown();
    return 0;
}
