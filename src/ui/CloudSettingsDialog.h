#pragma once

#include <string>

namespace recrec
{
    struct CloudDialogValues
    {
        std::wstring endpoint;
        std::wstring bucket;
        std::wstring accessKey;
        std::wstring secretKey;
        std::wstring publicBase;
        std::wstring prefix;
    };

    // Modal native configuration dialog. It uses Win32 EDIT controls because
    // the XAML text controls are not usable in this code-only WinUI host.
    bool ShowCloudSettingsDialog(void* owner, CloudDialogValues& values);
}
