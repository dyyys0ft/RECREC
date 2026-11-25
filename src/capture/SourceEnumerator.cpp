#include "capture/SourceEnumerator.h"
#include "util/Log.h"

#include <dwmapi.h>
#include <objbase.h>
#include <UIAutomationCore.h>
#include <UIAutomationClient.h>
#include <oleauto.h>
#include <unknwn.h>
#include <winrt/base.h>

#include <algorithm>
#include <cwctype>
#include <vector>

using namespace winrt;
using namespace winrt::Windows::Graphics::Capture;

namespace recrec
{
    namespace
    {
        struct __declspec(uuid("3628e81b-3cac-4c60-b7f4-23ce0e0c3356"))
            IGraphicsCaptureItemInterop : IUnknown
        {
            virtual HRESULT __stdcall CreateForWindow(HWND window, REFIID iid, void** result) = 0;
            virtual HRESULT __stdcall CreateForMonitor(HMONITOR monitor, REFIID iid, void** result) = 0;
        };

        std::wstring WindowText(HWND hwnd)
        {
            auto length = GetWindowTextLengthW(hwnd);
            if (length <= 0)
                return {};

            std::wstring text(static_cast<size_t>(length) + 1, L'\0');
            GetWindowTextW(hwnd, text.data(), length + 1);
            text.resize(static_cast<size_t>(length));
            return text;
        }

