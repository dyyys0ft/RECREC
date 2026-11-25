#pragma once

#include <string>
#include <vector>

namespace recrec
{
    struct HardwareInfo
    {
        std::wstring cpuName;
        int physicalCores = 0;
        int logicalCores = 0;
        int ramGB = 0;
        std::vector<std::wstring> gpus;
        int recommendedHeight = 720;
        int recommendedFps = 10;
        int recommendedBitrate = 6'000'000;

        static HardwareInfo Detect();
        std::wstring GpuSummary() const;
    };
}
