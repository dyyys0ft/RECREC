#pragma once

#include <windows.h>

namespace recrec
{
    class RegionSelector
    {
    public:
        static bool Select(HWND owner, RECT& result);
    };
}
