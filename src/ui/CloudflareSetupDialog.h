#pragma once

#include <string>

namespace recrec
{
    struct CloudflareSetupDialogResult
    {
        bool accepted = false;
        std::wstring apiToken;
    };

    // Native modal dialog (XAML text controls are not usable in this host).
    bool ShowCloudflareSetupDialog(void* owner,
        CloudflareSetupDialogResult& result);
}