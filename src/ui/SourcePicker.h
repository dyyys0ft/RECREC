#pragma once

#include "capture/SourceEnumerator.h"

#include <string>
#include <vector>
#include <windows.h>

namespace recrec
{
    // Tabbed source picker: screens, applications, browser tabs and a custom
    // region drawn on screen.
    class SourcePicker
    {
    public:
        static bool Pick(HWND owner, SourceInfo& selected, bool& wantsRegion);
    };
}