        bool IsCloaked(HWND hwnd)
        {
            DWORD cloaked = 0;
            if (FAILED(DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))))
                return false;
            return cloaked != 0;
        }

        bool IsBrowser(std::wstring const& process)
        {
            static const wchar_t* names[] = {
                L"chrome.exe", L"msedge.exe", L"brave.exe", L"firefox.exe",
                L"vivaldi.exe", L"opera.exe", L"arc.exe", L"zen.exe",
                L"chromium.exe"
            };
            for (auto name : names)
            {
                if (_wcsicmp(process.c_str(), name) == 0)
                    return true;
            }
            return false;
        }

        std::wstring CleanTabTitle(std::wstring title, std::wstring const& process)
        {
            for (auto suffix : { L" - Memory usage", L" - High memory usage",
                                 L" - Audio playing", L" - Muted" })
            {
                auto position = title.find(suffix);
                if (position != std::wstring::npos)
                    title.resize(position);
            }

            if (!process.empty())
            {
                auto marker = title.find(L" - " + process);
                if (marker != std::wstring::npos)
                    title.resize(marker);
            }

            while (!title.empty() && iswspace(title.front()))
                title.erase(title.begin());
            while (!title.empty() && iswspace(title.back()))
                title.pop_back();
            return title;
        }

        std::vector<com_ptr<IUIAutomationElement>> FindTabElements(
            IUIAutomation* automation,
            HWND hwnd,
            RECT const& windowRect)
        {
            std::vector<com_ptr<IUIAutomationElement>> result;
            com_ptr<IUIAutomationElement> root;
            auto rootResult = automation->ElementFromHandle(hwnd, root.put());
            if (FAILED(rootResult))
            {
                Log(L"Tabs: ElementFromHandle failed");
                return result;
            }

            VARIANT value;
            VariantInit(&value);
            value.vt = VT_I4;
            value.lVal = UIA_TabItemControlTypeId;

            com_ptr<IUIAutomationCondition> condition;
            if (FAILED(automation->CreatePropertyCondition(
                    UIA_ControlTypePropertyId, value, condition.put())))
            {
                Log(L"Tabs: CreatePropertyCondition failed");
                return result;
            }

            com_ptr<IUIAutomationElementArray> array;
            if (FAILED(root->FindAll(
                    TreeScope_Descendants, condition.get(), array.put())))
            {
                Log(L"Tabs: FindAll failed");
                return result;
            }

            int count = 0;
            array->get_Length(&count);
            Log(L"Tabs: raw tab items " + std::to_wstring(count));
            auto cutoff = windowRect.top + (windowRect.bottom - windowRect.top) * 22 / 100;

            for (int i = 0; i < count; ++i)
            {
                com_ptr<IUIAutomationElement> element;
                if (FAILED(array->GetElement(i, element.put())))
                    continue;

                RECT rect{};
                if (FAILED(element->get_CurrentBoundingRectangle(&rect)))
                    continue;
                if (rect.top > cutoff || rect.right - rect.left < 40)
                    continue;

                BSTR name = nullptr;
                element->get_CurrentName(&name);
                std::wstring title = name ? name : L"";
                SysFreeString(name);

                if (!title.empty())
                    result.push_back(element);
            }

            Log(L"Tabs: filtered tab items " + std::to_wstring(result.size()));
            return result;
        }
    }

    std::vector<SourceInfo> SourceEnumerator::EnumerateDisplays()
    {
        std::vector<SourceInfo> result;
        int index = 0;

        EnumDisplayMonitors(nullptr, nullptr,
            [](HMONITOR monitor, HDC, LPRECT, LPARAM data) -> BOOL
            {
                auto& list = *reinterpret_cast<std::vector<SourceInfo>*>(data);
                MONITORINFOEXW info{};
                info.cbSize = sizeof(info);
                if (GetMonitorInfoW(monitor, &info))
                {
                    auto width = info.rcMonitor.right - info.rcMonitor.left;
                    auto height = info.rcMonitor.bottom - info.rcMonitor.top;
                    std::wstring title = L"Display " + std::to_wstring(list.size() + 1);
                    std::wstring subtitle = std::to_wstring(width) + L" × " + std::to_wstring(height);
                    list.push_back(SourceInfo{
                        SourceKind::Display, std::move(title), std::move(subtitle), nullptr, monitor,
                        width, height, -1, L"" });
                }
                return TRUE;
            },
            reinterpret_cast<LPARAM>(&result));

        return result;
    }

    std::vector<SourceInfo> SourceEnumerator::EnumerateWindows()
    {
        struct Context
        {
            std::vector<SourceInfo>* list;
            DWORD ownProcess;
        };

        std::vector<SourceInfo> result;
        Context context{ &result, GetCurrentProcessId() };

        EnumWindows(
            [](HWND hwnd, LPARAM data) -> BOOL
            {
                auto& ctx = *reinterpret_cast<Context*>(data);
                auto& list = *ctx.list;
                if (!IsWindowVisible(hwnd) || IsCloaked(hwnd))
                    return TRUE;

                auto style = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
                if ((style & WS_EX_TOOLWINDOW) != 0)
                    return TRUE;

                auto text = WindowText(hwnd);
                if (text.empty() || text == L"Program Manager")
                    return TRUE;

                DWORD processId = 0;
                GetWindowThreadProcessId(hwnd, &processId);
                if (processId == ctx.ownProcess || processId == 0)
                    return TRUE;

                RECT rect{};
                if (!GetWindowRect(hwnd, &rect) || rect.right - rect.left < 80 ||
                    rect.bottom - rect.top < 40)
                    return TRUE;

                // WGC captures the window content (client area), not the frame
                // with its invisible borders. Reporting the client size keeps
                // the resolution label equal to the real video size.
                RECT client{};
                auto width = rect.right - rect.left;
                auto height = rect.bottom - rect.top;
                if (GetClientRect(hwnd, &client) &&
                    client.right - client.left >= 80 &&
                    client.bottom - client.top >= 40)
                {
                    width = client.right - client.left;
                    height = client.bottom - client.top;
                }

                std::wstring app = L"Application";
                HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, processId);
                if (process)
                {
                    wchar_t path[MAX_PATH]{};
                    DWORD size = MAX_PATH;
                    if (QueryFullProcessImageNameW(process, 0, path, &size))
                    {
                        auto name = std::wstring(path);
                        auto slash = name.find_last_of(L"\\/");
                        if (slash != std::wstring::npos)
                            name = name.substr(slash + 1);
                        app = name;
                    }
                    CloseHandle(process);
                }

                list.push_back(SourceInfo{
                    SourceKind::Window, text, app, hwnd, nullptr,
                    width, height, -1, app });
                return TRUE;
            },
            reinterpret_cast<LPARAM>(&context));

        std::sort(result.begin(), result.end(), [](SourceInfo const& a, SourceInfo const& b)
        {
            auto c = _wcsicmp(a.subtitle.c_str(), b.subtitle.c_str());
            return c != 0 ? c < 0 : _wcsicmp(a.title.c_str(), b.title.c_str()) < 0;
        });
        return result;
    }

    GraphicsCaptureItem SourceEnumerator::CreateItem(SourceInfo const& source)
    {
        auto interop = get_activation_factory<GraphicsCaptureItem, IGraphicsCaptureItemInterop>();
        GraphicsCaptureItem item{ nullptr };

        HRESULT hr = (source.kind == SourceKind::Display || source.kind == SourceKind::Region)
            ? interop->CreateForMonitor(source.monitor, guid_of<GraphicsCaptureItem>(), put_abi(item))
            : interop->CreateForWindow(source.hwnd, guid_of<GraphicsCaptureItem>(), put_abi(item));

        check_hresult(hr);
        return item;
    }

    std::vector<SourceInfo> SourceEnumerator::EnumerateTabs()
    {
        std::vector<SourceInfo> result;
        auto tabsStart = GetTickCount64();
        auto windows = EnumerateWindows();

        com_ptr<IUIAutomation> automation;
        if (FAILED(CoCreateInstance(
                CLSID_CUIAutomation, nullptr, CLSCTX_INPROC_SERVER,
                IID_PPV_ARGS(automation.put()))))
            return result;

        // Never let a hung browser freeze the picker for long.
        auto automation2 = automation.try_as<IUIAutomation2>();
        if (automation2)
        {
            automation2->put_ConnectionTimeout(2500);
            automation2->put_TransactionTimeout(2500);
        }

        for (auto const& window : windows)
        {
            Log(L"Tab scan: " + window.processName + L" | " + window.title);
            if (!IsBrowser(window.processName))
                continue;

            Log(L"Tabs: browser window " + window.processName + L" / " + window.title);

            RECT rect{};
            if (!GetWindowRect(window.hwnd, &rect))
                continue;

            auto tabs = FindTabElements(automation.get(), window.hwnd, rect);
            int index = 0;
            for (auto const& element : tabs)
            {
                BSTR raw = nullptr;
                element->get_CurrentName(&raw);
                std::wstring title = CleanTabTitle(raw ? raw : L"", window.processName);
                SysFreeString(raw);
                if (title.empty())
                    continue;

                SourceInfo tab;
                tab.kind = SourceKind::Tab;
                tab.title = title;
                tab.subtitle = window.subtitle + L" - " + window.title;
                tab.hwnd = window.hwnd;
                tab.width = window.width;
                tab.height = window.height;
                tab.tabIndex = index++;
                tab.processName = window.processName;
                result.push_back(std::move(tab));
            }
        }

        Log(L"Tabs: " + std::to_wstring(result.size()) + L" tabs in " +
            std::to_wstring(GetTickCount64() - tabsStart) + L" ms");
        return result;
    }

    RECT SourceEnumerator::TabContentRect(SourceInfo const& source)
    {
        RECT result{};
        if (!source.hwnd)
            return result;

        com_ptr<IUIAutomation> automation;
        if (FAILED(CoCreateInstance(
                CLSID_CUIAutomation, nullptr, CLSCTX_INPROC_SERVER,
                IID_PPV_ARGS(automation.put()))))
            return result;

        com_ptr<IUIAutomationElement> window;
        if (FAILED(automation->ElementFromHandle(source.hwnd, window.put())))
            return result;

        VARIANT value{};
        value.vt = VT_I4;
        value.lVal = UIA_DocumentControlTypeId;
        com_ptr<IUIAutomationCondition> condition;
        if (FAILED(automation->CreatePropertyCondition(
                UIA_ControlTypePropertyId, value, condition.put())))
            return result;

        com_ptr<IUIAutomationElement> document;
        if (FAILED(window->FindFirst(
                TreeScope_Descendants, condition.get(), document.put())) || !document)
            return result;

        RECT client{};
        if (!GetClientRect(source.hwnd, &client))
            return result;

        POINT clientOrigin{ 0, 0 };
        if (!ClientToScreen(source.hwnd, &clientOrigin))
            return result;

        RECT documentRect{};
        if (FAILED(document->get_CurrentBoundingRectangle(&documentRect)))
            return result;

        // WGC delivers the client area, so the crop must be relative to the
        // client origin, not to the window frame (otherwise the page is cut).
        auto width = client.right - client.left;
        auto height = client.bottom - client.top;
        result.left = std::clamp(documentRect.left - clientOrigin.x, 0L, width);
        result.top = std::clamp(documentRect.top - clientOrigin.y, 0L, height);
        result.right = std::clamp(documentRect.right - clientOrigin.x, 0L, width);
        result.bottom = std::clamp(documentRect.bottom - clientOrigin.y, 0L, height);
        return result;
    }

    void SourceEnumerator::ActivateTab(SourceInfo const& source)
    {
        if (!source.hwnd || source.tabIndex < 0)
            return;

        ShowWindow(source.hwnd, SW_RESTORE);
        SetForegroundWindow(source.hwnd);
        Sleep(150);

        com_ptr<IUIAutomation> automation;
        if (FAILED(CoCreateInstance(
                CLSID_CUIAutomation, nullptr, CLSCTX_INPROC_SERVER,
                IID_PPV_ARGS(automation.put()))))
            return;

        RECT rect{};
        if (!GetWindowRect(source.hwnd, &rect))
            return;

        auto tabs = FindTabElements(automation.get(), source.hwnd, rect);
        com_ptr<IUIAutomationElement> target;
        for (auto const& element : tabs)
        {
            BSTR raw = nullptr;
            element->get_CurrentName(&raw);
            std::wstring title = CleanTabTitle(raw ? raw : L"", source.processName);
            SysFreeString(raw);
            if (title == source.title)
            {
                target = element;
                break;
            }
        }

        if (!target && source.tabIndex < static_cast<int>(tabs.size()))
            target = tabs[source.tabIndex];

        if (!target)
            return;

        com_ptr<IUIAutomationSelectionItemPattern> selection;
        if (SUCCEEDED(target->GetCurrentPattern(
                UIA_SelectionItemPatternId,
                reinterpret_cast<IUnknown**>(selection.put()))))
        {
            selection->Select();
        }
        else
        {
            com_ptr<IUIAutomationInvokePattern> invoke;
            if (SUCCEEDED(target->GetCurrentPattern(
                    UIA_InvokePatternId,
                    reinterpret_cast<IUnknown**>(invoke.put()))))
                invoke->Invoke();
        }

        target->SetFocus();
        Sleep(150);
    }
}
