#include "app/HardwareInfo.h"

#include <windows.h>
#include <dxgi1_6.h>
#include <winreg.h>
#include <winrt/base.h>

#include <algorithm>
#include <thread>
#include <vector>

using namespace winrt;

namespace recrec
{
    namespace
    {
        std::wstring CpuName()
        {
            wchar_t buffer[256]{};
            DWORD size = sizeof(buffer);
            if (RegGetValueW(
                    HKEY_LOCAL_MACHINE,
                    L"HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0",
                    L"ProcessorNameString",
                    RRF_RT_REG_SZ,
                    nullptr,
                    buffer,
                    &size) == ERROR_SUCCESS)
            {
                std::wstring name(buffer);
                while (!name.empty() && name.back() == L' ')
                    name.pop_back();
                return name;
            }
            return L"CPU";
        }

        int PhysicalCores()
        {
            DWORD length = 0;
            GetLogicalProcessorInformation(nullptr, &length);
            if (length == 0)
                return 0;

            std::vector<BYTE> buffer(length);
            auto info = reinterpret_cast<PSYSTEM_LOGICAL_PROCESSOR_INFORMATION>(buffer.data());
            if (!GetLogicalProcessorInformation(info, &length))
                return 0;

            int count = 0;
            auto bytes = static_cast<DWORD>(buffer.size());
            for (DWORD offset = 0; offset < bytes;)
            {
                auto current = reinterpret_cast<PSYSTEM_LOGICAL_PROCESSOR_INFORMATION>(
                    buffer.data() + offset);
                if (current->Relationship == RelationProcessorCore)
                    ++count;
                offset += sizeof(SYSTEM_LOGICAL_PROCESSOR_INFORMATION);
            }
            return count;
        }

        int LogicalCores()
        {
            auto count = GetActiveProcessorCount(ALL_PROCESSOR_GROUPS);
            if (count == 0)
                count = std::thread::hardware_concurrency();
            return static_cast<int>(count);
        }

        int RamGB()
        {
            MEMORYSTATUSEX status{};
            status.dwLength = sizeof(status);
            if (!GlobalMemoryStatusEx(&status))
                return 0;
            return static_cast<int>(status.ullTotalPhys / (1024ull * 1024ull * 1024ull));
        }

        std::vector<std::wstring> Gpus()
        {
            std::vector<std::wstring> result;
            com_ptr<IDXGIFactory1> factory;
            if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(factory.put()))))
                return result;

            for (UINT index = 0;; ++index)
            {
                com_ptr<IDXGIAdapter1> adapter;
                if (factory->EnumAdapters1(index, adapter.put()) == DXGI_ERROR_NOT_FOUND)
                    break;

                DXGI_ADAPTER_DESC1 description{};
                if (FAILED(adapter->GetDesc1(&description)))
                    continue;
                if ((description.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0)
                    continue;

                std::wstring name(description.Description);
                if (name.empty() || name.find(L"Basic Render") != std::wstring::npos)
                    continue;
                if (std::find(result.begin(), result.end(), name) == result.end())
                    result.push_back(std::move(name));
            }
            return result;
        }
    }

    HardwareInfo HardwareInfo::Detect()
    {
        HardwareInfo info;
        info.cpuName = CpuName();
        info.physicalCores = PhysicalCores();
        info.logicalCores = LogicalCores();
        info.ramGB = RamGB();
        info.gpus = Gpus();

        if (info.logicalCores <= 4 || (info.ramGB > 0 && info.ramGB <= 8))
        {
            info.recommendedHeight = 720;
            info.recommendedFps = 10;
            info.recommendedBitrate = 3'000'000;
        }
        else if (info.logicalCores <= 8)
        {
            info.recommendedHeight = 720;
            info.recommendedFps = 15;
            info.recommendedBitrate = 3'000'000;
        }
        else
        {
            info.recommendedHeight = 1080;
            info.recommendedFps = 30;
            info.recommendedBitrate = 12'000'000;
        }

        return info;
    }

    std::wstring HardwareInfo::GpuSummary() const
    {
        std::wstring result;
        for (auto const& gpu : gpus)
        {
            if (!result.empty())
                result += L", ";
            result += gpu;
        }
        return result.empty() ? L"GPU" : result;
    }
}
