#include "ui/MainWindow.h"
#include "ui/HudWindow.h"
#include "ui/WebcamOverlay.h"
#include "ui/SourcePicker.h"

#include "app/RecordingController.h"
#include "app/Localization.h"
#include "app/AdminAuth.h"
#include "app/CloudflareSetup.h"
#include "app/VideoTools.h"
#include "net/R2Uploader.h"
#include "net/CloudAdminClient.h"
#include "ui/CloudSettingsDialog.h"
#include "ui/CloudflareSetupDialog.h"
#include "app/Transcriber.h"
#include "audio/WasapiCapture.h"
#include "capture/WgcCapture.h"
#include "capture/RegionSelector.h"
#include "graphics/PreviewRenderer.h"
#include "graphics/FrameScaler.h"
#include "util/Log.h"

#include <commctrl.h>
#include <dwmapi.h>
#include <wincodec.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <shellapi.h>
#include <winrt/Microsoft.UI.Windowing.h>
#include <winrt/Microsoft.UI.Xaml.Media.Imaging.h>
#include <winrt/Microsoft.UI.Xaml.Media.h>
#include <winrt/Microsoft.UI.Xaml.Controls.Primitives.h>
#include <winrt/Microsoft.UI.Xaml.Automation.h>
#include <winrt/Windows.Data.Json.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.UI.h>
#include <winrt/Windows.UI.Text.h>
#include <winrt/base.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <ctime>
#include <cwchar>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <sstream>
#include <thread>
#include <utility>

using namespace winrt;
using namespace winrt::Microsoft::UI::Xaml;
using namespace winrt::Microsoft::UI::Xaml::Controls;
using namespace winrt::Microsoft::UI::Xaml::Controls::Primitives;
using namespace winrt::Microsoft::UI::Xaml::Media;

namespace recrec
{
    namespace
    {
        SolidColorBrush Brush(uint8_t r, uint8_t g, uint8_t b, uint8_t a = 255)
        {
            return SolidColorBrush(winrt::Windows::UI::Color{ a, r, g, b });
        }

        TextBlock Label(std::wstring const& text, double size, SolidColorBrush const& color)
        {
            TextBlock block;
            block.Text(text);
            block.FontSize(size);
            block.Foreground(color);
            return block;
        }

        void CopyTextToClipboard(std::wstring const& text)
        {
            if (!OpenClipboard(nullptr))
                return;
            EmptyClipboard();
            auto bytes = (text.size() + 1) * sizeof(wchar_t);
            if (auto memory = GlobalAlloc(GMEM_MOVEABLE, bytes))
            {
                if (auto target = GlobalLock(memory))
                {
                    memcpy(target, text.c_str(), bytes);
                    GlobalUnlock(memory);
                    if (!SetClipboardData(CF_UNICODETEXT, memory))
                        GlobalFree(memory);
                }
                else
                {
                    GlobalFree(memory);
                }
            }
            CloseClipboard();
        }

        bool SaveHBitmapAsPng(HBITMAP bitmap, std::wstring const& path,
            std::wstring& error)
        {
            winrt::com_ptr<IWICImagingFactory> factory;
            if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr,
                    CLSCTX_INPROC_SERVER, IID_PPV_ARGS(factory.put()))))
            {
                error = L"No se pudo iniciar WIC";
                return false;
            }

            winrt::com_ptr<IWICBitmap> source;
            if (FAILED(factory->CreateBitmapFromHBITMAP(bitmap, nullptr,
                    WICBitmapIgnoreAlpha, source.put())))
            {
                error = L"No se pudo convertir la captura";
                return false;
            }

            winrt::com_ptr<IWICStream> stream;
            if (FAILED(factory->CreateStream(stream.put())) ||
                FAILED(stream->InitializeFromFilename(path.c_str(),
                    GENERIC_WRITE)))
            {
                error = L"No se pudo crear el archivo PNG";
                return false;
            }

            winrt::com_ptr<IWICBitmapEncoder> encoder;
            if (FAILED(factory->CreateEncoder(GUID_ContainerFormatPng, nullptr,
                    encoder.put())) ||
                FAILED(encoder->Initialize(stream.get(),
                    WICBitmapEncoderNoCache)))
            {
                error = L"No se pudo iniciar el codificador PNG";
                return false;
            }

            winrt::com_ptr<IWICBitmapFrameEncode> frame;
            winrt::com_ptr<IPropertyBag2> properties;
            if (FAILED(encoder->CreateNewFrame(frame.put(),
                    properties.put())) ||
                FAILED(frame->Initialize(properties.get())))
            {
                error = L"No se pudo crear el cuadro PNG";
                return false;
            }

            UINT width = 0;
            UINT height = 0;
            source->GetSize(&width, &height);
            frame->SetSize(width, height);
            WICPixelFormatGUID format = GUID_WICPixelFormat32bppBGRA;
            frame->SetPixelFormat(&format);
            if (FAILED(frame->WriteSource(source.get(), nullptr)) ||
                FAILED(frame->Commit()) || FAILED(encoder->Commit()))
            {
                error = L"No se pudo escribir el PNG";
                return false;
            }
            return true;
        }

        void MoveScreenshots(std::wstring const& from, std::wstring const& to)
        {
            if (from.empty() || to.empty())
                return;
            if (_wcsicmp(from.c_str(), to.c_str()) == 0)
                return;

            std::error_code error;
            std::filesystem::create_directories(to, error);
            for (auto const& entry : std::filesystem::directory_iterator(from,
                     error))
            {
                if (!entry.is_regular_file(error))
                    continue;
                auto name = entry.path().filename().wstring();
                if (name.rfind(L"screenshot-", 0) != 0)
                    continue;
                auto target = std::filesystem::path(to) / name;
                std::filesystem::rename(entry.path(), target, error);
                if (error)
                {
                    error.clear();
                    std::filesystem::copy_file(entry.path(), target,
                        std::filesystem::copy_options::overwrite_existing,
                        error);
                    if (!error)
                        std::filesystem::remove(entry.path(), error);
                }
                error.clear();
            }
            std::filesystem::remove(from, error);
        }

        Border Card(UIElement const& child)
        {
            Border border;
            border.Background(Brush(27, 27, 30));
            border.BorderBrush(Brush(41, 41, 46));
            border.BorderThickness(Thickness{ 1, 1, 1, 1 });
            border.CornerRadius(CornerRadius{ 16, 16, 16, 16 });
            border.Padding(Thickness{ 15, 13, 15, 13 });
            border.Child(child);
            return border;
        }

        ToggleButton MakeSwitch(bool on)
        {
            ToggleButton button;
            button.Width(46);
            button.Height(28);
            button.MinWidth(0);
            button.MinHeight(0);
            button.Padding(Thickness{ 0, 0, 0, 0 });
            button.Background(Brush(0, 0, 0, 0));
            button.BorderThickness(Thickness{ 0, 0, 0, 0 });
            button.HorizontalAlignment(HorizontalAlignment::Right);
            button.VerticalAlignment(VerticalAlignment::Center);

            auto resources = button.Resources();
            wchar_t const* keys[] = {
                L"ToggleButtonBackground",
                L"ToggleButtonBackgroundPointerOver",
                L"ToggleButtonBackgroundPressed",
                L"ToggleButtonBackgroundChecked",
                L"ToggleButtonBackgroundCheckedPointerOver",
                L"ToggleButtonBackgroundCheckedPressed",
                L"ToggleButtonBorderBrush",
                L"ToggleButtonBorderBrushPointerOver",
                L"ToggleButtonBorderBrushPressed",
                L"ToggleButtonBorderBrushChecked",
                L"ToggleButtonBorderBrushCheckedPointerOver",
                L"ToggleButtonBorderBrushCheckedPressed"
            };
            for (auto key : keys)
                resources.Insert(box_value(key), Brush(0, 0, 0, 0));

            auto track = Border();
            track.Width(44);
            track.Height(26);
            track.CornerRadius(CornerRadius{ 13, 13, 13, 13 });
            track.Background(Brush(60, 60, 66));
            track.HorizontalAlignment(HorizontalAlignment::Left);
            track.VerticalAlignment(VerticalAlignment::Center);

            auto thumb = Border();
            thumb.Width(20);
            thumb.Height(20);
            thumb.CornerRadius(CornerRadius{ 10, 10, 10, 10 });
            thumb.Background(Brush(248, 248, 250));
            thumb.VerticalAlignment(VerticalAlignment::Center);

            auto grid = Grid();
            grid.Width(44);
            grid.Height(26);
            grid.Children().Append(track);
            grid.Children().Append(thumb);
            button.Content(grid);

            auto paint = [track, thumb](bool value) mutable
            {
                track.Background(value ? Brush(61, 220, 90) : Brush(60, 60, 66));
                thumb.HorizontalAlignment(value
                    ? HorizontalAlignment::Right : HorizontalAlignment::Left);
                thumb.Margin(value
                    ? Thickness{ 0, 0, 3, 0 } : Thickness{ 3, 0, 0, 0 });
            };
            paint(on);
            button.IsChecked(on);
            button.Checked([paint](auto const&, auto const&) mutable { paint(true); });
            button.Unchecked([paint](auto const&, auto const&) mutable { paint(false); });
            return button;
        }

        Grid SwitchLine(ToggleButton const& toggle, std::wstring const& text)
        {
            auto grid = Grid();
            grid.MinHeight(30);
            ColumnDefinition first;
            first.Width(GridLength{ 1, GridUnitType::Star });
            grid.ColumnDefinitions().Append(first);
            ColumnDefinition second;
            second.Width(GridLength{ 1, GridUnitType::Auto });
            grid.ColumnDefinitions().Append(second);
            auto label = Label(text, 13, Brush(245, 245, 247));
            label.VerticalAlignment(VerticalAlignment::Center);
            label.TextTrimming(TextTrimming::CharacterEllipsis);
            grid.Children().Append(label);
            // The switch itself has no text, so it needs the label as its
            // accessible name for screen readers and UI automation.
            winrt::Microsoft::UI::Xaml::Automation::AutomationProperties::SetName(
                toggle, winrt::hstring(text));
            Grid::SetColumn(toggle, 1);
            grid.Children().Append(toggle);
            return grid;
        }

        Button FlatButton(std::wstring const& text)
        {
            Button button;
            button.Content(box_value(winrt::hstring(text)));
            button.Height(34);
            button.Padding(Thickness{ 12, 0, 12, 0 });
            button.CornerRadius(CornerRadius{ 9, 9, 9, 9 });
            button.Background(Brush(42, 42, 46));
            button.Foreground(Brush(245, 245, 247));
            button.BorderThickness(Thickness{ 0, 0, 0, 0 });
            button.FontSize(12);
            return button;
        }

        std::wstring FormatBytesCompact(long long bytes)
        {
            if (bytes <= 0)
                return L"0 B";
            static wchar_t const* units[] = { L"B", L"KB", L"MB", L"GB", L"TB" };
            double value = static_cast<double>(bytes);
            int unit = 0;
            while (value >= 1024.0 && unit < 4)
            {
                value /= 1024.0;
                ++unit;
            }
            wchar_t buffer[64]{};
            swprintf_s(buffer, unit == 0 ? L"%.0f %s" : L"%.2f %s",
                value, units[unit]);
            return buffer;
        }

        std::wstring FormatHistoryDate(long long seconds)
        {
            if (seconds <= 0)
                return L"—";
            std::time_t value = static_cast<std::time_t>(seconds);
            std::tm local{};
            localtime_s(&local, &value);
            wchar_t buffer[64]{};
            wcsftime(buffer, 64, L"%d/%m/%Y %H:%M", &local);
            return buffer;
        }

        long long RetryDelaySeconds(int attempts)
        {
            long long delay = 300;
            for (int i = 1; i < attempts && delay < 21600; ++i)
                delay *= 2;
            return delay > 21600 ? 21600 : delay;
        }

        std::wstring UploadStatusText(std::wstring const& status)
        {
            if (status == L"uploaded")
                return Tr(L"Uploaded", L"Subido");
            if (status == L"pending")
                return Tr(L"Pending", L"Pendiente");
            if (status == L"queued")
                return Tr(L"Queued", L"En cola");
            if (status == L"uploading")
                return Tr(L"Uploading", L"Subiendo");
            if (status == L"failed")
                return Tr(L"Failed", L"Error");
            if (status == L"missing")
                return Tr(L"File missing", L"Archivo no encontrado");
            if (status == L"local")
                return Tr(L"Local", L"Local");
            return status;
        }

        SolidColorBrush UploadStatusBackground(std::wstring const& status)
        {
            if (status == L"uploaded")
                return Brush(18, 53, 31);
            if (status == L"failed")
                return Brush(58, 22, 24);
            if (status == L"uploading")
                return Brush(20, 40, 55);
            if (status == L"pending" || status == L"queued")
                return Brush(58, 47, 18);
            if (status == L"missing")
                return Brush(52, 34, 18);
            return Brush(42, 42, 48);
        }

        SolidColorBrush UploadStatusForeground(std::wstring const& status)
        {
            if (status == L"uploaded")
                return Brush(110, 231, 160);
            if (status == L"failed")
                return Brush(248, 113, 113);
            if (status == L"uploading")
                return Brush(125, 211, 252);
            if (status == L"pending" || status == L"queued")
                return Brush(245, 196, 81);
            if (status == L"missing")
                return Brush(245, 158, 11);
            return Brush(168, 168, 176);
        }

        // The main window is the only visible top-level window of this
        // process with the WinUI desktop class.
        HWND FindAppWindow()
        {
            struct Finder { DWORD pid; HWND found; };
            Finder state{ GetCurrentProcessId(), nullptr };
            EnumWindows([](HWND hwnd, LPARAM param) -> BOOL
            {
                auto& state = *reinterpret_cast<Finder*>(param);
                DWORD pid = 0;
                GetWindowThreadProcessId(hwnd, &pid);
                if (pid != state.pid || !IsWindowVisible(hwnd))
                    return TRUE;
                wchar_t name[64]{};
                GetClassNameW(hwnd, name, 64);
                if (wcscmp(name, L"WinUIDesktopWin32WindowClass") == 0)
                {
                    state.found = hwnd;
                    return FALSE;
                }
                return TRUE;
            }, reinterpret_cast<LPARAM>(&state));
            return state.found;
        }

        // Assets live next to the executable (assets\logo.png) so a published
        // build keeps them, with a per-user fallback for quick changes.
        std::wstring FindAsset(std::wstring const& name)
        {
            wchar_t module[MAX_PATH]{};
            if (GetModuleFileNameW(nullptr, module, MAX_PATH) > 0)
            {
                auto candidate = std::filesystem::path(module).parent_path() /
                    L"assets" / name;
                std::error_code error;
                if (std::filesystem::exists(candidate, error))
                    return candidate.wstring();
            }

            wchar_t local[MAX_PATH]{};
            auto size = GetEnvironmentVariableW(L"LOCALAPPDATA", local, MAX_PATH);
            if (size > 0)
            {
                auto candidate = std::filesystem::path(local) / L"Recrec" / name;
                std::error_code error;
                if (std::filesystem::exists(candidate, error))
                    return candidate.wstring();
            }
            return {};
        }

        struct Section
        {
            Border Box{ nullptr };
            StackPanel Content{ nullptr };
        };

        // A titled block whose header collapses its body. The chevron and the
        // accessibility name follow the state; onToggle persists the choice.
        Section MakeSection(std::wstring const& title, bool collapsed,
            std::function<void(bool)> onToggle = {})
        {
            Section section;
            section.Box = Border();
            section.Box.Background(Brush(0, 0, 0, 0));
            section.Box.BorderThickness(Thickness{ 0, 0, 0, 0 });
            section.Box.Padding(Thickness{ 0, 0, 0, 0 });

            auto panel = StackPanel();
            panel.Spacing(8);

            auto label = Label(title, 10.5, Brush(130, 130, 138));
            label.FontWeight(winrt::Windows::UI::Text::FontWeights::SemiBold());
            label.CharacterSpacing(110);
            label.VerticalAlignment(VerticalAlignment::Center);

            auto chevron = FontIcon();
            chevron.FontFamily(FontFamily(L"Segoe MDL2 Assets"));
            chevron.FontSize(11);
            chevron.Glyph(L"\uE70D");
            chevron.Foreground(Brush(130, 130, 138));
            chevron.VerticalAlignment(VerticalAlignment::Center);

            auto headerContent = Grid();
            ColumnDefinition headerTitleColumn;
            headerTitleColumn.Width(GridLength{ 1, GridUnitType::Star });
            headerContent.ColumnDefinitions().Append(headerTitleColumn);
            ColumnDefinition headerChevronColumn;
            headerChevronColumn.Width(GridLength{ 1, GridUnitType::Auto });
            headerContent.ColumnDefinitions().Append(headerChevronColumn);
            headerContent.Children().Append(label);
            Grid::SetColumn(chevron, 1);
            headerContent.Children().Append(chevron);

            auto header = Button();
            header.Content(headerContent);
            header.Padding(Thickness{ 0, 2, 0, 2 });
            header.MinHeight(22);
            header.HorizontalAlignment(HorizontalAlignment::Stretch);
            header.HorizontalContentAlignment(HorizontalAlignment::Stretch);
            header.Background(Brush(0, 0, 0, 0));
            header.BorderThickness(Thickness{ 0, 0, 0, 0 });
            header.CornerRadius(CornerRadius{ 6, 6, 6, 6 });
            // Keyboard focus: a thin green outline instead of the default
            // white rectangle, which is far too loud on a card header.
            header.FocusVisualPrimaryBrush(Brush(61, 220, 90));
            header.FocusVisualSecondaryBrush(Brush(0, 0, 0, 0));
            header.FocusVisualPrimaryThickness(Thickness{ 1, 1, 1, 1 });
            header.FocusVisualSecondaryThickness(Thickness{ 0, 0, 0, 0 });
            header.FocusVisualMargin(Thickness{ 0, 0, 0, 0 });
            {
                // A very light hover wash is the only feedback: the header
                // must keep the flat look of the section labels.
                auto resources = header.Resources();
                wchar_t const* keys[] = {
                    L"ButtonBackground",
                    L"ButtonBorderBrush",
                    L"ButtonBorderBrushPointerOver",
                    L"ButtonBorderBrushPressed"
                };
                for (auto key : keys)
                    resources.Insert(box_value(key), Brush(0, 0, 0, 0));
                resources.Insert(box_value(L"ButtonBackgroundPointerOver"),
                    Brush(255, 255, 255, 10));
                resources.Insert(box_value(L"ButtonBackgroundPressed"),
                    Brush(255, 255, 255, 16));
            }

            auto content = StackPanel();
            content.Spacing(8);

            panel.Children().Append(header);
            panel.Children().Append(content);
            section.Box.Child(panel);
            section.Content = content;

            auto state = std::make_shared<bool>(collapsed);
            auto apply = [state, content, chevron, header, title](bool isCollapsed)
            {
                *state = isCollapsed;
                content.Visibility(isCollapsed
                    ? Visibility::Collapsed : Visibility::Visible);
                chevron.Glyph(isCollapsed ? L"\uE76C" : L"\uE70D");
                auto text = (isCollapsed ? Tr(L"Expand ", L"Expandir ")
                                         : Tr(L"Collapse ", L"Contraer ")) + title;
                winrt::Microsoft::UI::Xaml::Automation::AutomationProperties::SetName(
                    header, winrt::hstring(text));
            };
            header.Click([state, apply, onToggle](auto const&, RoutedEventArgs const&)
            {
                apply(!*state);
                if (onToggle)
                    onToggle(*state);
            });
            apply(collapsed);
            return section;
        }

        RowDefinition Row(GridLength height)
        {
            RowDefinition row;
            row.Height(height);
            return row;
        }

        ColumnDefinition Col(GridLength width)
        {
            ColumnDefinition column;
            column.Width(width);
            return column;
        }

        std::wstring ElapsedText(std::chrono::steady_clock::duration elapsed)
        {
            auto seconds = std::chrono::duration_cast<std::chrono::seconds>(elapsed).count();
            wchar_t buffer[32]{};
            swprintf_s(buffer, L"%02lld:%02lld", seconds / 60, seconds % 60);
            return buffer;
        }

        void RevealInExplorer(std::wstring const& path)
        {
            auto pidl = ILCreateFromPathW(path.c_str());
            if (!pidl)
                return;
            SHOpenFolderAndSelectItems(pidl, 0, nullptr, 0);
            ILFree(pidl);
        }

        bool PickFolder(std::wstring const& initial, std::wstring& result)
        {
            com_ptr<IFileOpenDialog> dialog;
            if (FAILED(CoCreateInstance(
                    CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER,
                    IID_PPV_ARGS(dialog.put()))))
                return false;

            DWORD options = 0;
            dialog->GetOptions(&options);
            dialog->SetOptions(options | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST);

            if (!initial.empty() && std::filesystem::is_directory(initial))
            {
                com_ptr<IShellItem> folder;
                if (SUCCEEDED(SHCreateItemFromParsingName(
                        initial.c_str(), nullptr, IID_PPV_ARGS(folder.put()))))
                    dialog->SetFolder(folder.get());
            }

            if (FAILED(dialog->Show(nullptr)))
                return false;

            com_ptr<IShellItem> item;
            if (FAILED(dialog->GetResult(item.put())))
                return false;

            PWSTR raw = nullptr;
            if (FAILED(item->GetDisplayName(SIGDN_FILESYSPATH, &raw)) || !raw)
                return false;

            result = raw;
            CoTaskMemFree(raw);
            return true;
        }

        bool PickAudioFile(std::wstring& result)
        {
            com_ptr<IFileOpenDialog> dialog;
            if (FAILED(CoCreateInstance(
                    CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER,
                    IID_PPV_ARGS(dialog.put()))))
                return false;

            DWORD options = 0;
            dialog->GetOptions(&options);
            dialog->SetOptions(options | FOS_FORCEFILESYSTEM | FOS_FILEMUSTEXIST);

            COMDLG_FILTERSPEC filters[] = {
                { L"Audio o video", L"*.mp3;*.wav;*.m4a;*.aac;*.flac;*.ogg;*.opus;*.mp4;*.mkv;*.webm;*.mov;*.avi" },
                { L"Todos los archivos", L"*.*" }
            };
            dialog->SetFileTypes(
                static_cast<UINT>(std::size(filters)), filters);
            dialog->SetTitle(L"recrec");

            if (FAILED(dialog->Show(nullptr)))
                return false;

            com_ptr<IShellItem> item;
            if (FAILED(dialog->GetResult(item.put())))
                return false;

            PWSTR raw = nullptr;
            if (FAILED(item->GetDisplayName(SIGDN_FILESYSPATH, &raw)) || !raw)
                return false;

            result = raw;
            CoTaskMemFree(raw);
            return true;
        }

        bool PickSaveFile(std::wstring const& defaultPath, std::wstring& result)
        {
            Log(L"Save prompt: opening");
            com_ptr<IFileSaveDialog> dialog;
            auto created = CoCreateInstance(
                CLSID_FileSaveDialog, nullptr, CLSCTX_INPROC_SERVER,
                IID_PPV_ARGS(dialog.put()));
            if (FAILED(created))
            {
                Log(L"Save prompt: CoCreateInstance failed");
                return false;
            }

            COMDLG_FILTERSPEC filter{ L"MP4 video", L"*.mp4" };
            dialog->SetFileTypes(1, &filter);
            dialog->SetDefaultExtension(L"mp4");

            std::filesystem::path defaultFile(defaultPath);
            dialog->SetFileName(defaultFile.filename().c_str());

            auto folderPath = defaultFile.parent_path();
            if (!folderPath.empty())
            {
                std::error_code error;
                std::filesystem::create_directories(folderPath, error);
                com_ptr<IShellItem> folder;
                if (SUCCEEDED(SHCreateItemFromParsingName(
                        folderPath.c_str(), nullptr, IID_PPV_ARGS(folder.put()))))
                    dialog->SetFolder(folder.get());
            }

            DWORD options = 0;
            dialog->GetOptions(&options);
            dialog->SetOptions(options | FOS_FORCEFILESYSTEM |
                FOS_OVERWRITEPROMPT | FOS_PATHMUSTEXIST);

            if (FAILED(dialog->Show(GetActiveWindow())))
            {
                Log(L"Save prompt: Show failed or cancelled");
                return false;
            }

            com_ptr<IShellItem> item;
            if (FAILED(dialog->GetResult(item.put())))
                return false;

            PWSTR raw = nullptr;
            if (FAILED(item->GetDisplayName(SIGDN_FILESYSPATH, &raw)) || !raw)
                return false;

            std::filesystem::path chosen(raw);
            CoTaskMemFree(raw);
            if (chosen.extension().empty())
                chosen.replace_extension(L".mp4");
            result = chosen.wstring();
            Log(L"Save prompt: " + result);
            return true;
        }

        std::pair<int, int> FitSize(int width, int height, int targetHeight)
        {
            if (targetHeight <= 0 || height <= targetHeight)
                return { width, height };

            auto outHeight = targetHeight & ~1;
            auto outWidth = static_cast<int>(std::lround(
                width * static_cast<double>(outHeight) / height));
            outWidth = std::max(2, outWidth & ~1);
            return { outWidth, outHeight };
        }

        // The recording canvas: always the resolution of the screen that holds
        // the source. Window/tab/region content is fitted inside it.
        std::pair<int, int> CanvasSize(SourceInfo const& source)
        {
            HMONITOR monitor = nullptr;
            if (source.kind == SourceKind::Display || source.kind == SourceKind::Region)
            {
                monitor = source.monitor;
            }
            else if (source.hwnd)
            {
                monitor = MonitorFromWindow(source.hwnd, MONITOR_DEFAULTTONEAREST);
            }

            MONITORINFO info{};
            info.cbSize = sizeof(info);
            if (monitor && GetMonitorInfoW(monitor, &info))
            {
                return { static_cast<int>(info.rcMonitor.right - info.rcMonitor.left),
                         static_cast<int>(info.rcMonitor.bottom - info.rcMonitor.top) };
            }

            return { GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN) };
        }

        // Keeps a browser-tab preview cropped to the page area while the
        // window is resized (the browser chrome keeps a fixed pixel height).
        struct TabCropTracker
        {
            int left = 0;
            int top = 0;
            int right = 0;
            int bottom = 0;
            int lastWidth = 0;
            int lastHeight = 0;

            void Update(FrameScaler& scaler, int width, int height)
            {
                if (width <= 0 || height <= 0 ||
                    (width == lastWidth && height == lastHeight))
                    return;

                lastWidth = width;
                lastHeight = height;
                scaler.SetSourceRect(left, top,
                    std::max(32, width - left - right),
                    std::max(32, height - top - bottom));
            }
        };

        void TrimMemory()
        {
            SetProcessWorkingSetSize(
                GetCurrentProcess(),
                static_cast<SIZE_T>(-1),
                static_cast<SIZE_T>(-1));
        }
    }

    MainWindow::MainWindow(std::shared_ptr<Settings> settings)
        : m_settings(std::move(settings))
    {
        m_controller = std::make_unique<RecordingController>(m_settings);
        m_preview = std::make_unique<PreviewRenderer>();
        m_hardware = HardwareInfo::Detect();

        m_window = Window();
        m_window.Title(L"RECREC");

        auto titleBar = m_window.AppWindow().TitleBar();
        if (titleBar)
        {
            auto background = winrt::Windows::UI::Color{ 255, 17, 17, 19 };
            auto foreground = winrt::Windows::UI::Color{ 255, 245, 245, 247 };
            titleBar.BackgroundColor(background);
            titleBar.ForegroundColor(foreground);
            titleBar.ButtonBackgroundColor(background);
            titleBar.ButtonForegroundColor(foreground);
            titleBar.ButtonHoverBackgroundColor(winrt::Windows::UI::Color{ 255, 40, 40, 44 });
            titleBar.ButtonHoverForegroundColor(foreground);
            titleBar.ButtonPressedBackgroundColor(winrt::Windows::UI::Color{ 255, 52, 52, 58 });
            titleBar.ButtonPressedForegroundColor(foreground);
        }

        auto iconPath = FindAsset(L"recrec.ico");
        if (iconPath.empty())
            iconPath = FindAsset(L"logo.ico");
        if (!iconPath.empty())
        {
            try { m_window.AppWindow().SetIcon(iconPath); } catch (...) { }
        }

        BuildUi();

        m_uploadHistory.Load();
        m_uploadHistory.ScanFolder(m_settings->outputDir);
        m_uploadHistory.Save();
        RefreshUploadHistory();

        m_timer = DispatcherTimer();
        m_timer.Interval(std::chrono::milliseconds(500));
        m_timer.Tick([this](auto const&, auto const&) { OnRecordingTick(); });

        m_busyTimer = DispatcherTimer();
        m_busyTimer.Interval(std::chrono::milliseconds(350));
        m_busyTimer.Tick([this](auto const&, auto const&)
        {
            m_busyPhase = (m_busyPhase + 1) % 4;
            m_busyText.Text(winrt::hstring(
                m_busyBase + std::wstring(static_cast<size_t>(m_busyPhase), L'.')));

            // Saving watchdog: the finalize runs off the UI thread, so this
            // timer keeps firing while it works. If the encoder stalls the
            // user is told instead of watching a spinner forever.
            if (!m_saving)
                return;
            auto elapsed = std::chrono::duration_cast<std::chrono::seconds>(
                std::chrono::steady_clock::now() - m_saveBegan).count();
            if (elapsed <= 10)
                return;
            if (elapsed <= 45)
            {
                m_busyText.Text(winrt::hstring(Tr(
                    L"Still saving (" + std::to_wstring(elapsed) +
                    L"s) - the recording so far is safe",
                    L"Sigue guardando (" + std::to_wstring(elapsed) +
                    L"s) - lo grabado está a salvo")));
                return;
            }

            // The encoder/muxer is stuck: hand the UI back and say where the
            // file is. The save keeps trying in the background.
            m_saveRescued = true;
            m_saving = false;
            HideBusy();
            std::wstring rescue;
            if (m_saveFragmented)
            {
                rescue = Tr(
                    L"Saving got stuck - it continues in the background. What was recorded is already playable: ",
                    L"El guardado se atascó - sigue en segundo plano. Lo grabado ya es reproducible: ");
            }
            else
            {
                // A regular MP4 without its final index is not playable yet:
                // do not promise more than the file can do.
                rescue = Tr(
                    L"Saving got stuck - it continues in the background. The file stays incomplete until it finishes: ",
                    L"El guardado se atascó - sigue en segundo plano. El archivo queda incompleto hasta que termine: ");
            }
            SetStatus(rescue + m_savePath);
            m_statusText.Foreground(Brush(250, 204, 21));
            Log(L"WATCHDOG: finalize stuck for " + std::to_wstring(elapsed) +
                L"s; the UI was released and the save continues in the background");
        });

        m_countdownTimer = DispatcherTimer();
        m_countdownTimer.Interval(std::chrono::milliseconds(1000));
        m_countdownTimer.Tick([this](auto const&, auto const&) { OnCountdownTick(); });

        ScheduleUpdateChecks();

        // Give the window time to show, then retry due recovery tasks and
        // reconcile the local ledger with the admin panel.
        m_uploadStartupTimer = DispatcherTimer();
        m_uploadStartupTimer.Interval(std::chrono::seconds(5));
        m_uploadStartupTimer.Tick([this](auto const&, auto const&)
        {
            if (m_uploadStartupTimer)
                m_uploadStartupTimer.Stop();
            SyncUploadHistory();
        });
        m_uploadStartupTimer.Start();

        m_uploadRetryTimer = DispatcherTimer();
        m_uploadRetryTimer.Interval(std::chrono::minutes(2));
        m_uploadRetryTimer.Tick([this](auto const&, auto const&)
        {
            QueueDueUploads();
        });
        m_uploadRetryTimer.Start();

        m_window.AppWindow().Closing([this](auto const&,
            winrt::Microsoft::UI::Windowing::AppWindowClosingEventArgs const& args)
        {
            if (m_forceQuit || !m_trayIcon)
                return;
            args.Cancel(true);
            m_window.DispatcherQueue().TryEnqueue([this] { HideToTray(); });
        });

        m_window.Closed([this](auto const&, auto const&)
        {
            m_shuttingDown = true;
            if (m_trayIcon)
            {
                m_trayIcon->Destroy();
                m_trayIcon.reset();
            }
            StopRecording(false);
            StopWebcam();
            StopPreview();
            if (m_controller)
                m_controller->Stop();
        });

        m_window.Activated([this](auto const&, WindowActivatedEventArgs const& args)
        {
            m_isActive = args.WindowActivationState() != WindowActivationState::Deactivated;
            if (!m_isActive)
            {
                if (!m_recording)
                {
                    StopPreview();
                    TrimMemory();
                }
            }
            else if (!m_recording)
            {
                StartPreview();
            }
        });

        m_window.VisibilityChanged([this](auto const&, WindowVisibilityChangedEventArgs const& args)
        {
            if (!args.Visible())
            {
                if (!m_recording)
                {
                    StopPreview();
                    TrimMemory();
                }
            }
            else if (m_isActive && !m_recording)
            {
                StartPreview();
            }
        });
    }

    MainWindow::~MainWindow()
    {
        m_shuttingDown = true;
        if (m_trayIcon)
        {
            m_trayIcon->Destroy();
            m_trayIcon.reset();
        }
        StopRecording(false);
        StopWebcam();
        StopPreview();
        if (m_controller)
            m_controller->Stop();
    }

    void MainWindow::Show()
    {
        m_window.Activate();

        // DWM caption colors: the AppWindowTitleBar colors are ignored on
        // Windows builds that paint the accent color on active title bars.
        if (auto hwnd = FindAppWindow())
        {
            BOOL dark = TRUE;
            DwmSetWindowAttribute(hwnd, 20, &dark, sizeof(dark));
            COLORREF caption = RGB(17, 17, 19);
            DwmSetWindowAttribute(hwnd, 35, &caption, sizeof(caption));
            COLORREF text = RGB(245, 245, 247);
            DwmSetWindowAttribute(hwnd, 36, &text, sizeof(text));
            COLORREF border = RGB(41, 41, 46);
            DwmSetWindowAttribute(hwnd, 34, &border, sizeof(border));
        }

        auto titleBar = m_window.AppWindow().TitleBar();
        if (titleBar)
        {
            auto background = winrt::Windows::UI::Color{ 255, 17, 17, 19 };
            auto foreground = winrt::Windows::UI::Color{ 255, 245, 245, 247 };
            titleBar.BackgroundColor(background);
            titleBar.ForegroundColor(foreground);
            titleBar.ButtonBackgroundColor(background);
            titleBar.ButtonForegroundColor(foreground);
            titleBar.ButtonHoverBackgroundColor(winrt::Windows::UI::Color{ 255, 40, 40, 44 });
            titleBar.ButtonHoverForegroundColor(foreground);
            titleBar.ButtonPressedBackgroundColor(winrt::Windows::UI::Color{ 255, 52, 52, 58 });
            titleBar.ButtonPressedForegroundColor(foreground);
        }

        // Fit the window to the work area and center it, so the start button is
        // never below the taskbar on short screens.
        auto display = winrt::Microsoft::UI::Windowing::DisplayArea::GetFromWindowId(
            m_window.AppWindow().Id(),
            winrt::Microsoft::UI::Windowing::DisplayAreaFallback::Primary);
        auto work = display.WorkArea();
        auto workWidth = static_cast<int>(work.Width);
        auto workHeight = static_cast<int>(work.Height);

        // The UI is one responsive column: the window opens at a comfortable
        // reading width and the content scrolls when the screen is short.
        // There is no fixed design size or Viewbox scaling, so resizing the
        // window reflows the layout instead of shrinking the whole menu.
        // GetDpiForWindow is available before the XAML island loads, unlike
        // XamlRoot.RasterizationScale().
        double raster = 1.0;
        if (auto hwnd = FindAppWindow())
        {
            auto dpi = GetDpiForWindow(hwnd);
            if (dpi > 0)
                raster = static_cast<double>(dpi) / 96.0;
        }
        if (!(raster > 0.0))
            raster = 1.0;

        double const titleBarDip = 40.0;
        double const workDipWidth = workWidth / raster;
        double const workDipHeight = workHeight / raster;

        double const widthDip = std::clamp(workDipWidth - 64.0, 420.0, 640.0);
        double const heightDip = std::clamp(workDipHeight - titleBarDip - 32.0,
            560.0, 900.0);

        auto width = std::min(workWidth,
            static_cast<int>(std::lround(widthDip * raster)));
        auto height = std::min(workHeight, static_cast<int>(std::lround(
            (heightDip + titleBarDip) * raster)));
        auto x = static_cast<int>(work.X) + (workWidth - width) / 2;
        auto y = static_cast<int>(work.Y) + (workHeight - height) / 2;
        m_window.AppWindow().MoveAndResize({ x, y, width, height });

        LoadMicrophones();
        LoadSources();
        if (m_settings->webcamEnabled)
            StartWebcam();

        // Diagnostic: which transcription tools this installation will use.
        {
            auto engine = FindTranscriptionEngine();
            Log(L"Transcription: ffmpeg=" + engine.ffmpeg +
                L" hex=" + engine.hex);
        }

        if (!m_trayIcon)
        {
            m_trayIcon = std::make_unique<TrayIcon>();
            if (!m_trayIcon->Create(GetModuleHandleW(nullptr),
                    FindAsset(L"recrec.ico"),
                    L"RECREC - running in the notification area",
                    [this] { ShowFromTray(); },
                    [this] { QuitFromTray(); }))
            {
                Log(L"Tray icon could not be created");
                m_trayIcon.reset();
            }
        }
    }

    void MainWindow::HideToTray()
    {
        if (m_shuttingDown || m_forceQuit)
            return;
        try
        {
            m_window.AppWindow().Hide();
        }
        catch (...)
        {
            if (auto hwnd = FindAppWindow())
                ShowWindow(hwnd, SW_HIDE);
        }
        if (!m_recording)
        {
            StopPreview();
            TrimMemory();
        }
        if (m_trayIcon && !m_trayHintShown)
        {
            m_trayHintShown = true;
            m_trayIcon->ShowBalloon(L"RECREC",
                Tr(L"RECREC is still running. Use the notification-area icon to open it or quit.",
                    L"RECREC sigue en segundo plano. Usa el icono de la bandeja para abrirlo o salir."));
        }
        Log(L"Window hidden to the notification area");
    }

    void MainWindow::ShowFromTray()
    {
        if (m_shuttingDown)
            return;
        try
        {
            m_window.AppWindow().Show();
        }
        catch (...)
        {
            if (auto hwnd = FindAppWindow())
                ShowWindow(hwnd, SW_SHOW);
        }
        m_window.Activate();
        if (auto hwnd = FindAppWindow())
            SetForegroundWindow(hwnd);
        if (!m_recording)
            StartPreview();
        Log(L"Window restored from the notification area");
    }

    void MainWindow::QuitFromTray()
    {
        if (m_shuttingDown)
            return;
        if (m_recording)
        {
            auto message = Tr(
                L"A recording is in progress. Stop it and quit RECREC?",
                L"Hay una grabación en curso. ¿Detenerla y salir de RECREC?");
            auto choice = MessageBoxW(FindAppWindow(), message.c_str(),
                L"RECREC", MB_YESNO | MB_ICONQUESTION | MB_TOPMOST);
            if (choice != IDYES)
                return;
        }
        m_forceQuit = true;
        if (m_trayIcon)
        {
            m_trayIcon->Destroy();
            m_trayIcon.reset();
        }
        m_window.Close();
    }

    void MainWindow::BuildUi()
    {
        auto root = Grid();
        root.RequestedTheme(ElementTheme::Dark);
        root.Background(Brush(17, 17, 19));
        root.Margin(Thickness{ 16, 16, 16, 16 });
        // One column: fixed header, scrolling content, fixed footer.
        root.RowDefinitions().Append(Row(GridLength{ 1, GridUnitType::Auto }));
        root.RowDefinitions().Append(Row(GridLength{ 1, GridUnitType::Star }));
        root.RowDefinitions().Append(Row(GridLength{ 1, GridUnitType::Auto }));

        // ---------------------------------------------------------------- header
        auto header = Grid();
        header.Margin(Thickness{ 2, 0, 0, 6 });
        header.ColumnDefinitions().Append(Col(GridLength{ 1, GridUnitType::Auto }));
        header.ColumnDefinitions().Append(Col(GridLength{ 1, GridUnitType::Star }));
        header.ColumnDefinitions().Append(Col(GridLength{ 1, GridUnitType::Auto }));
        header.RowDefinitions().Append(Row(GridLength{ 1, GridUnitType::Auto }));
        header.RowDefinitions().Append(Row(GridLength{ 1, GridUnitType::Auto }));

        auto brand = StackPanel();
        brand.Orientation(Orientation::Horizontal);
        brand.Spacing(10);

        auto logoPath = FindAsset(L"recrec.png");
        if (logoPath.empty())
            logoPath = FindAsset(L"logo.png");
        auto logo = Image();
        logo.Width(34);
        logo.Height(34);
        logo.Stretch(Stretch::Uniform);
        if (!logoPath.empty())
        {
            auto uriText = L"file:///" + logoPath;
            std::replace(uriText.begin(), uriText.end(), L'\\', L'/');
            winrt::Microsoft::UI::Xaml::Media::Imaging::BitmapImage bitmap;
            bitmap.UriSource(winrt::Windows::Foundation::Uri(uriText));
            logo.Source(bitmap);
        }
        else
        {
            logo.Visibility(Visibility::Collapsed);
        }
        brand.Children().Append(logo);

        auto appTitle = Label(L"recrec", 22, Brush(245, 245, 247));
        appTitle.FontWeight(winrt::Windows::UI::Text::FontWeights::SemiBold());
        appTitle.VerticalAlignment(VerticalAlignment::Center);
        brand.Children().Append(appTitle);
        header.Children().Append(brand);

        auto infoButton = Button();
        infoButton.Width(34);
        infoButton.Height(34);
        infoButton.Padding(Thickness{ 0, 0, 0, 0 });
        infoButton.CornerRadius(CornerRadius{ 8, 8, 8, 8 });
        infoButton.Background(Brush(40, 40, 44));
        infoButton.Foreground(Brush(245, 245, 247));
        infoButton.BorderThickness(Thickness{ 0, 0, 0, 0 });
        {
            auto icon = FontIcon();
            icon.Glyph(L"\uE946");
            icon.FontFamily(FontFamily(L"Segoe MDL2 Assets"));
            icon.FontSize(16);
            infoButton.Content(icon);
        }
        ToolTipService::SetToolTip(infoButton, box_value(winrt::hstring(
            Tr(L"Info", L"Informaci\u00f3n"))));
        infoButton.Click([this](auto const&, RoutedEventArgs const&) { ShowInfo(); });
        auto refreshButton = Button();
        refreshButton.Width(34);
        refreshButton.Height(34);
        refreshButton.Padding(Thickness{ 0, 0, 0, 0 });
        refreshButton.CornerRadius(CornerRadius{ 8, 8, 8, 8 });
        refreshButton.Background(Brush(40, 40, 44));
        refreshButton.Foreground(Brush(245, 245, 247));
        refreshButton.BorderThickness(Thickness{ 0, 0, 0, 0 });
        {
            auto icon = FontIcon();
            icon.Glyph(L"\uE72C");
            icon.FontFamily(FontFamily(L"Segoe MDL2 Assets"));
            icon.FontSize(16);
            refreshButton.Content(icon);
        }
        ToolTipService::SetToolTip(refreshButton, box_value(winrt::hstring(
            Tr(L"Refresh sources", L"Actualizar fuentes"))));
        refreshButton.Click([this](auto const&, RoutedEventArgs const&) { ChooseSource(); });

        m_updateButton = Button();
        m_updateButton.Width(34);
        m_updateButton.Height(34);
        m_updateButton.Padding(Thickness{ 0, 0, 0, 0 });
        m_updateButton.CornerRadius(CornerRadius{ 8, 8, 8, 8 });
        m_updateButton.Background(Brush(40, 40, 44));
        m_updateButton.Foreground(Brush(245, 245, 247));
        m_updateButton.BorderThickness(Thickness{ 0, 0, 0, 0 });
        {
            auto icon = FontIcon();
            icon.Glyph(L"\uE777");
            icon.FontFamily(FontFamily(L"Segoe MDL2 Assets"));
            icon.FontSize(16);
            m_updateButton.Content(icon);
        }
        ToolTipService::SetToolTip(m_updateButton, box_value(winrt::hstring(
            Tr(L"Check for updates", L"Buscar actualizaciones") + L" (" +
                Updater::CurrentVersion() + L")")));
        m_updateButton.Click([this](auto const&, RoutedEventArgs const&) { CheckForUpdates(); });

        auto headerButtons = StackPanel();
        headerButtons.Orientation(Orientation::Horizontal);
        headerButtons.Spacing(6);
        headerButtons.Children().Append(refreshButton);
        headerButtons.Children().Append(m_updateButton);
        headerButtons.Children().Append(infoButton);
        Grid::SetColumn(headerButtons, 2);
        header.Children().Append(headerButtons);
        root.Children().Append(header);

        // --------------------------------------------------------------- sources
        auto sourcesSection = MakeSection(Tr(L"SOURCES", L"FUENTES"), false);

        m_kindBox = ComboBox();
        m_kindBox.Visibility(Visibility::Collapsed);
        m_kindBox.Margin(Thickness{ 0, 8, 0, 0 });
        m_kindBox.Items().Append(box_value(winrt::hstring(Tr(L"Displays", L"Pantallas"))));
        m_kindBox.Items().Append(box_value(winrt::hstring(Tr(L"Applications & windows", L"Aplicaciones y ventanas"))));
        m_kindBox.Items().Append(box_value(winrt::hstring(Tr(L"Browser tabs", L"Pesta\u00f1as del navegador"))));
        m_kindBox.Items().Append(box_value(winrt::hstring(Tr(L"Screen region", L"Región de pantalla"))));
        // Always start on the full screen: that is the 1:1 recording of the
        // display (1920 x 1080 here). Picking a window/tab is an explicit
        // action through "Choose source...".
        m_kindBox.SelectedIndex(0);
        m_kindBox.SelectionChanged([this](auto const&, auto const&)
        {
            m_settings->lastSourceKind = m_kindBox.SelectedIndex();
            m_settings->Save();
            LoadSources();
        });

        m_sourceList = ListView();
        m_sourceList.Height(34);
        m_sourceList.Margin(Thickness{ 0, 8, 0, 0 });
        {
            auto resources = m_sourceList.Resources();
            resources.Insert(box_value(L"ListViewItemBackgroundSelected"),
                Brush(61, 220, 90));
            resources.Insert(box_value(L"ListViewItemBackgroundSelectedPointerOver"),
                Brush(84, 232, 112));
            resources.Insert(box_value(L"ListViewItemBackgroundSelectedPressed"),
                Brush(44, 196, 74));
            resources.Insert(box_value(L"ListViewItemForegroundSelected"),
                Brush(12, 12, 14));
            resources.Insert(box_value(L"ListViewItemSelectionIndicatorBrush"),
                Brush(61, 220, 90));
        }
        m_sourceList.SelectionChanged([this](auto const&, SelectionChangedEventArgs const&)
        {
            m_selected = m_sourceList.SelectedIndex();
            RefreshResolutionOptions();
            UpdatePreviewHeight();
            if (m_recording)
                return;

            if (m_selected >= 0 && m_selected < static_cast<int>(m_sources.size()))
                StartPreview();
            else
                StopPreview();
        });

        // A Grid (not a horizontal StackPanel) so the button stretches to the
        // full width of the sources card.
        auto sourceButtons = Grid();
        sourceButtons.Margin(Thickness{ 0, 2, 0, 0 });

        m_regionButton = Button();
        m_regionButton.Content(box_value(winrt::hstring(
            Tr(L"Select region", L"Seleccionar región"))));
        m_regionButton.Visibility(Visibility::Collapsed);
        m_regionButton.Click([this](auto const&, RoutedEventArgs const&) { SelectRegion(); });
        m_regionButton.Visibility(Visibility::Collapsed);

        m_sourceLabel = Label(Tr(L"No source selected", L"Ninguna fuente seleccionada"),
            13, Brush(245, 245, 247));
        m_sourceLabel.Visibility(Visibility::Collapsed);

        auto chooseButton = Button();
        chooseButton.HorizontalAlignment(HorizontalAlignment::Stretch);
        chooseButton.Height(38);
        chooseButton.CornerRadius(CornerRadius{ 10, 10, 10, 10 });
        chooseButton.Background(Brush(42, 42, 46));
        chooseButton.Foreground(Brush(245, 245, 247));
        chooseButton.BorderThickness(Thickness{ 0, 0, 0, 0 });
        chooseButton.Content(box_value(winrt::hstring(
            Tr(L"Choose source...", L"Elegir fuente..."))));
        chooseButton.Click([this](auto const&, RoutedEventArgs const&)
        {
            if (m_recording)
                return;
            SourceInfo source;
            bool region = false;
            if (!SourcePicker::Pick(GetActiveWindow(), source, region))
                return;
            if (region)
            {
                SelectRegion();
                return;
            }
            m_sources.clear();
            m_sources.push_back(source);
            m_selected = 0;
            RefreshResolutionOptions();
            UpdateSourceLabel();
            // The picker hid the main window while capturing thumbnails; bring
            // it back to the front instead of leaving it behind other windows.
            m_window.Activate();
            if (!m_recording)
                StartPreview();
        });
        m_chooseSourceButton = chooseButton;
        sourceButtons.Children().Append(chooseButton);

        sourcesSection.Content.Children().Append(sourceButtons);

        auto sourcesCard = Card(sourcesSection.Box);

        // ------------------------------------------------------ the only column
        // Cards are built in code order but shown in reading order, so three
        // slots collect them and the single visible column is assembled at the
        // end of BuildUi: sources + preview + record button, then settings and
        // audio, then save and transcription.
        auto topSlot = StackPanel();
        topSlot.Spacing(12);
        topSlot.Children().Append(sourcesCard);


        auto settingsSlot = StackPanel();
        settingsSlot.Spacing(12);

        auto bottomSlot = StackPanel();
        bottomSlot.Spacing(12);

        // One scrollable column that stretches with the window, capped at a
        // readable measure on very wide screens. The host (not the stack) is
        // what gets centered, so the cards always fill the reader's column.
        auto column = StackPanel();
        column.Spacing(12);
        column.HorizontalAlignment(HorizontalAlignment::Stretch);

        auto scroll = ScrollViewer();
        scroll.VerticalScrollBarVisibility(ScrollBarVisibility::Auto);
        scroll.HorizontalScrollBarVisibility(ScrollBarVisibility::Disabled);
        scroll.HorizontalScrollMode(ScrollMode::Disabled);
        scroll.VerticalScrollMode(ScrollMode::Enabled);
        scroll.ZoomMode(ZoomMode::Disabled);
        scroll.HorizontalContentAlignment(HorizontalAlignment::Stretch);
        scroll.VerticalContentAlignment(VerticalAlignment::Top);
        scroll.Content(column);

        // Capped and centered on wide windows, full width on narrow ones.
        scroll.MaxWidth(720);
        scroll.HorizontalAlignment(HorizontalAlignment::Stretch);
        Grid::SetRow(scroll, 1);
        root.Children().Append(scroll);

        auto previewGrid = Grid();
        m_previewPanel = SwapChainPanel();
        m_previewPanel.HorizontalAlignment(HorizontalAlignment::Stretch);
        m_previewPanel.VerticalAlignment(VerticalAlignment::Stretch);
        m_previewPanel.Loaded([this](auto const&, RoutedEventArgs const&)
        {
            if (!m_preview)
                return;
            m_preview->Attach(m_previewPanel);
            m_preview->Resize(m_previewPanel.ActualWidth(), m_previewPanel.ActualHeight());
        });
        m_previewPanel.SizeChanged([this](auto const&, SizeChangedEventArgs const& args)
        {
            if (m_preview)
                m_preview->Resize(args.NewSize().Width, args.NewSize().Height);
            UpdatePreviewHeight();
        });
        previewGrid.Children().Append(m_previewPanel);

        m_previewMessage = Label(Tr(L"Select a source", L"Selecciona una fuente"), 13, Brush(152, 152, 160));
        m_previewMessage.HorizontalAlignment(HorizontalAlignment::Center);
        m_previewMessage.VerticalAlignment(VerticalAlignment::Center);
        previewGrid.Children().Append(m_previewMessage);

        m_countdownText = Label(L"", 64, Brush(61, 220, 90));
        m_countdownText.FontWeight(winrt::Windows::UI::Text::FontWeights::Bold());
        m_countdownText.HorizontalAlignment(HorizontalAlignment::Center);
        m_countdownText.VerticalAlignment(VerticalAlignment::Center);
        m_countdownText.Visibility(Visibility::Collapsed);
        m_countdownText.IsHitTestVisible(false);
        previewGrid.Children().Append(m_countdownText);

        m_busyOverlay = Grid();
        m_busyOverlay.Background(Brush(17, 17, 19, 235));
        m_busyOverlay.Visibility(Visibility::Collapsed);
        auto busyStack = StackPanel();
        busyStack.HorizontalAlignment(HorizontalAlignment::Center);
        busyStack.VerticalAlignment(VerticalAlignment::Center);
        busyStack.Spacing(8);
        m_busyIcon = Label(L"\u23F3", 26, Brush(61, 220, 90));
        m_busyIcon.HorizontalAlignment(HorizontalAlignment::Center);
        busyStack.Children().Append(m_busyIcon);
        m_busyText = Label(L"", 12.5, Brush(245, 245, 247));
        m_busyText.HorizontalAlignment(HorizontalAlignment::Center);
        busyStack.Children().Append(m_busyText);
        m_busyOverlay.Children().Append(busyStack);
        previewGrid.Children().Append(m_busyOverlay);

        m_previewCollapsed = false;
        auto previewSection = MakeSection(Tr(L"PREVIEW", L"VISTA PREVIA"),
            m_previewCollapsed,
            [this](bool collapsed)
            {
                m_previewCollapsed = collapsed;
                UpdatePreviewHeight();
            });
        previewSection.Content.Children().Append(previewGrid);
        m_previewCard = Card(previewSection.Box);
        // 5 px on each side: total width = preview width + 10 px.
        m_previewCard.Padding(Thickness{ 5, 10, 5, 10 });
        topSlot.Children().Append(m_previewCard);

        // ------------------------------------------------------- inline settings
        auto settingsPanel = StackPanel();
        settingsPanel.Spacing(13);

        // PROFILE -----------------------------------------------------------
        auto profileSection = MakeSection(Tr(L"LANGUAGE", L"IDIOMA"), true);
        m_profileBox = ComboBox();
        m_profileBox.HorizontalAlignment(HorizontalAlignment::Stretch);
        m_profileBox.Items().Append(box_value(winrt::hstring(
            Tr(L"Recommended (this PC)", L"Recomendado (para este PC)"))));
        m_profileBox.Items().Append(box_value(winrt::hstring(
            Tr(L"Maximum performance", L"Máximo rendimiento"))));
        m_profileBox.Items().Append(box_value(winrt::hstring(
            Tr(L"Maximum quality", L"Máxima calidad"))));
        m_profileBox.Items().Append(box_value(winrt::hstring(
            Tr(L"Custom", L"Personalizado"))));
        m_profileBox.SelectedIndex(DeriveProfile());
        m_profileBox.SelectionChanged([this](auto const&, SelectionChangedEventArgs const&)
        {
            if (m_suppressSettings)
                return;
            ApplyProfile(m_profileBox.SelectedIndex());
        });
        m_profileBox.Visibility(Visibility::Collapsed);

        auto languageStack = StackPanel();
        languageStack.Spacing(3);
        m_languageBox = ComboBox();
        m_languageBox.HorizontalAlignment(HorizontalAlignment::Stretch);
        m_languageBox.Items().Append(box_value(L"English"));
        m_languageBox.Items().Append(box_value(L"Espa\u00f1ol"));
        m_languageBox.SelectedIndex(m_settings->language == L"es" ? 1 : 0);
        m_languageBox.SelectionChanged([this](auto const&, SelectionChangedEventArgs const&)
        {
            if (m_suppressSettings)
                return;
            auto language = m_languageBox.SelectedIndex() == 1 ? L"es" : L"en";
            if (m_settings->language == language)
                return;
            m_settings->language = language;
            m_settings->Save();
            SetStatus(Tr(L"Restart to apply language", L"Reinicia para aplicar el idioma"));
        });
        languageStack.Children().Append(m_languageBox);
        profileSection.Content.Children().Append(languageStack);
        settingsPanel.Children().Append(profileSection.Box);

        // VIDEO -------------------------------------------------------------
        auto videoSection = MakeSection(Tr(L"VIDEO", L"VÍDEO"), true);
        auto videoRow = Grid();
        videoRow.ColumnDefinitions().Append(Col(GridLength{ 1, GridUnitType::Star }));
        videoRow.ColumnDefinitions().Append(Col(GridLength{ 8, GridUnitType::Pixel }));
        videoRow.ColumnDefinitions().Append(Col(GridLength{ 1, GridUnitType::Star }));

        auto resolutionStack = StackPanel();
        resolutionStack.Spacing(3);
        resolutionStack.Children().Append(Label(
            Tr(L"Resolution", L"Resolución"), 12, Brush(152, 152, 160)));
        m_resolutionBox = ComboBox();
        m_resolutionBox.HorizontalAlignment(HorizontalAlignment::Stretch);
        m_resolutionBox.SelectionChanged([this](auto const&, SelectionChangedEventArgs const&)
        {
            if (m_suppressSettings)
                return;
            auto index = m_resolutionBox.SelectedIndex();
            if (index >= 0 && index < static_cast<int>(m_resolutionHeights.size()))
            {
                m_settings->outputHeight = m_resolutionHeights[index];
                m_settings->Save();
                MarkCustomProfile();
                SetStatus(Tr(L"Settings saved", L"Ajustes guardados"));
            }
        });
        resolutionStack.Children().Append(m_resolutionBox);
        videoRow.Children().Append(resolutionStack);

        auto fpsStack = StackPanel();
        fpsStack.Spacing(3);
        Grid::SetColumn(fpsStack, 2);
        fpsStack.Children().Append(Label(Tr(L"FPS", L"FPS"), 12, Brush(152, 152, 160)));
        m_fpsBox = ComboBox();
        m_fpsBox.HorizontalAlignment(HorizontalAlignment::Stretch);
        int const fpsValues[] = { 5, 10, 15, 30, 60 };
        for (int fps : fpsValues)
            m_fpsBox.Items().Append(box_value(winrt::hstring(
                std::to_wstring(fps) + L" fps")));
        int fpsSelected = 0;
        for (int i = 0; i < static_cast<int>(std::size(fpsValues)); ++i)
        {
            if (fpsValues[i] == m_settings->fps)
            {
                fpsSelected = i;
                break;
            }
        }
        m_fpsBox.SelectedIndex(fpsSelected);
        m_fpsBox.SelectionChanged([this](auto const&, SelectionChangedEventArgs const&)
        {
            if (m_suppressSettings)
                return;
            static int const values[] = { 5, 10, 15, 30, 60 };
            auto index = m_fpsBox.SelectedIndex();
            if (index >= 0 && index < static_cast<int>(std::size(values)))
            {
                m_settings->fps = values[index];
                m_settings->Save();
                MarkCustomProfile();
                SetStatus(Tr(L"Settings saved", L"Ajustes guardados"));
            }
        });
        fpsStack.Children().Append(m_fpsBox);
        videoRow.Children().Append(fpsStack);
        videoSection.Content.Children().Append(videoRow);

        auto qualityRow = Grid();
        qualityRow.ColumnDefinitions().Append(Col(GridLength{ 1, GridUnitType::Star }));
        qualityRow.ColumnDefinitions().Append(Col(GridLength{ 8, GridUnitType::Pixel }));
        qualityRow.ColumnDefinitions().Append(Col(GridLength{ 1, GridUnitType::Star }));

        auto qualityStack = StackPanel();
        qualityStack.Spacing(3);
        Grid::SetColumn(qualityStack, 0);
        qualityStack.Children().Append(Label(
            Tr(L"Quality", L"Calidad"), 12, Brush(152, 152, 160)));
        m_qualityBox = ComboBox();
        m_qualityBox.HorizontalAlignment(HorizontalAlignment::Stretch);
        m_qualityBox.Items().Append(box_value(L"Ligera - 1,5 Mbps"));
        m_qualityBox.Items().Append(box_value(L"Normal - 3 Mbps"));
        m_qualityBox.Items().Append(box_value(L"Alta - 6 Mbps"));
        m_qualityBox.Items().Append(box_value(L"M\u00e1xima - 12 Mbps"));
        static int const qualityBitrates[] = { 1'500'000, 3'000'000, 6'000'000, 12'000'000 };
        int qualitySelected = 2;
        int bestDistance = std::abs(m_settings->bitrate - qualityBitrates[2]);
        for (int i = 0; i < static_cast<int>(std::size(qualityBitrates)); ++i)
        {
            auto distance = std::abs(m_settings->bitrate - qualityBitrates[i]);
            if (distance < bestDistance)
            {
                bestDistance = distance;
                qualitySelected = i;
            }
        }
        m_qualityBox.SelectedIndex(qualitySelected);
        m_qualityBox.SelectionChanged([this](auto const&, SelectionChangedEventArgs const&)
        {
            if (m_suppressSettings)
                return;
            auto index = m_qualityBox.SelectedIndex();
            if (index >= 0 && index < static_cast<int>(std::size(qualityBitrates)))
            {
                m_settings->bitrate = qualityBitrates[index];
                m_settings->Save();
                MarkCustomProfile();
                UpdateSizeHint();
                SetStatus(Tr(L"Settings saved", L"Ajustes guardados"));
            }
        });
        qualityStack.Children().Append(m_qualityBox);
        qualityRow.Children().Append(qualityStack);

        auto codecStack = StackPanel();
        codecStack.Spacing(3);
        Grid::SetColumn(codecStack, 2);
        codecStack.Children().Append(Label(
            Tr(L"Format", L"Formato"), 12, Brush(152, 152, 160)));
        m_codecBox = ComboBox();
        m_codecBox.HorizontalAlignment(HorizontalAlignment::Stretch);
        m_codecBox.Items().Append(box_value(winrt::hstring(
            Tr(L"H.264 (compatible)", L"H.264 (compatible)"))));
        m_codecBox.Items().Append(box_value(winrt::hstring(
            Tr(L"HEVC (smaller)", L"HEVC (m\u00e1s ligero)"))));
        m_codecBox.SelectedIndex(m_settings->codec == L"hevc" ? 1 : 0);
        m_codecBox.SelectionChanged([this](auto const&, SelectionChangedEventArgs const&)
        {
            if (m_suppressSettings)
                return;
            m_settings->codec = m_codecBox.SelectedIndex() == 1 ? L"hevc" : L"h264";
            m_settings->Save();
            UpdateSizeHint();
            SetStatus(Tr(L"Settings saved", L"Ajustes guardados"));
        });
        ToolTipService::SetToolTip(m_codecBox, box_value(winrt::hstring(Tr(
            L"HEVC files are ~40% smaller. They need Windows 11 or the HEVC Video Extension on Windows 10.",
            L"HEVC ocupa ~40% menos. Necesita Windows 11 o la extensión HEVC en Windows 10."))));
        codecStack.Children().Append(m_codecBox);
        qualityRow.Children().Append(codecStack);
        videoSection.Content.Children().Append(qualityRow);

        m_sizeHint = TextBlock();
        m_sizeHint.FontSize(12);
        m_sizeHint.Opacity(0.8);
        m_sizeHint.Margin(Thickness{ 0, 2, 0, 0 });
        videoSection.Content.Children().Append(m_sizeHint);
        UpdateSizeHint();
        settingsPanel.Children().Append(videoSection.Box);

        // RECORDING ---------------------------------------------------------
        auto recordingSection = MakeSection(Tr(L"RECORDING", L"GRABACIÓN"), true);
        auto recordingRow = Grid();
        recordingRow.ColumnDefinitions().Append(Col(GridLength{ 1, GridUnitType::Star }));
        recordingRow.ColumnDefinitions().Append(Col(GridLength{ 8, GridUnitType::Pixel }));
        recordingRow.ColumnDefinitions().Append(Col(GridLength{ 1, GridUnitType::Star }));

        auto countdownStack = StackPanel();
        countdownStack.Spacing(3);
        countdownStack.Children().Append(Label(
            Tr(L"Countdown", L"Cuenta atrás"), 12, Brush(152, 152, 160)));
        auto countdownLine = StackPanel();
        countdownLine.Orientation(Orientation::Horizontal);
        countdownLine.Spacing(6);
        m_countdownBox = ComboBox();
        m_countdownBox.Width(150);
        m_countdownBox.Items().Append(box_value(winrt::hstring(
            Tr(L"No countdown", L"Sin cuenta"))));
        m_countdownBox.Items().Append(box_value(L"3 s"));
        m_countdownBox.Items().Append(box_value(L"5 s"));
        m_countdownBox.Items().Append(box_value(L"10 s"));
        m_countdownBox.Items().Append(box_value(winrt::hstring(
            Tr(L"Custom", L"Personalizada"))));
        int countdownSelected = 0;
        if (m_settings->countdownSeconds == 3)
            countdownSelected = 1;
        else if (m_settings->countdownSeconds == 5)
            countdownSelected = 2;
        else if (m_settings->countdownSeconds == 10)
            countdownSelected = 3;
        else if (m_settings->countdownSeconds > 0)
            countdownSelected = 4;
        m_countdownBox.SelectedIndex(countdownSelected);

        m_countdownCustom = Slider();
        m_countdownCustom.Width(90);
        m_countdownCustom.Minimum(1);
        m_countdownCustom.Maximum(60);
        m_countdownCustom.StepFrequency(1);
        m_countdownCustom.Value(
            m_settings->countdownSeconds > 0 ? m_settings->countdownSeconds : 5);
        m_countdownCustom.Visibility(
            countdownSelected == 4 ? Visibility::Visible : Visibility::Collapsed);

        m_countdownValue = Label(
            std::to_wstring(m_settings->countdownSeconds > 0
                ? m_settings->countdownSeconds : 5) + L" s",
            10.5, Brush(152, 152, 160));
        m_countdownValue.Visibility(
            countdownSelected == 4 ? Visibility::Visible : Visibility::Collapsed);

        m_countdownBox.SelectionChanged([this](auto const&, SelectionChangedEventArgs const&)
        {
            if (m_suppressSettings)
                return;
            static int const values[] = { 0, 3, 5, 10 };
            auto index = m_countdownBox.SelectedIndex();
            if (index == 4)
            {
                m_countdownCustom.Visibility(Visibility::Visible);
                m_countdownValue.Visibility(Visibility::Visible);
                m_settings->countdownSeconds =
                    static_cast<int>(m_countdownCustom.Value());
                m_countdownValue.Text(winrt::hstring(std::to_wstring(
                    m_settings->countdownSeconds) + L" s"));
            }
            else if (index >= 0 && index < 4)
            {
                m_countdownCustom.Visibility(Visibility::Collapsed);
                m_countdownValue.Visibility(Visibility::Collapsed);
                m_settings->countdownSeconds = values[index];
            }
            m_settings->Save();
        });

        m_countdownCustom.ValueChanged([this](auto const&, auto const& args)
        {
            if (m_suppressSettings || m_countdownBox.SelectedIndex() != 4)
                return;
            m_settings->countdownSeconds = static_cast<int>(args.NewValue());
            m_countdownValue.Text(winrt::hstring(std::to_wstring(
                m_settings->countdownSeconds) + L" s"));
            m_settings->Save();
        });

        countdownLine.Children().Append(m_countdownBox);
        countdownLine.Children().Append(m_countdownCustom);
        countdownLine.Children().Append(m_countdownValue);
        countdownStack.Children().Append(countdownLine);
        recordingRow.Children().Append(countdownStack);

        recordingSection.Content.Children().Append(recordingRow);

        m_showHudBox = MakeSwitch(m_settings->showHud);
        m_showHudBox.Click([this](auto const&, RoutedEventArgs const&)
        {
            auto checked = m_showHudBox.IsChecked();
            m_settings->showHud = checked ? checked.Value() : true;
            m_settings->Save();
            if (m_recording)
            {
                if (m_settings->showHud)
                    ShowHud();
                else
                    HideHud();
            }
        });

        m_askNameBox = MakeSwitch(m_settings->askFileName);
        m_askNameBox.Click([this](auto const&, RoutedEventArgs const&)
        {
            auto checked = m_askNameBox.IsChecked();
            m_settings->askFileName = checked ? checked.Value() : false;
            m_settings->Save();
        });

        m_webcamBox = MakeSwitch(m_settings->webcamEnabled);
        m_webcamBox.Click([this](auto const&, RoutedEventArgs const&)
        {
            auto checked = m_webcamBox.IsChecked();
            m_settings->webcamEnabled = checked ? checked.Value() : false;
            m_settings->Save();
            if (m_settings->webcamEnabled)
                StartWebcam();
            else
                StopWebcam();
        });

        m_recordHudBox = MakeSwitch(m_settings->recordHud);
        m_recordHudBox.Click([this](auto const&, RoutedEventArgs const&)
        {
            auto checked = m_recordHudBox.IsChecked();
            m_settings->recordHud = checked ? checked.Value() : false;
            m_settings->Save();
        });

        auto switchList = Grid();
        switchList.Margin(Thickness{ 0, 4, 0, 0 });
        switchList.ColumnDefinitions().Append(Col(GridLength{ 1, GridUnitType::Star }));
        switchList.ColumnDefinitions().Append(Col(GridLength{ 16, GridUnitType::Pixel }));
        switchList.ColumnDefinitions().Append(Col(GridLength{ 1, GridUnitType::Star }));
        switchList.RowDefinitions().Append(Row(GridLength{ 1, GridUnitType::Auto }));
        switchList.RowDefinitions().Append(Row(GridLength{ 1, GridUnitType::Auto }));

        auto hudLine = SwitchLine(m_showHudBox,
            Tr(L"Floating HUD", L"HUD flotante"));
        switchList.Children().Append(hudLine);
        auto recordHudLine = SwitchLine(m_recordHudBox,
            Tr(L"Record HUD", L"Grabar HUD"));
        Grid::SetColumn(recordHudLine, 2);
        switchList.Children().Append(recordHudLine);
        auto webcamLine = SwitchLine(m_webcamBox, Tr(L"Webcam", L"C\u00e1mara web"));
        Grid::SetRow(webcamLine, 1);
        switchList.Children().Append(webcamLine);
        auto askLine = SwitchLine(m_askNameBox,
            Tr(L"Ask for name", L"Pedir nombre"));
        Grid::SetRow(askLine, 1);
        Grid::SetColumn(askLine, 2);
        switchList.Children().Append(askLine);
        recordingSection.Content.Children().Append(switchList);
        settingsPanel.Children().Append(recordingSection.Box);

        auto settingsCard = Card(settingsPanel);
        settingsSlot.Children().Append(settingsCard);

        auto bottom = StackPanel();
        bottom.Spacing(13);
        auto bottomCard = Card(bottom);
        settingsSlot.Children().Append(bottomCard);

        auto transcribeRow = StackPanel();
        transcribeRow.Orientation(Orientation::Horizontal);
        transcribeRow.Spacing(6);
        transcribeRow.Margin(Thickness{ 0, 0, 0, 0 });

        m_transcribeButton = Button();
        m_transcribeButton.Content(box_value(winrt::hstring(
            Tr(L"Audio to text...", L"Audio a texto..."))));
        m_transcribeButton.Click([this](auto const&, RoutedEventArgs const&)
        {
            TranscribeAudioFile();
        });
        transcribeRow.Children().Append(m_transcribeButton);

        auto openTexts = Button();
        openTexts.Content(box_value(winrt::hstring(
            Tr(L"Open texts", L"Abrir textos"))));
        openTexts.Click([this](auto const&, RoutedEventArgs const&)
        {
            auto folder = m_settings->outputDir;
            std::error_code error;
            std::filesystem::create_directories(folder, error);
            ShellExecuteW(nullptr, L"open", folder.c_str(),
                nullptr, nullptr, SW_SHOWNORMAL);
        });
        transcribeRow.Children().Append(openTexts);
        auto transcribeSection = MakeSection(Tr(L"TRANSCRIPTION", L"TRANSCRIPCIÓN"), true);

        m_transcribeAfterUploadBox = MakeSwitch(
            m_settings->transcribeAfterUpload);
        m_transcribeAfterUploadBox.Click([this](auto const&,
            RoutedEventArgs const&)
        {
            auto checked = m_transcribeAfterUploadBox.IsChecked();
            m_settings->transcribeAfterUpload =
                checked ? checked.Value() : false;
            m_settings->Save();
        });
        transcribeSection.Content.Children().Append(SwitchLine(
            m_transcribeAfterUploadBox,
            Tr(L"Upload the video first, then transcribe",
                L"Subir el vídeo primero y luego transcribir")));
        auto transcribeOrderHint = Label(Tr(
            L"The video is uploaded first. Then RECREC separates the audio locally, obtains the text and uploads the transcript.",
            L"Primero se sube el vídeo. Después RECREC separa el audio en local, obtiene el texto y sube la transcripción."),
            11, Brush(120, 120, 128));
        transcribeOrderHint.TextWrapping(TextWrapping::Wrap);
        transcribeSection.Content.Children().Append(transcribeOrderHint);

        transcribeSection.Content.Children().Append(transcribeRow);

        // Hex is an external local engine: when it is not installed the
        // button stays disabled and this note explains how to get it.
        m_transcriptionReady = FindTranscriptionEngine().IsReady();
        m_transcribeButton.IsEnabled(m_transcriptionReady);
        if (!m_transcriptionReady)
        {
            ToolTipService::SetToolTip(m_transcribeButton, box_value(winrt::hstring(Tr(
                L"Install Hex to transcribe locally.",
                L"Instala Hex para transcribir localmente."))));
        }

        m_transcribeHint = TextBlock();
        m_transcribeHint.FontSize(11.5);
        m_transcribeHint.TextWrapping(TextWrapping::Wrap);
        m_transcribeHint.Margin(Thickness{ 0, 4, 0, 0 });
        m_transcribeHint.Text(winrt::hstring(Tr(
            L"Not installed: install Hex from https://anoma.ly/hex to transcribe locally.",
            L"No instalado: instala Hex desde https://anoma.ly/hex para transcribir localmente.")));
        m_transcribeHint.Visibility(m_transcriptionReady ? Visibility::Collapsed : Visibility::Visible);
        transcribeSection.Content.Children().Append(m_transcribeHint);

        auto getHex = Button();
        getHex.Content(box_value(winrt::hstring(Tr(L"Get Hex", L"Instalar Hex"))));
        getHex.Visibility(m_transcriptionReady ? Visibility::Collapsed : Visibility::Visible);
        getHex.Click([](auto const&, RoutedEventArgs const&)
        {
            ShellExecuteW(nullptr, L"open", L"https://anoma.ly/hex",
                nullptr, nullptr, SW_SHOWNORMAL);
        });
        transcribeRow.Children().Append(getHex);

        // Transcription is a follow-up action, so it goes to the bottom slot
        // with SAVE (shown after the audio controls).

        // Microphone: a check box decides whether it is recorded, and while it
        // is checked the combo shows (and picks) the device it comes from.
        auto audioSection = MakeSection(Tr(L"AUDIO", L"AUDIO"), true);
        m_microphoneBox = MakeSwitch(m_settings->microphoneEnabled);
        ToolTipService::SetToolTip(m_microphoneBox, box_value(winrt::hstring(Tr(
            L"Record the microphone. When on, the combo below picks the device.",
            L"Graba el micr\u00f3fono. Si est\u00e1 activo, el desplegable elige el dispositivo."))));
        m_microphoneBox.Click([this](auto const&, RoutedEventArgs const&)
        {
            auto checked = m_microphoneBox.IsChecked();
            m_settings->microphoneEnabled = checked ? checked.Value() : false;
            m_settings->Save();
            if (m_micBox)
                m_micBox.Visibility(m_settings->microphoneEnabled
                    ? Visibility::Visible : Visibility::Collapsed);
        });
        audioSection.Content.Children().Append(SwitchLine(m_microphoneBox,
            Tr(L"Microphone", L"Micr\u00f3fono")));

        m_micBox = ComboBox();
        m_micBox.HorizontalAlignment(HorizontalAlignment::Stretch);
        m_micBox.SelectionChanged([this](auto const&, SelectionChangedEventArgs const&)
        {
            auto index = m_micBox.SelectedIndex();
            if (index >= 0 && index < static_cast<int>(m_micIds.size()))
            {
                m_settings->audioSource = m_micIds[index];
                m_settings->Save();
            }
        });
        m_micBox.Visibility(m_settings->microphoneEnabled
            ? Visibility::Visible : Visibility::Collapsed);
        audioSection.Content.Children().Append(m_micBox);

        m_systemAudioBox = MakeSwitch(m_settings->systemAudio);
        m_systemAudioBox.Click([this](auto const&, RoutedEventArgs const&)
        {
            auto checked = m_systemAudioBox.IsChecked();
            m_settings->systemAudio = checked ? checked.Value() : false;
            m_settings->Save();
        });
        audioSection.Content.Children().Append(SwitchLine(m_systemAudioBox,
            Tr(L"Computer audio", L"Audio del ordenador")));

        // Recorded computer audio reflects the raw mix level of the default
        // output, which can be far below what is heard live (player volume,
        // loudness enhancements). The boost lets the user restore it.
        m_systemGainBox = ComboBox();
        m_systemGainBox.HorizontalAlignment(HorizontalAlignment::Stretch);
        m_systemGainBox.Items().Append(box_value(winrt::hstring(
            Tr(L"Same as live (auto)", L"Como en vivo (auto)"))));
        m_systemGainBox.Items().Append(box_value(winrt::hstring(Tr(L"+6 dB", L"+6 dB"))));
        m_systemGainBox.Items().Append(box_value(winrt::hstring(Tr(L"+12 dB", L"+12 dB"))));
        m_systemGainBox.Items().Append(box_value(winrt::hstring(Tr(L"+18 dB", L"+18 dB"))));
        m_systemGainBox.Items().Append(box_value(winrt::hstring(Tr(L"+24 dB", L"+24 dB"))));
        m_systemGainBox.Items().Append(box_value(winrt::hstring(Tr(L"+30 dB", L"+30 dB"))));
        m_systemGainBox.Items().Append(box_value(winrt::hstring(Tr(
            L"+36 dB (maximum)", L"+36 dB (m\u00e1ximo)"))));
        m_systemGainBox.SelectedIndex(m_settings->systemGainDb / 6);
        ToolTipService::SetToolTip(m_systemGainBox, box_value(winrt::hstring(Tr(
            L"Computer audio is recorded at the source's own level, even when the speakers are quiet or Windows lowers other sounds while the microphone is on. Pick a +N dB value only to make it louder still.",
            L"El audio del ordenador se graba al nivel de la fuente, aunque los altavoces est\u00e9n bajos o Windows baje el resto de sonidos mientras el micr\u00f3fono est\u00e1 activo. Elige un valor +N dB solo para que suene a\u00fan m\u00e1s alto."))));
        m_systemGainBox.SelectionChanged([this](auto const&, SelectionChangedEventArgs const&)
        {
            auto index = m_systemGainBox.SelectedIndex();
            if (index >= 0)
            {
                m_settings->systemGainDb = index * 6;
                m_settings->Save();
            }
        });
        audioSection.Content.Children().Append(m_systemGainBox);
        bottom.Children().Append(audioSection.Box);

        auto outputRow = Grid();
        outputRow.ColumnDefinitions().Append(Col(GridLength{ 1, GridUnitType::Star }));
        outputRow.ColumnDefinitions().Append(Col(GridLength{ 1, GridUnitType::Auto }));
        outputRow.ColumnDefinitions().Append(Col(GridLength{ 1, GridUnitType::Auto }));
        m_outputText = Label(L"", 12.5, Brush(245, 245, 247));
        m_outputText.TextTrimming(TextTrimming::CharacterEllipsis);
        m_outputText.VerticalAlignment(VerticalAlignment::Center);
        outputRow.Children().Append(m_outputText);

        auto change = Button();
        change.Content(box_value(winrt::hstring(Tr(L"Change...", L"Cambiar..."))));
        change.Margin(Thickness{ 8, 0, 0, 0 });
        change.Click([this](auto const&, RoutedEventArgs const&)
        {
            std::wstring chosen;
            if (!PickFolder(m_settings->outputDir, chosen))
                return;

            m_settings->outputDir = chosen;
            m_settings->Save();
            UpdateOutputLabel();
        });
        Grid::SetColumn(change, 1);
        outputRow.Children().Append(change);

        auto open = Button();
        open.Content(box_value(winrt::hstring(Tr(L"Open folder", L"Abrir carpeta"))));
        open.Margin(Thickness{ 8, 0, 0, 0 });
        open.Click([this](auto const&, RoutedEventArgs const&) { OpenOutputFolder(); });
        Grid::SetColumn(open, 2);
        outputRow.Children().Append(open);
        auto outputSection = MakeSection(Tr(L"SAVE", L"GUARDAR"), true);
        outputSection.Content.Children().Append(outputRow);

        m_checkUpdatesBox = MakeSwitch(m_settings->checkForUpdates);
        ToolTipService::SetToolTip(m_checkUpdatesBox, box_value(winrt::hstring(Tr(
            L"At startup and every 24 hours. The update dialog never installs anything without asking.",
            L"Al iniciar y cada 24 horas. El dialogo de actualizacion nunca instala nada sin preguntar."))));
        m_checkUpdatesBox.Click([this](auto const&, RoutedEventArgs const&)
        {
            auto checked = m_checkUpdatesBox.IsChecked();
            m_settings->checkForUpdates = checked ? checked.Value() : false;
            m_settings->Save();
            if (m_settings->checkForUpdates)
            {
                m_firstUpdateCheck = true;
                CheckForUpdates(false);
            }
        });
        outputSection.Content.Children().Append(SwitchLine(m_checkUpdatesBox,
            Tr(L"Check for updates automatically", L"Buscar actualizaciones automaticamente")));
        // SAVE is collected in the bottom slot, below the audio card.

        // Start/stop lives right under the preview so the main action is next
        // to the image of what will be recorded.
        auto startStack = StackPanel();
        startStack.Spacing(8);
        startStack.Margin(Thickness{ 0, 4, 0, 0 });
        topSlot.Children().Append(startStack);

        m_startButton = Button();
        m_startButton.Height(56);
        m_startButton.HorizontalAlignment(HorizontalAlignment::Stretch);
        m_startButton.Padding(Thickness{ 0, 0, 0, 0 });
        m_startButton.CornerRadius(CornerRadius{ 16, 16, 16, 16 });
        m_startButton.BorderThickness(Thickness{ 0, 0, 0, 0 });
        m_startButton.FontWeight(winrt::Windows::UI::Text::FontWeights::SemiBold());
        m_startButton.FontSize(16);

        m_startGlyphRing = Border();
        m_startGlyphRing.Width(13);
        m_startGlyphRing.Height(13);
        m_startGlyphRing.CornerRadius(CornerRadius{ 7, 7, 7, 7 });
        m_startGlyphRing.Background(Brush(255, 255, 255));
        m_startGlyphRing.VerticalAlignment(VerticalAlignment::Center);

        m_startText = Label(Tr(L"Record video", L"Grabar v\u00eddeo"), 16, Brush(255, 255, 255));
        m_startText.FontWeight(winrt::Windows::UI::Text::FontWeights::SemiBold());
        m_startText.VerticalAlignment(VerticalAlignment::Center);

        auto startContent = StackPanel();
        startContent.Orientation(Orientation::Horizontal);
        startContent.Spacing(10);
        startContent.HorizontalAlignment(HorizontalAlignment::Center);
        startContent.VerticalAlignment(VerticalAlignment::Center);
        startContent.Children().Append(m_startGlyphRing);
        startContent.Children().Append(m_startText);

        m_startButton.Content(startContent);
        m_startButton.Click([this](auto const&, RoutedEventArgs const&) { ToggleRecording(); });
        SetRecordButtonState(false, Tr(L"Record video", L"Grabar v\u00eddeo"));
        startStack.Children().Append(m_startButton);

        m_statusText = Label(Tr(L"Ready", L"Listo"), 12, Brush(152, 152, 160));
        m_statusText.HorizontalAlignment(HorizontalAlignment::Center);
        startStack.Children().Append(m_statusText);


        // ---------------------------------------------------------------- cloud
        auto cloudSection = MakeSection(Tr(L"CLOUD", L"NUBE"), true);
        auto cloudPanel = StackPanel();
        cloudPanel.Spacing(8);

        m_cloudEnabledBox = MakeSwitch(m_settings->cloudEnabled);
        m_cloudEnabledBox.Click([this](auto const&, RoutedEventArgs const&)
        {
            auto checked = m_cloudEnabledBox.IsChecked();
            m_settings->cloudEnabled = checked ? checked.Value() : false;
            m_settings->Save();
            RefreshCloudStatus();
        });
        cloudPanel.Children().Append(SwitchLine(m_cloudEnabledBox,
            Tr(L"Upload recordings automatically",
                L"Subir grabaciones automáticamente")));

        m_cloudCopyBox = MakeSwitch(m_settings->cloudCopyLink);
        m_cloudCopyBox.Click([this](auto const&, RoutedEventArgs const&)
        {
            auto checked = m_cloudCopyBox.IsChecked();
            m_settings->cloudCopyLink = checked ? checked.Value() : false;
            m_settings->Save();
        });
        cloudPanel.Children().Append(SwitchLine(m_cloudCopyBox,
            Tr(L"Copy the link when the upload finishes",
                L"Copiar el enlace al terminar la subida")));

        m_webOptimizeBox = MakeSwitch(m_settings->webOptimize);
        m_webOptimizeBox.Click([this](auto const&, RoutedEventArgs const&)
        {
            auto checked = m_webOptimizeBox.IsChecked();
            m_settings->webOptimize = checked ? checked.Value() : false;
            m_settings->Save();
        });
        cloudPanel.Children().Append(SwitchLine(m_webOptimizeBox,
            Tr(L"Optimize uploads for web (720p)",
                L"Optimizar subidas para web (720p)")));

        m_cloudStatusText = Label(L"", 11.5, Brush(152, 152, 160));
        m_cloudStatusText.TextWrapping(TextWrapping::Wrap);
        cloudPanel.Children().Append(m_cloudStatusText);

        m_createCloudButton = FlatButton(
            Tr(L"Create admin site automatically",
                L"Crear panel de administración automáticamente"));
        m_createCloudButton.HorizontalAlignment(HorizontalAlignment::Stretch);
        m_createCloudButton.Background(Brush(34, 197, 94));
        m_createCloudButton.Foreground(Brush(8, 19, 12));
        m_createCloudButton.Click([this](auto const&, RoutedEventArgs const&)
        {
            CreateCloudSite();
        });
        cloudPanel.Children().Append(m_createCloudButton);

        auto configureButton = FlatButton(
            Tr(L"Configure connection...", L"Configurar conexión..."));
        configureButton.HorizontalAlignment(HorizontalAlignment::Stretch);
        configureButton.Click([this](auto const&, RoutedEventArgs const&)
        {
            CloudDialogValues values{
                m_settings->cloudEndpoint,
                m_settings->cloudBucket,
                m_settings->cloudAccessKey,
                m_settings->cloudSecretKey,
                m_settings->cloudPublicBase,
                m_settings->cloudPrefix };
            if (!ShowCloudSettingsDialog(FindAppWindow(), values))
                return;
            m_settings->cloudEndpoint = values.endpoint;
            m_settings->cloudBucket = values.bucket;
            m_settings->cloudAccessKey = values.accessKey;
            m_settings->cloudSecretKey = values.secretKey;
            m_settings->cloudPublicBase = values.publicBase;
            m_settings->cloudPrefix = values.prefix;
            m_settings->Save();
            RefreshCloudStatus();
        });
        cloudPanel.Children().Append(configureButton);

        auto cloudButtons = StackPanel();
        cloudButtons.Orientation(Orientation::Horizontal);
        cloudButtons.Spacing(6);
        m_cloudCopyButton = FlatButton(
            Tr(L"Copy last link", L"Copiar último enlace"));
        m_cloudCopyButton.IsEnabled(!m_lastCloudLink.empty());
        m_cloudCopyButton.Click([this](auto const&, RoutedEventArgs const&)
        {
            CopyLastCloudLink();
        });
        cloudButtons.Children().Append(m_cloudCopyButton);

        auto openR2 = FlatButton(
            Tr(L"Open Cloudflare R2", L"Abrir Cloudflare R2"));
        openR2.Click([](auto const&, RoutedEventArgs const&)
        {
            ShellExecuteW(nullptr, L"open",
                L"https://dash.cloudflare.com/?to=/:account/r2",
                nullptr, nullptr, SW_SHOWNORMAL);
        });
        cloudButtons.Children().Append(openR2);
        cloudPanel.Children().Append(cloudButtons);

        m_adminPanelButton = FlatButton(
            Tr(L"Open admin panel", L"Abrir panel de administración"));
        m_adminPanelButton.HorizontalAlignment(HorizontalAlignment::Stretch);
        m_adminPanelButton.Click([this](auto const&, RoutedEventArgs const&)
        {
            OpenAdminPanel();
        });
        cloudPanel.Children().Append(m_adminPanelButton);

        auto cloudHint = Label(Tr(
            L"Cloudflare R2 (S3 API). The public URL serves the videos and the admin panel; every recording gets a random link. RECREC generates the admin password the first time you open the panel.",
            L"Cloudflare R2 (API S3). La URL pública sirve los vídeos y el panel de administración; cada grabación recibe un enlace aleatorio. RECREC genera la contraseña del panel la primera vez que lo abres."),
            11.5, Brush(120, 120, 128));
        cloudHint.TextWrapping(TextWrapping::Wrap);
        cloudPanel.Children().Append(cloudHint);

        cloudSection.Content.Children().Append(cloudPanel);

        // ------------------------------------------------------------- uploads
        auto uploadSection = MakeSection(Tr(L"UPLOADS", L"SUBIDAS"), false);
        auto uploadPanel = StackPanel();
        uploadPanel.Spacing(8);

        m_uploadSummaryText = Label(
            Tr(L"Reading local upload history...",
                L"Leyendo el historial local de subidas..."),
            11.5, Brush(152, 152, 160));
        m_uploadSummaryText.TextWrapping(TextWrapping::Wrap);
        uploadPanel.Children().Append(m_uploadSummaryText);

        auto uploadButtons = Grid();
        uploadButtons.ColumnSpacing(6);
        uploadButtons.RowSpacing(6);
        uploadButtons.ColumnDefinitions().Append(
            Col(GridLength{ 1, GridUnitType::Star }));
        uploadButtons.ColumnDefinitions().Append(
            Col(GridLength{ 1, GridUnitType::Star }));
        uploadButtons.RowDefinitions().Append(
            Row(GridLength{ 1, GridUnitType::Auto }));
        uploadButtons.RowDefinitions().Append(
            Row(GridLength{ 1, GridUnitType::Auto }));
        m_uploadRetryButton = FlatButton(
            Tr(L"Retry pending", L"Reintentar pendientes"));
        m_uploadRetryButton.HorizontalAlignment(HorizontalAlignment::Stretch);
        m_uploadRetryButton.Click([this](auto const&, RoutedEventArgs const&)
        {
            std::vector<std::wstring> paths;
            for (auto const& record : m_uploadHistory.Records())
            {
                if (record.status == L"pending" || record.status == L"failed")
                    paths.push_back(record.path);
            }
            for (auto const& path : paths)
            {
                if (auto* record = m_uploadHistory.Find(path))
                    record->nextRetryAt = 0;
            }
            m_uploadHistory.Save();
            QueueDueUploads();
            RefreshUploadHistory();
        });
        uploadButtons.Children().Append(m_uploadRetryButton);

        m_uploadSyncButton = FlatButton(
            Tr(L"Sync with Cloud", L"Sincronizar con la nube"));
        m_uploadSyncButton.HorizontalAlignment(HorizontalAlignment::Stretch);
        m_uploadSyncButton.Click([this](auto const&, RoutedEventArgs const&)
        {
            SyncUploadHistory();
        });
        Grid::SetColumn(m_uploadSyncButton, 1);
        uploadButtons.Children().Append(m_uploadSyncButton);

        auto scanButton = FlatButton(
            Tr(L"Scan folder", L"Escanear carpeta"));
        scanButton.HorizontalAlignment(HorizontalAlignment::Stretch);
        scanButton.Click([this](auto const&, RoutedEventArgs const&)
        {
            ScanUploadFolder();
        });
        Grid::SetRow(scanButton, 1);
        uploadButtons.Children().Append(scanButton);

        auto openFolderButton = FlatButton(
            Tr(L"Open folder", L"Abrir carpeta"));
        openFolderButton.HorizontalAlignment(HorizontalAlignment::Stretch);
        openFolderButton.Click([this](auto const&, RoutedEventArgs const&)
        {
            OpenOutputFolder();
        });
        Grid::SetRow(openFolderButton, 1);
        Grid::SetColumn(openFolderButton, 1);
        uploadButtons.Children().Append(openFolderButton);
        uploadPanel.Children().Append(uploadButtons);

        m_uploadListPanel = StackPanel();
        m_uploadListPanel.Spacing(6);
        auto uploadScroll = ScrollViewer();
        uploadScroll.MaxHeight(320);
        uploadScroll.VerticalScrollBarVisibility(ScrollBarVisibility::Auto);
        uploadScroll.HorizontalScrollBarVisibility(ScrollBarVisibility::Disabled);
        uploadScroll.Content(m_uploadListPanel);
        uploadPanel.Children().Append(uploadScroll);

        auto uploadHint = Label(Tr(
            L"The history is stored locally in %LOCALAPPDATA%\\Recrec\\uploads.json. Failed uploads become recovery tasks and are retried with backoff.",
            L"El historial se guarda en %LOCALAPPDATA%\\Recrec\\uploads.json. Las subidas fallidas quedan como tareas de recuperación y se reintentan con espera."),
            11, Brush(120, 120, 128));
        uploadHint.TextWrapping(TextWrapping::Wrap);
        uploadPanel.Children().Append(uploadHint);
        uploadSection.Content.Children().Append(uploadPanel);

        bottomSlot.Children().Append(Card(outputSection.Box));
        bottomSlot.Children().Append(Card(cloudSection.Box));
        bottomSlot.Children().Append(Card(uploadSection.Box));
        bottomSlot.Children().Append(Card(transcribeSection.Box));
        // Assemble the visible column in reading order: what is recorded, the
        // record button, the settings, the audio, then save and transcription.
        auto moveAll = [](StackPanel const& from, StackPanel const& to)
        {
            while (from.Children().Size() > 0)
            {
                auto child = from.Children().GetAt(0);
                from.Children().RemoveAt(0);
                to.Children().Append(child);
            }
        };
        moveAll(topSlot, column);
        moveAll(settingsSlot, column);
        moveAll(bottomSlot, column);

        auto footer = Label(L"recrec " + Updater::CurrentVersion() + L"   \u00B7   Windows",
            10.5, Brush(120, 120, 128));
        footer.HorizontalAlignment(HorizontalAlignment::Center);
        footer.Margin(Thickness{ 0, 10, 0, 0 });
        Grid::SetRow(footer, 2);
        root.Children().Append(footer);

        // Non-blocking notice shown when an upload takes more than a couple
        // of seconds. It floats over the bottom of the content column.
        m_uploadBanner = Border();
        m_uploadBanner.Background(Brush(27, 27, 30, 248));
        m_uploadBanner.BorderBrush(Brush(61, 220, 90, 170));
        m_uploadBanner.BorderThickness(Thickness{ 1, 1, 1, 1 });
        m_uploadBanner.CornerRadius(CornerRadius{ 14, 14, 14, 14 });
        m_uploadBanner.Padding(Thickness{ 16, 11, 18, 11 });
        m_uploadBanner.Visibility(Visibility::Collapsed);
        m_uploadBanner.IsHitTestVisible(false);
        m_uploadBanner.HorizontalAlignment(HorizontalAlignment::Center);
        m_uploadBanner.VerticalAlignment(VerticalAlignment::Bottom);
        m_uploadBanner.Margin(Thickness{ 0, 0, 0, 18 });
        auto uploadRow = StackPanel();
        uploadRow.Orientation(Orientation::Horizontal);
        uploadRow.Spacing(12);
        m_uploadSpinner = Label(L"|", 18, Brush(61, 220, 90));
        m_uploadSpinner.FontFamily(FontFamily(L"Consolas"));
        m_uploadSpinner.Width(24);
        m_uploadSpinner.TextAlignment(TextAlignment::Center);
        m_uploadSpinner.VerticalAlignment(VerticalAlignment::Center);
        uploadRow.Children().Append(m_uploadSpinner);
        auto uploadText = StackPanel();
        uploadText.Spacing(2);
        m_uploadBannerText = Label(Tr(
            L"Video is uploading, wait a bit please!",
            L"El vídeo se está subiendo, espera un momento, por favor."),
            12.5, Brush(245, 245, 247));
        m_uploadBannerText.FontWeight(
            winrt::Windows::UI::Text::FontWeights::SemiBold());
        uploadText.Children().Append(m_uploadBannerText);
        m_uploadBannerDetail = Label(L"", 10.5, Brush(152, 152, 160));
        uploadText.Children().Append(m_uploadBannerDetail);
        auto progressTrack = Border();
        progressTrack.Width(300);
        progressTrack.Height(6);
        progressTrack.CornerRadius(CornerRadius{ 3, 3, 3, 3 });
        progressTrack.Background(Brush(41, 41, 46));
        progressTrack.HorizontalAlignment(HorizontalAlignment::Left);
        m_uploadProgressFill = Border();
        m_uploadProgressFill.Width(0);
        m_uploadProgressFill.Height(6);
        m_uploadProgressFill.CornerRadius(CornerRadius{ 3, 3, 3, 3 });
        m_uploadProgressFill.Background(Brush(61, 220, 90));
        m_uploadProgressFill.HorizontalAlignment(HorizontalAlignment::Left);
        auto progressGrid = Grid();
        progressGrid.Width(300);
        progressGrid.Height(6);
        progressGrid.Margin(Thickness{ 0, 5, 0, 0 });
        progressGrid.Children().Append(progressTrack);
        progressGrid.Children().Append(m_uploadProgressFill);
        uploadText.Children().Append(progressGrid);
        uploadRow.Children().Append(uploadText);
        m_uploadBanner.Child(uploadRow);
        Grid::SetRow(m_uploadBanner, 1);
        root.Children().Append(m_uploadBanner);

        // Responsive reflow: two-up rows become stacked rows when the column
        // is narrow, so the same window works from a small window to a
        // maximized screen without shrinking the text.
        auto outputText = m_outputText;
        auto compact = std::make_shared<bool>(false);
        auto reflow = [compact, videoRow, resolutionStack, fpsStack, qualityRow,
                       qualityStack, codecStack, switchList, hudLine,
                       recordHudLine, webcamLine, askLine, transcribeRow,
                       outputRow, outputText, change, open](bool narrow)
        {
            if (*compact == narrow)
                return;
            *compact = narrow;

            auto layoutPair = [](Grid const& grid, FrameworkElement const& first,
                                 FrameworkElement const& second, bool stack)
            {
                grid.ColumnDefinitions().Clear();
                grid.RowDefinitions().Clear();
                if (stack)
                {
                    grid.ColumnDefinitions().Append(
                        Col(GridLength{ 1, GridUnitType::Star }));
                    grid.RowDefinitions().Append(
                        Row(GridLength{ 1, GridUnitType::Auto }));
                    grid.RowDefinitions().Append(
                        Row(GridLength{ 8, GridUnitType::Pixel }));
                    grid.RowDefinitions().Append(
                        Row(GridLength{ 1, GridUnitType::Auto }));
                    Grid::SetColumn(first, 0);
                    Grid::SetRow(first, 0);
                    Grid::SetColumn(second, 0);
                    Grid::SetRow(second, 2);
                }
                else
                {
                    grid.ColumnDefinitions().Append(
                        Col(GridLength{ 1, GridUnitType::Star }));
                    grid.ColumnDefinitions().Append(
                        Col(GridLength{ 8, GridUnitType::Pixel }));
                    grid.ColumnDefinitions().Append(
                        Col(GridLength{ 1, GridUnitType::Star }));
                    grid.RowDefinitions().Append(
                        Row(GridLength{ 1, GridUnitType::Auto }));
                    Grid::SetColumn(first, 0);
                    Grid::SetRow(first, 0);
                    Grid::SetColumn(second, 2);
                    Grid::SetRow(second, 0);
                }
            };
            layoutPair(videoRow, resolutionStack, fpsStack, narrow);
            layoutPair(qualityRow, qualityStack, codecStack, narrow);

            // Switches: two per row when there is room, one per row otherwise.
            switchList.ColumnDefinitions().Clear();
            switchList.RowDefinitions().Clear();
            FrameworkElement switches[] = { hudLine, recordHudLine, webcamLine, askLine };
            if (narrow)
            {
                switchList.ColumnDefinitions().Append(
                    Col(GridLength{ 1, GridUnitType::Star }));
                for (int i = 0; i < 4; ++i)
                    switchList.RowDefinitions().Append(
                        Row(GridLength{ 1, GridUnitType::Auto }));
                for (int i = 0; i < 4; ++i)
                {
                    Grid::SetColumn(switches[i], 0);
                    Grid::SetRow(switches[i], i);
                }
            }
            else
            {
                switchList.ColumnDefinitions().Append(
                    Col(GridLength{ 1, GridUnitType::Star }));
                switchList.ColumnDefinitions().Append(
                    Col(GridLength{ 16, GridUnitType::Pixel }));
                switchList.ColumnDefinitions().Append(
                    Col(GridLength{ 1, GridUnitType::Star }));
                switchList.RowDefinitions().Append(
                    Row(GridLength{ 1, GridUnitType::Auto }));
                switchList.RowDefinitions().Append(
                    Row(GridLength{ 1, GridUnitType::Auto }));
                for (int i = 0; i < 4; ++i)
                {
                    Grid::SetColumn(switches[i], (i % 2) * 2);
                    Grid::SetRow(switches[i], i / 2);
                }
            }

            transcribeRow.Orientation(narrow
                ? Orientation::Vertical : Orientation::Horizontal);

            outputRow.ColumnDefinitions().Clear();
            outputRow.RowDefinitions().Clear();
            if (narrow)
            {
                outputRow.ColumnDefinitions().Append(
                    Col(GridLength{ 1, GridUnitType::Star }));
                outputRow.ColumnDefinitions().Append(
                    Col(GridLength{ 1, GridUnitType::Star }));
                outputRow.RowDefinitions().Append(
                    Row(GridLength{ 1, GridUnitType::Auto }));
                outputRow.RowDefinitions().Append(
                    Row(GridLength{ 1, GridUnitType::Auto }));
                Grid::SetColumn(outputText, 0);
                Grid::SetColumnSpan(outputText, 2);
                Grid::SetRow(outputText, 0);
                Grid::SetColumn(change, 0);
                Grid::SetColumnSpan(change, 1);
                Grid::SetRow(change, 1);
                change.Margin(Thickness{ 0, 8, 4, 0 });
                Grid::SetColumn(open, 1);
                Grid::SetRow(open, 1);
                open.Margin(Thickness{ 4, 8, 0, 0 });
            }
            else
            {
                outputRow.ColumnDefinitions().Append(
                    Col(GridLength{ 1, GridUnitType::Star }));
                outputRow.ColumnDefinitions().Append(
                    Col(GridLength{ 1, GridUnitType::Auto }));
                outputRow.ColumnDefinitions().Append(
                    Col(GridLength{ 1, GridUnitType::Auto }));
                outputRow.RowDefinitions().Append(
                    Row(GridLength{ 1, GridUnitType::Auto }));
                Grid::SetColumn(outputText, 0);
                Grid::SetColumnSpan(outputText, 1);
                Grid::SetRow(outputText, 0);
                Grid::SetColumn(change, 1);
                Grid::SetColumnSpan(change, 1);
                Grid::SetRow(change, 0);
                change.Margin(Thickness{ 8, 0, 0, 0 });
                Grid::SetColumn(open, 2);
                Grid::SetRow(open, 0);
                open.Margin(Thickness{ 8, 0, 0, 0 });
            }
        };
        column.SizeChanged([reflow](auto const&, SizeChangedEventArgs const& args)
        {
            reflow(args.NewSize().Width < 470.0);
        });

        // Keep the dark theme outside the content margins too.
        auto frame = Grid();
        frame.RequestedTheme(ElementTheme::Dark);
        frame.Background(Brush(17, 17, 19));
        frame.Children().Append(root);
        m_window.Content(frame);

        UpdateOutputLabel();
        SyncSettingsControls();
        RefreshResolutionOptions();
        RefreshCloudStatus();
    }

    void MainWindow::RefreshCloudStatus()
    {
        if (!m_cloudStatusText)
            return;

        CloudConfig config{
            m_settings->cloudEndpoint,
            m_settings->cloudBucket,
            m_settings->cloudAccessKey,
            m_settings->cloudSecretKey,
            m_settings->cloudPublicBase,
            m_settings->cloudPrefix };

        if (m_adminPanelButton)
            m_adminPanelButton.IsEnabled(
                !m_settings->cloudPublicBase.empty() && !m_adminAuthBusy);
        if (m_createCloudButton)
            m_createCloudButton.IsEnabled(!m_cloudSetupBusy);

        if (!m_settings->cloudEnabled)
            m_cloudStatusText.Text(winrt::hstring(Tr(L"Off", L"Desactivado")));
        else if (!CloudConfigComplete(config))
            m_cloudStatusText.Text(winrt::hstring(Tr(
                L"Complete the endpoint, bucket, access key, secret and public URL",
                L"Completa endpoint, bucket, access key, secret y URL pública")));
        else
            m_cloudStatusText.Text(winrt::hstring(Tr(
                L"Ready: a link is created after each recording",
                L"Listo: el enlace se crea al terminar cada grabación")));
        RefreshUploadHistory();
    }

    void MainWindow::CopyLastCloudLink()
    {
        if (m_lastCloudLink.empty())
            return;
        CopyTextToClipboard(m_lastCloudLink);
        SetStatus(Tr(L"Link copied to the clipboard",
            L"Enlace copiado al portapapeles"));
    }

    void MainWindow::CreateCloudSite()
    {
        if (m_cloudSetupBusy)
            return;
        if (m_recording)
        {
            SetStatus(Tr(L"Stop recording before creating the admin site",
                L"Detén la grabación antes de crear el panel"));
            return;
        }

        if (!m_settings->cloudPublicBase.empty())
        {
            auto message = Tr(L"This creates a new R2 bucket and admin site, and replaces the current cloud configuration. Continue?",
                L"Esto crea un bucket de R2 y un panel nuevos, y reemplaza la configuración actual. ¿Continuar?");
            auto title = Tr(L"Create admin site", L"Crear panel");
            auto choice = MessageBoxW(FindAppWindow(), message.c_str(),
                title.c_str(), MB_YESNO | MB_ICONQUESTION);
            if (choice != IDYES)
                return;
        }

        CloudflareSetupDialogResult dialog;
        if (!ShowCloudflareSetupDialog(FindAppWindow(), dialog) ||
            dialog.apiToken.empty())
            return;

        m_cloudSetupBusy = true;
        if (m_createCloudButton)
            m_createCloudButton.IsEnabled(false);
        ShowBusy(Tr(L"Creating your admin site...",
            L"Creando tu panel de administración..."));
        SetStatus(Tr(L"Creating the Cloudflare admin site",
            L"Creando el panel en Cloudflare"));

        std::thread([this, token = dialog.apiToken]
        {
            auto result = RunCloudflareSetup(token,
                [this](std::wstring const& step)
                {
                    m_window.DispatcherQueue().TryEnqueue([this, step]
                    {
                        if (!m_shuttingDown)
                            ShowBusy(step);
                    });
                });

            m_window.DispatcherQueue().TryEnqueue([this, result]
            {
                m_cloudSetupBusy = false;
                if (m_shuttingDown)
                    return;

                HideBusy();
                if (m_createCloudButton)
                    m_createCloudButton.IsEnabled(true);

                if (!result.ok)
                {
                    SetStatus(Tr(L"Cloudflare setup failed",
                        L"Error al crear el panel"));
                    Log(L"Cloudflare setup: " + result.error);
                    ShowCloudflareSetupError(result.error);
                    return;
                }

                m_settings->cloudEndpoint = result.endpoint;
                m_settings->cloudBucket = result.bucket;
                m_settings->cloudAccessKey = result.accessKey;
                m_settings->cloudSecretKey = result.secretKey;
                m_settings->cloudPublicBase = result.publicBase;
                m_settings->cloudPrefix = L"recrec";
                m_settings->cloudEnabled = true;
                m_settings->cloudAdminPassword = result.adminPassword;
                m_settings->Save();

                SyncSettingsControls();
                RefreshCloudStatus();
                SetStatus(Tr(L"Admin site created: ",
                    L"Panel creado: ") + result.publicBase);
                Log(L"Cloudflare setup: " + result.publicBase);
                ShowAdminPasswordDialog();
            });
        }).detach();
    }

    winrt::fire_and_forget MainWindow::ShowCloudflareSetupError(
        std::wstring error)
    {
        auto dialog = ContentDialog();
        dialog.XamlRoot(m_window.Content().XamlRoot());
        dialog.Title(box_value(winrt::hstring(
            Tr(L"Cloudflare setup", L"Configuración de Cloudflare"))));
        dialog.CloseButtonText(winrt::hstring(Tr(L"Close", L"Cerrar")));

        auto panel = StackPanel();
        panel.Spacing(8);
        panel.Width(440);
        auto text = Label(error, 12, Brush(245, 245, 247));
        text.TextWrapping(TextWrapping::Wrap);
        text.IsTextSelectionEnabled(true);
        panel.Children().Append(text);
        dialog.Content(panel);
        co_await dialog.ShowAsync();
    }

    void MainWindow::OpenAdminPanel()
    {
        auto base = m_settings->cloudPublicBase;
        while (!base.empty() && (base.back() == L'/' || base.back() == L'\\'))
            base.pop_back();
        if (base.empty())
        {
            SetStatus(Tr(L"Set the public URL to open the admin panel",
                L"Configura la URL pública para abrir el panel"));
            return;
        }
        if (m_adminAuthBusy)
            return;

        if (!m_settings->cloudAdminPassword.empty())
        {
            ShowAdminPasswordDialog();
            return;
        }

        CloudConfig config{
            m_settings->cloudEndpoint,
            m_settings->cloudBucket,
            m_settings->cloudAccessKey,
            m_settings->cloudSecretKey,
            m_settings->cloudPublicBase,
            m_settings->cloudPrefix };
        if (!CloudConfigComplete(config))
        {
            SetStatus(Tr(
                L"Complete the R2 connection to generate the admin password",
                L"Completa la conexión con R2 para generar la contraseña"));
            return;
        }

        m_adminAuthBusy = true;
        if (m_adminPanelButton)
            m_adminPanelButton.IsEnabled(false);
        SetStatus(Tr(L"Generating admin password",
            L"Generando contraseña de administración"));

        std::thread([this, config]
        {
            auto auth = GenerateAdminAuth();
            std::wstring error = auth.error;
            bool ok = auth.ok;
            if (ok)
            {
                ok = PutCloudObject(config, L"_admin/auth.json", auth.json,
                    "application/json", error);
            }

            m_window.DispatcherQueue().TryEnqueue([this, ok, auth, error]
            {
                m_adminAuthBusy = false;
                if (m_shuttingDown)
                    return;

                if (m_adminPanelButton)
                    m_adminPanelButton.IsEnabled(
                        !m_settings->cloudPublicBase.empty());

                if (!ok)
                {
                    SetStatus(Tr(L"Could not create the admin password: ",
                        L"No se pudo crear la contraseña de administración: ") +
                        error);
                    Log(L"Admin auth: " + error);
                    return;
                }

                m_settings->cloudAdminPassword = auth.password;
                m_settings->Save();
                RefreshCloudStatus();
                SetStatus(Tr(L"Admin password ready",
                    L"Contraseña de administración lista"));
                Log(L"Admin auth: password generated");
                ShowAdminPasswordDialog();
            });
        }).detach();
    }

    winrt::fire_and_forget MainWindow::ShowAdminPasswordDialog()
    {
        auto base = m_settings->cloudPublicBase;
        while (!base.empty() && (base.back() == L'/' || base.back() == L'\\'))
            base.pop_back();
        auto password = m_settings->cloudAdminPassword;
        if (base.empty() || password.empty())
            co_return;

        auto url = base + L"/admin";

        auto dialog = ContentDialog();
        dialog.XamlRoot(m_window.Content().XamlRoot());
        dialog.Title(box_value(winrt::hstring(
            Tr(L"Admin panel", L"Panel de administración"))));
        dialog.PrimaryButtonText(winrt::hstring(
            Tr(L"Copy & open", L"Copiar y abrir")));
        dialog.SecondaryButtonText(winrt::hstring(
            Tr(L"New password", L"Contraseña nueva")));
        dialog.CloseButtonText(winrt::hstring(Tr(L"Close", L"Cerrar")));
        dialog.DefaultButton(ContentDialogButton::Primary);

        auto panel = StackPanel();
        panel.Spacing(10);
        panel.Width(440);

        auto intro = Label(Tr(
            L"Use this password to sign in to the admin panel.",
            L"Usa esta contraseña para entrar al panel de administración."),
            12, Brush(245, 245, 247));
        intro.TextWrapping(TextWrapping::Wrap);
        panel.Children().Append(intro);

        auto passwordBox = Border();
        passwordBox.Background(Brush(27, 27, 30));
        passwordBox.BorderBrush(Brush(41, 41, 46));
        passwordBox.BorderThickness(Thickness{ 1, 1, 1, 1 });
        passwordBox.CornerRadius(CornerRadius{ 10, 10, 10, 10 });
        passwordBox.Padding(Thickness{ 12, 10, 12, 10 });
        auto passwordText = TextBlock();
        passwordText.Text(password);
        passwordText.FontFamily(FontFamily(L"Consolas"));
        passwordText.FontSize(16);
        passwordText.Foreground(Brush(110, 231, 160));
        passwordText.IsTextSelectionEnabled(true);
        passwordBox.Child(passwordText);
        panel.Children().Append(passwordBox);

        auto copyRow = StackPanel();
        copyRow.Orientation(Orientation::Horizontal);
        copyRow.Spacing(8);
        auto copyButton = Button();
        copyButton.Content(box_value(winrt::hstring(
            Tr(L"Copy password", L"Copiar contraseña"))));
        auto copyStatus = Label(L"", 11, Brush(110, 231, 160));
        copyStatus.VerticalAlignment(VerticalAlignment::Center);
        copyButton.Click([password, copyStatus](auto const&, RoutedEventArgs const&)
        {
            CopyTextToClipboard(password);
            copyStatus.Text(winrt::hstring(Tr(L"Copied", L"Copiada")));
        });
        copyRow.Children().Append(copyButton);
        copyRow.Children().Append(copyStatus);
        panel.Children().Append(copyRow);

        auto linkLabel = Label(url, 11, Brush(152, 152, 160));
        linkLabel.TextWrapping(TextWrapping::Wrap);
        linkLabel.IsTextSelectionEnabled(true);
        panel.Children().Append(linkLabel);

        auto hint = Label(Tr(
            L"The password is generated by RECREC and stored in R2 as a hash. "
            L"It stays in the app settings so you can see it again. A new "
            L"password invalidates the previous one.",
            L"La contraseña la genera RECREC y se guarda en R2 como hash. "
            L"Queda en los ajustes de la app para que puedas verla de nuevo. "
            L"Una contraseña nueva invalida la anterior."),
            10.5, Brush(152, 152, 160));
        hint.TextWrapping(TextWrapping::Wrap);
        panel.Children().Append(hint);

        dialog.Content(panel);
        auto result = co_await dialog.ShowAsync();

        if (result == ContentDialogResult::Secondary)
        {
            m_settings->cloudAdminPassword.clear();
            m_settings->Save();
            OpenAdminPanel();
            co_return;
        }

        if (result == ContentDialogResult::Primary)
        {
            CopyTextToClipboard(password);
            ShellExecuteW(nullptr, L"open", url.c_str(), nullptr, nullptr,
                SW_SHOWNORMAL);
        }
    }

    void MainWindow::StartCloudUpload(std::wstring const& path)
    {
        EnqueueUpload(path, false, true);
    }

    void MainWindow::EnqueueUpload(std::wstring const& path, bool manual,
        bool notify)
    {
        if (path.empty())
            return;

        auto* record = m_uploadHistory.Find(path);
        if (!record)
            record = &m_uploadHistory.Upsert(path);
        record->size = std::filesystem::exists(path)
            ? static_cast<long long>(std::filesystem::file_size(path))
            : record->size;
        record->updatedAt = static_cast<long long>(std::time(nullptr));

        if (!m_settings->cloudEnabled)
        {
            if (manual)
                SetStatus(Tr(L"Cloud upload is disabled",
                    L"La subida a la nube está desactivada"));
            m_uploadHistory.Save();
            RefreshUploadHistory();
            return;
        }

        CloudConfig config{
            m_settings->cloudEndpoint,
            m_settings->cloudBucket,
            m_settings->cloudAccessKey,
            m_settings->cloudSecretKey,
            m_settings->cloudPublicBase,
            m_settings->cloudPrefix };
        if (!CloudConfigComplete(config))
        {
            record->status = L"failed";
            record->error = Tr(L"Cloud upload is not configured",
                L"La subida a la nube no está configurada");
            record->nextRetryAt = static_cast<long long>(std::time(nullptr)) +
                300;
            m_uploadHistory.Save();
            RefreshUploadHistory();
            SetStatus(record->error);
            return;
        }

        // Do not queue the same file twice, nor while it is already uploading.
        if (path == m_currentUploadPath)
            return;
        if (std::find(m_uploadQueue.begin(), m_uploadQueue.end(), path) !=
            m_uploadQueue.end())
            return;

        record->status = L"queued";
        record->error.clear();
        record->nextRetryAt = 0;
        m_uploadHistory.Save();
        m_uploadQueue.push_back(path);
        m_uploadNotify[path] = notify;
        RefreshUploadHistory();

        if (!m_uploading)
            UploadNextCloudFile();
    }

    void MainWindow::QueueDueUploads()
    {
        if (!m_settings->cloudEnabled || m_uploading || m_uploadSyncBusy)
            return;

        CloudConfig config{
            m_settings->cloudEndpoint,
            m_settings->cloudBucket,
            m_settings->cloudAccessKey,
            m_settings->cloudSecretKey,
            m_settings->cloudPublicBase,
            m_settings->cloudPrefix };
        if (!CloudConfigComplete(config))
            return;

        auto now = static_cast<long long>(std::time(nullptr));
        for (auto const& path : m_uploadHistory.DuePaths(now))
            EnqueueUpload(path, false, false);
    }

    void MainWindow::SyncUploadHistory()
    {
        if (m_uploadSyncBusy.exchange(true))
            return;
        if (m_settings->cloudPublicBase.empty() ||
            m_settings->cloudAdminPassword.empty())
        {
            m_uploadSyncBusy = false;
            QueueDueUploads();
            return;
        }

        if (m_uploadSyncButton)
            m_uploadSyncButton.IsEnabled(false);
        if (m_uploadSummaryText)
            m_uploadSummaryText.Text(winrt::hstring(Tr(
                L"Syncing the local history with the admin panel...",
                L"Sincronizando el historial local con el panel...")));

        auto base = m_settings->cloudPublicBase;
        auto password = m_settings->cloudAdminPassword;
        std::thread([this, base, password]
        {
            std::vector<CloudVideoInfo> videos;
            std::wstring error;
            auto ok = FetchCloudVideos(base, password, videos, error);
            m_window.DispatcherQueue().TryEnqueue(
                [this, ok, videos = std::move(videos), error]
            {
                m_uploadSyncBusy = false;
                if (m_uploadSyncButton)
                    m_uploadSyncButton.IsEnabled(true);
                if (m_shuttingDown)
                    return;

                if (!ok)
                {
                    Log(L"Upload sync: " + error);
                    SetStatus(Tr(L"Could not sync with the admin panel: ",
                        L"No se pudo sincronizar con el panel: ") + error);
                    RefreshUploadHistory();
                    QueueDueUploads();
                    return;
                }

                auto changed = m_uploadHistory.ApplyCloudVideos(videos);
                m_uploadHistory.Save();
                RefreshUploadHistory();
                SetStatus(changed > 0
                    ? Tr(L"History synced", L"Historial sincronizado") +
                        L" (" + std::to_wstring(changed) + L")"
                    : Tr(L"History already up to date",
                        L"El historial ya está al día"));
                Log(L"Upload sync: " + std::to_wstring(changed) +
                    L" local rows matched");
                QueueDueUploads();
            });
        }).detach();
    }

    void MainWindow::ScanUploadFolder()
    {
        m_uploadHistory.ScanFolder(m_settings->outputDir);
        m_uploadHistory.Save();
        RefreshUploadHistory();
        SetStatus(Tr(L"Upload folder scanned", L"Carpeta de subidas escaneada"));
    }

    void MainWindow::RefreshUploadHistory()
    {
        if (!m_uploadListPanel || !m_uploadSummaryText)
            return;

        int uploaded = m_uploadHistory.Count(L"uploaded");
        int failed = m_uploadHistory.Count(L"failed");
        int pending = m_uploadHistory.Count(L"pending") +
            m_uploadHistory.Count(L"queued") +
            m_uploadHistory.Count(L"uploading");
        int local = m_uploadHistory.Count(L"local");
        int missing = m_uploadHistory.Count(L"missing");
        int total = static_cast<int>(m_uploadHistory.Records().size());

        long long pendingBytes = m_uploadHistory.BytesForStatus(L"pending") +
            m_uploadHistory.BytesForStatus(L"queued") +
            m_uploadHistory.BytesForStatus(L"uploading") +
            m_uploadHistory.BytesForStatus(L"failed") +
            m_uploadHistory.BytesForStatus(L"local") +
            m_uploadHistory.BytesForStatus(L"missing");

        std::wstring summary;
        auto appendPart = [&summary](std::wstring const& text)
        {
            if (!summary.empty())
                summary += L" · ";
            summary += text;
        };
        if (uploaded)
            appendPart(std::to_wstring(uploaded) +
                Tr(L" uploaded", L" subidos"));
        if (pending)
            appendPart(std::to_wstring(pending) +
                Tr(L" pending", L" pendientes"));
        if (failed)
            appendPart(std::to_wstring(failed) +
                Tr(L" failed", L" con error"));
        if (local)
            appendPart(std::to_wstring(local) +
                Tr(L" local", L" locales"));
        if (missing)
            appendPart(std::to_wstring(missing) +
                Tr(L" missing", L" no encontrados"));
        if (total == 0)
            summary = Tr(L"No local videos yet.", L"Aún no hay vídeos locales.");
        else if (pendingBytes > 0)
            appendPart(FormatBytesCompact(pendingBytes) +
                Tr(L" not uploaded", L" sin subir"));
        m_uploadSummaryText.Text(winrt::hstring(summary));
        if (m_uploadRetryButton)
            m_uploadRetryButton.IsEnabled(failed + pending > 0);
        if (m_uploadSyncButton)
            m_uploadSyncButton.IsEnabled(m_uploadSyncBusy
                ? false
                : (!m_settings->cloudPublicBase.empty() &&
                    !m_settings->cloudAdminPassword.empty()));

        m_uploadListPanel.Children().Clear();

        auto records = m_uploadHistory.Records();
        auto priority = [](std::wstring const& status)
        {
            if (status == L"uploading")
                return 0;
            if (status == L"failed")
                return 1;
            if (status == L"pending" || status == L"queued")
                return 2;
            if (status == L"local")
                return 3;
            if (status == L"missing")
                return 4;
            return 5;
        };
        std::sort(records.begin(), records.end(),
            [&priority](UploadRecord const& left, UploadRecord const& right)
        {
            auto lp = priority(left.status);
            auto rp = priority(right.status);
            if (lp != rp)
                return lp < rp;
            return left.updatedAt > right.updatedAt;
        });

        if (records.empty())
        {
            auto empty = Label(Tr(
                L"Record a video and it will appear here with its upload status.",
                L"Graba un vídeo y aparecerá aquí con su estado de subida."),
                11.5, Brush(120, 120, 128));
            empty.TextWrapping(TextWrapping::Wrap);
            m_uploadListPanel.Children().Append(empty);
            return;
        }

        for (auto const& record : records)
        {
            auto row = Border();
            row.Background(Brush(22, 22, 26));
            row.CornerRadius(CornerRadius{ 10, 10, 10, 10 });
            row.Padding(Thickness{ 10, 8, 10, 8 });
            ToolTipService::SetToolTip(row,
                box_value(winrt::hstring(record.path)));

            auto content = StackPanel();
            content.Spacing(5);

            auto header = Grid();
            header.ColumnDefinitions().Append(
                Col(GridLength{ 1, GridUnitType::Star }));
            header.ColumnDefinitions().Append(
                Col(GridLength{ 1, GridUnitType::Auto }));

            auto name = Label(
                std::filesystem::path(record.path).filename().wstring(),
                12, Brush(245, 245, 247));
            name.FontWeight(winrt::Windows::UI::Text::FontWeights::SemiBold());
            name.TextTrimming(TextTrimming::CharacterEllipsis);
            header.Children().Append(name);

            auto badge = Border();
            badge.Background(UploadStatusBackground(record.status));
            badge.CornerRadius(CornerRadius{ 999, 999, 999, 999 });
            badge.Padding(Thickness{ 7, 2, 7, 2 });
            badge.VerticalAlignment(VerticalAlignment::Center);
            badge.Child(Label(UploadStatusText(record.status), 9.5,
                UploadStatusForeground(record.status)));
            Grid::SetColumn(badge, 1);
            header.Children().Append(badge);
            content.Children().Append(header);

            auto meta = Label(
                FormatBytesCompact(record.size) + L" · " +
                FormatHistoryDate(record.updatedAt) +
                (record.attempts > 0
                    ? L" · " + Tr(L"attempts", L"intentos") + L" " +
                        std::to_wstring(record.attempts)
                    : L""),
                10.5, Brush(120, 120, 128));
            content.Children().Append(meta);

            if (!record.error.empty())
            {
                auto error = Label(
                    Tr(L"Last error: ", L"Último error: ") + record.error,
                    10.5, Brush(248, 113, 113));
                error.TextWrapping(TextWrapping::Wrap);
                content.Children().Append(error);
            }

            auto actions = StackPanel();
            actions.Orientation(Orientation::Horizontal);
            actions.Spacing(6);
            if (record.status == L"uploaded")
            {
                if (!record.url.empty())
                {
                    auto copyButton = FlatButton(
                        Tr(L"Copy link", L"Copiar enlace"));
                    copyButton.Height(30);
                    auto url = record.url;
                    copyButton.Click([this, url](auto const&, auto const&)
                    {
                        CopyTextToClipboard(url);
                        SetStatus(Tr(L"Link copied", L"Enlace copiado"));
                    });
                    actions.Children().Append(copyButton);

                    auto openButton = FlatButton(
                        Tr(L"Open", L"Abrir"));
                    openButton.Height(30);
                    openButton.Click([url](auto const&, auto const&)
                    {
                        ShellExecuteW(nullptr, L"open", url.c_str(),
                            nullptr, nullptr, SW_SHOWNORMAL);
                    });
                    actions.Children().Append(openButton);
                }
            }
            else if (record.status != L"missing")
            {
                auto uploadButton = FlatButton(record.status == L"failed"
                    ? Tr(L"Retry", L"Reintentar")
                    : Tr(L"Upload", L"Subir"));
                uploadButton.Height(30);
                auto path = record.path;
                uploadButton.Click([this, path](auto const&, auto const&)
                {
                    EnqueueUpload(path, true, true);
                });
                actions.Children().Append(uploadButton);
            }
            else
            {
                auto missingLabel = Label(
                    Tr(L"The local file no longer exists.",
                        L"El archivo local ya no existe."),
                    10.5, Brush(245, 158, 11));
                actions.Children().Append(missingLabel);
            }

            if (actions.Children().Size() > 0)
                content.Children().Append(actions);
            row.Child(content);
            m_uploadListPanel.Children().Append(row);
        }
    }

    void MainWindow::UploadTranscriptFor(std::wstring const& videoPath)
    {
        auto pending = m_pendingTranscripts.find(videoPath);
        if (pending == m_pendingTranscripts.end())
            return;
        auto key = m_cloudKeys.find(videoPath);
        if (key == m_cloudKeys.end())
            return;

        auto jsonPath = pending->second;
        auto objectKey = key->second + L".json";
        m_pendingTranscripts.erase(pending);

        CloudConfig config{
            m_settings->cloudEndpoint,
            m_settings->cloudBucket,
            m_settings->cloudAccessKey,
            m_settings->cloudSecretKey,
            m_settings->cloudPublicBase,
            m_settings->cloudPrefix };
        if (!CloudConfigComplete(config))
            return;

        std::thread([this, config, objectKey, jsonPath]
        {
            std::ifstream file(jsonPath, std::ios::binary);
            std::string body((std::istreambuf_iterator<char>(file)),
                std::istreambuf_iterator<char>());
            if (body.empty())
            {
                Log(L"Transcript upload: empty file " + jsonPath);
                return;
            }
            std::wstring error;
            auto ok = PutCloudObject(config, objectKey, body,
                "application/json", error);
            m_window.DispatcherQueue().TryEnqueue([this, ok, error, objectKey]
            {
                if (m_shuttingDown)
                    return;
                if (ok)
                {
                    SetStatus(Tr(L"Transcript uploaded",
                        L"Transcripción subida"));
                    Log(L"Transcript uploaded: " + objectKey);
                }
                else
                {
                    Log(L"Transcript upload failed: " + error);
                }
            });
        }).detach();
    }

    void MainWindow::UploadTranscriptionFailureFor(
        std::wstring const& videoPath, std::wstring const& error)
    {
        if (!error.empty())
            m_pendingTranscriptionFailures[videoPath] = error;

        auto key = m_cloudKeys.find(videoPath);
        if (key == m_cloudKeys.end())
        {
            if (!error.empty())
                Log(L"Transcription status: waiting for the video upload: " +
                    error);
            return;
        }

        auto pending = m_pendingTranscriptionFailures.find(videoPath);
        std::wstring reason = error;
        if (reason.empty() && pending != m_pendingTranscriptionFailures.end())
            reason = pending->second;
        if (reason.empty())
            return;
        m_pendingTranscriptionFailures.erase(videoPath);

        CloudConfig config{
            m_settings->cloudEndpoint,
            m_settings->cloudBucket,
            m_settings->cloudAccessKey,
            m_settings->cloudSecretKey,
            m_settings->cloudPublicBase,
            m_settings->cloudPrefix };
        if (!CloudConfigComplete(config))
            return;

        auto objectKey = key->second + L".transcription.json";
        std::string body;
        try
        {
            winrt::Windows::Data::Json::JsonObject status;
            status.SetNamedValue(L"version",
                winrt::Windows::Data::Json::JsonValue::CreateNumberValue(1));
            status.SetNamedValue(L"status",
                winrt::Windows::Data::Json::JsonValue::CreateStringValue(
                    L"failed"));
            status.SetNamedValue(L"error",
                winrt::Windows::Data::Json::JsonValue::CreateStringValue(
                    winrt::hstring(reason)));
            status.SetNamedValue(L"updatedAt",
                winrt::Windows::Data::Json::JsonValue::CreateNumberValue(
                    static_cast<double>(std::time(nullptr))));
            body = winrt::to_string(status.Stringify());
        }
        catch (...)
        {
            Log(L"Transcription status: could not build the JSON sidecar");
            return;
        }

        std::thread([this, config, objectKey, body, reason]
        {
            std::wstring uploadError;
            if (!PutCloudObject(config, objectKey, body, "application/json",
                    uploadError))
            {
                Log(L"Transcription status upload failed: " + uploadError);
            }
            else
            {
                Log(L"Transcription status uploaded: " + objectKey +
                    L" (" + reason + L")");
            }
        }).detach();
    }

    void MainWindow::ScheduleUploadBanner()
    {
        if (!m_uploadBanner)
            return;
        if (!m_uploadBannerTimer)
        {
            m_uploadBannerTimer = DispatcherTimer();
            m_uploadBannerTimer.Interval(std::chrono::seconds(2));
            m_uploadBannerTimer.Tick([this](auto const&, auto const&)
            {
                m_uploadBannerTimer.Stop();
                if (m_uploading)
                    ShowUploadBanner();
            });
        }
        m_uploadBannerTimer.Stop();
        m_uploadBannerTimer.Start();
    }

    void MainWindow::ShowUploadBanner()
    {
        if (!m_uploadBanner)
            return;
        if (m_uploadBannerDetail)
            m_uploadBannerDetail.Text(winrt::hstring(
                Tr(L"Starting...", L"Iniciando...")));
        if (m_uploadProgressFill)
            m_uploadProgressFill.Width(0);
        if (!m_uploadSpinTimer)
        {
            m_uploadSpinTimer = DispatcherTimer();
            m_uploadSpinTimer.Interval(std::chrono::milliseconds(90));
            m_uploadSpinTimer.Tick([this](auto const&, auto const&)
            {
                static wchar_t const* frames[] = { L"|", L"/", L"-", L"\\" };
                if (m_uploadSpinner)
                {
                    m_uploadSpinner.Text(
                        winrt::hstring(frames[m_uploadSpinIndex % 4]));
                    m_uploadSpinIndex = (m_uploadSpinIndex + 1) % 4;
                }
            });
        }
        m_uploadSpinTimer.Start();
        m_uploadBanner.Visibility(Visibility::Visible);
    }

    void MainWindow::HideUploadBanner()
    {
        if (m_uploadBannerTimer)
            m_uploadBannerTimer.Stop();
        if (!m_uploadBanner)
            return;
        m_uploadBanner.Visibility(Visibility::Collapsed);
        if (m_uploadSpinTimer)
            m_uploadSpinTimer.Stop();
        if (m_uploadProgressFill)
            m_uploadProgressFill.Width(0);
    }

    void MainWindow::UploadNextCloudFile()
    {

        if (m_uploadQueue.empty())
        {
            m_uploading = false;
            HideUploadBanner();
            return;
        }

        m_uploading = true;
        auto path = m_uploadQueue.front();
        m_uploadQueue.pop_front();
        m_currentUploadPath = path;
        if (m_uploadBanner &&
            m_uploadBanner.Visibility() != Visibility::Visible)
            ScheduleUploadBanner();

        auto* history = m_uploadHistory.Find(path);
        if (history)
        {
            history->status = L"uploading";
            history->attempts += 1;
            history->updatedAt = static_cast<long long>(std::time(nullptr));
            history->error.clear();
            m_uploadHistory.Save();
            RefreshUploadHistory();
        }

        std::error_code fileError;
        if (!std::filesystem::is_regular_file(path, fileError))
        {
            if (history)
            {
                history->status = L"failed";
                history->error = Tr(L"The local file no longer exists",
                    L"El archivo local ya no existe");
                history->updatedAt = static_cast<long long>(std::time(nullptr));
                history->nextRetryAt = history->updatedAt +
                    RetryDelaySeconds(history->attempts);
                m_uploadHistory.Save();
            }
            m_currentUploadPath.clear();
            m_uploading = false;
            RefreshUploadHistory();
            UploadNextCloudFile();
            return;
        }

        CloudConfig config{
            m_settings->cloudEndpoint,
            m_settings->cloudBucket,
            m_settings->cloudAccessKey,
            m_settings->cloudSecretKey,
            m_settings->cloudPublicBase,
            m_settings->cloudPrefix };

        m_lastUploadPercent.store(-1);
        SetStatus(Tr(L"Uploading video", L"Subiendo vídeo"));

        bool webOptimize = m_settings->webOptimize;
        std::thread([this, path, config, webOptimize]
        {
            std::wstring uploadPath = path;
            std::wstring webPath;
            if (webOptimize)
            {
                std::error_code sizeError;
                auto size = std::filesystem::file_size(path, sizeError);
                if (!sizeError && size > 50ull * 1024 * 1024 &&
                    !FindFfmpeg().empty())
                {
                    auto tempDir = std::filesystem::temp_directory_path() /
                        L"recrec-web";
                    std::filesystem::create_directories(tempDir, sizeError);
                    webPath = (tempDir /
                        std::filesystem::path(path).filename()).wstring();
                    m_window.DispatcherQueue().TryEnqueue([this]
                    {
                        if (m_uploadBannerDetail)
                            m_uploadBannerDetail.Text(winrt::hstring(Tr(
                                L"Preparing 720p...", L"Preparando 720p...")));
                        SetStatus(Tr(L"Preparing 720p web version...",
                            L"Preparando versión web 720p..."));
                    });
                    std::wstring webError;
                    if (CreateWebVersion(path, webPath, webError))
                    {
                        uploadPath = webPath;
                        Log(L"Cloud: web version ready " + webPath);
                    }
                    else
                    {
                        Log(L"Cloud: web version failed: " + webError);
                        std::filesystem::remove(webPath, sizeError);
                        webPath.clear();
                    }
                }
            }

            auto result = UploadToCloud(config, uploadPath,
                [this](double value)
            {
                auto percent = static_cast<int>(value * 100.0 + 0.5);
                if (m_lastUploadPercent.exchange(percent) == percent)
                    return;
                m_window.DispatcherQueue().TryEnqueue([this, percent]
                {
                    SetStatus(Tr(L"Uploading video", L"Subiendo vídeo") + L" " +
                        std::to_wstring(percent) + L"%");
                    if (m_uploadBanner &&
                        m_uploadBanner.Visibility() == Visibility::Visible &&
                        m_uploadBannerDetail)
                        m_uploadBannerDetail.Text(winrt::hstring(
                            std::to_wstring(percent) + L"%"));
                    if (m_uploadBanner &&
                        m_uploadBanner.Visibility() == Visibility::Visible &&
                        m_uploadProgressFill)
                        m_uploadProgressFill.Width(
                            3.0 * (percent < 0 ? 0 : percent));
                });
            });

            if (result.ok)
            {
                std::string metaJson;
                std::wstring metaError;
                long long originalSize = 0;
                if (!webPath.empty())
                {
                    std::error_code sizeError;
                    auto original = std::filesystem::file_size(path,
                        sizeError);
                    if (!sizeError)
                        originalSize = static_cast<long long>(original);
                }
                if (ProbeVideo(uploadPath, !webPath.empty(), originalSize,
                        metaJson, metaError))
                {
                    std::wstring metaUploadError;
                    if (!PutCloudObject(config, result.key + L".meta.json",
                            metaJson, "application/json", metaUploadError))
                        Log(L"Cloud: metadata upload failed: " +
                            metaUploadError);
                }
                else
                {
                    Log(L"Cloud: metadata probe failed: " + metaError);
                }

                // HUD screenshots live next to the recording. Upload them
                // under <video key>.screenshots/ so the admin preview can show
                // the exact frames the user captured.
                std::error_code shotError;
                auto folder = std::filesystem::path(path).parent_path();
                for (auto const& entry : std::filesystem::directory_iterator(
                         folder, shotError))
                {
                    if (shotError || !entry.is_regular_file(shotError))
                        continue;
                    auto name = entry.path().filename().wstring();
                    if (name.rfind(L"screenshot-", 0) != 0 ||
                        _wcsicmp(entry.path().extension().c_str(), L".png") != 0)
                        continue;

                    std::ifstream shotFile(entry.path(), std::ios::binary);
                    std::string shotBody((std::istreambuf_iterator<char>(
                        shotFile)), std::istreambuf_iterator<char>());
                    if (shotBody.empty())
                        continue;

                    std::wstring shotUploadError;
                    auto shotKey = result.key + L".screenshots/" + name;
                    if (!PutCloudObject(config, shotKey, shotBody, "image/png",
                            shotUploadError))
                    {
                        Log(L"Cloud: screenshot upload failed " + shotKey +
                            L": " + shotUploadError);
                    }
                    else
                    {
                        Log(L"Cloud: screenshot uploaded " + shotKey);
                    }
                }
            }

            if (!webPath.empty())
            {
                std::error_code removeError;
                std::filesystem::remove(webPath, removeError);
            }

            m_window.DispatcherQueue().TryEnqueue([this, result, path]
            {
                m_uploading = false;
                m_currentUploadPath.clear();

                auto notify = false;
                auto notifyEntry = m_uploadNotify.find(path);
                if (notifyEntry != m_uploadNotify.end())
                {
                    notify = notifyEntry->second;
                    m_uploadNotify.erase(notifyEntry);
                }

                auto* history = m_uploadHistory.Find(path);
                bool shouldTranscribe = history &&
                    history->transcribeAfterUpload;
                auto now = static_cast<long long>(std::time(nullptr));
                if (history)
                {
                    history->status = result.ok ? L"uploaded" : L"failed";
                    history->updatedAt = now;
                    if (result.ok)
                        history->error.clear();
                    else
                        history->error = result.error;
                    if (result.ok)
                    {
                        history->key = result.key;
                        history->url = result.url;
                        history->uploadedAt = now;
                        history->nextRetryAt = 0;
                    }
                    else
                    {
                        history->nextRetryAt = now +
                            RetryDelaySeconds(history->attempts);
                    }
                    // On success, or after a failed upload that we will
                    // transcribe locally, this task is no longer pending.
                    if (shouldTranscribe && (result.ok || !m_shuttingDown))
                        history->transcribeAfterUpload = false;
                    m_uploadHistory.Save();
                }
                if (!m_shuttingDown)
                    RefreshUploadHistory();

                if (m_shuttingDown)
                    return;

                if (result.ok)
                {
                    m_lastCloudLink = result.url;
                    m_cloudKeys[path] = result.key;

                    // A transcript may already exist (manual transcription or
                    // an earlier failed-upload fallback). Queue it for upload.
                    auto transcriptPath = path + L".json";
                    if (std::filesystem::exists(transcriptPath) &&
                        m_pendingTranscripts.find(path) ==
                            m_pendingTranscripts.end())
                        m_pendingTranscripts[path] = transcriptPath;
                    UploadTranscriptFor(path);
                    UploadTranscriptionFailureFor(path, L"");
                    if (m_cloudCopyButton)
                        m_cloudCopyButton.IsEnabled(true);
                    if (m_settings->cloudCopyLink)
                        CopyTextToClipboard(result.url);
                    SetStatus(m_settings->cloudCopyLink
                        ? Tr(L"Uploaded - link copied", L"Subido - enlace copiado")
                        : Tr(L"Uploaded", L"Subido"));
                    if (m_cloudStatusText)
                        m_cloudStatusText.Text(winrt::hstring(result.url));
                    Log(L"Cloud: link " + result.url);
                    if (notify)
                    {
                        ShellExecuteW(nullptr, L"open", result.url.c_str(),
                            nullptr, nullptr, SW_SHOWNORMAL);
                    }

                    // Upload-first mode: the video is safely in R2 now, so
                    // separate the audio locally and obtain/upload the text.
                    if (shouldTranscribe &&
                        !std::filesystem::exists(transcriptPath))
                        PromptTranscribeRecording(path);
                }
                else
                {
                    // Keep the transcript queued: when the video is retried,
                    // UploadTranscriptFor will upload it too.
                    SetStatus(Tr(L"Upload failed: ", L"Error al subir: ") +
                        result.error);
                    if (m_cloudStatusText)
                        m_cloudStatusText.Text(winrt::hstring(result.error));
                    Log(L"Cloud: upload failed: " + result.error);

                    // Upload-first mode should not lose the local transcript
                    // when the upload fails: transcribe now, then upload the
                    // text when the video recovery task succeeds.
                    if (shouldTranscribe &&
                        !std::filesystem::exists(path + L".json"))
                        PromptTranscribeRecording(path);
                }

                if (m_uploadQueue.empty())
                    HideUploadBanner();
                UploadNextCloudFile();
            });
        }).detach();
    }

    void MainWindow::LoadSources()
    {
        const int kind = m_kindBox.SelectedIndex();
        const bool displays = kind == 0;
        const bool tabs = kind == 2;
        const bool region = kind == 3;
        if (m_regionButton)
            m_regionButton.Visibility(region ? Visibility::Visible : Visibility::Collapsed);
        StopPreview();

        if (region)
        {
            m_sources.clear();
            if (m_settings->regionW >= 16 && m_settings->regionH >= 16)
            {
                RECT selected{
                    m_settings->regionX,
                    m_settings->regionY,
                    m_settings->regionX + m_settings->regionW,
                    m_settings->regionY + m_settings->regionH };
                POINT center{
                    (selected.left + selected.right) / 2,
                    (selected.top + selected.bottom) / 2 };
                auto monitor = MonitorFromPoint(center, MONITOR_DEFAULTTONEAREST);
                MONITORINFO info{};
                info.cbSize = sizeof(info);
                if (GetMonitorInfoW(monitor, &info))
                {
                    RECT clipped{};
                    IntersectRect(&clipped, &selected, &info.rcMonitor);
                    if (clipped.right - clipped.left >= 16 &&
                        clipped.bottom - clipped.top >= 16)
                    {
                        SourceInfo source;
                        source.kind = SourceKind::Region;
                        source.title = Tr(L"Region", L"Region") + L" " +
                            std::to_wstring(clipped.right - clipped.left) + L"x" +
                            std::to_wstring(clipped.bottom - clipped.top);
                        source.subtitle = std::to_wstring(clipped.left) + L", " +
                            std::to_wstring(clipped.top);
                        source.monitor = monitor;
                        source.width = clipped.right - clipped.left;
                        source.height = clipped.bottom - clipped.top;
                        source.cropX = clipped.left - info.rcMonitor.left;
                        source.cropY = clipped.top - info.rcMonitor.top;
                        source.cropW = source.width;
                        source.cropH = source.height;
                        m_sources.push_back(std::move(source));
                    }
                }
            }
        }
        else
        {
            m_sources = displays
                ? SourceEnumerator::EnumerateDisplays()
                : (tabs ? SourceEnumerator::EnumerateTabs()
                        : SourceEnumerator::EnumerateWindows());
        }

        m_sourceList.Items().Clear();
        for (auto const& source : m_sources)
        {
            auto text = source.title;
            if (!source.subtitle.empty())
                text += L"  -  " + source.subtitle;
            m_sourceList.Items().Append(box_value(winrt::hstring(text)));
        }

        m_selected = -1;
        if (!m_sources.empty())
            m_sourceList.SelectedIndex(0);
        else
        {
            SetStatus(region
                ? Tr(L"Select a screen region", L"Selecciona una región de pantalla")
                : (displays
                    ? Tr(L"No displays found", L"No se encontraron pantallas")
                    : (tabs
                        ? Tr(L"No browser tabs found", L"No se encontraron pesta\u00f1as")
                        : Tr(L"No windows found", L"No se encontraron ventanas"))));
            m_previewMessage.Text(region
                ? Tr(L"Select a screen region", L"Selecciona una región de pantalla")
                : Tr(L"No sources", L"Sin fuentes"));
            m_previewMessage.Visibility(Visibility::Visible);
        }
        RefreshResolutionOptions();
    }

    void MainWindow::SelectRegion()
    {
        StopPreview();
        RECT selected{};
        if (!RegionSelector::Select(GetActiveWindow(), selected))
        {
            StartPreview();
            return;
        }

        POINT center{
            (selected.left + selected.right) / 2,
            (selected.top + selected.bottom) / 2 };
        auto monitor = MonitorFromPoint(center, MONITOR_DEFAULTTONEAREST);
        MONITORINFO info{};
        info.cbSize = sizeof(info);
        if (!GetMonitorInfoW(monitor, &info))
            return;

        RECT clipped{};
        if (!IntersectRect(&clipped, &selected, &info.rcMonitor) ||
            clipped.right - clipped.left < 16 ||
            clipped.bottom - clipped.top < 16)
            return;

        m_settings->regionX = clipped.left;
        m_settings->regionY = clipped.top;
        m_settings->regionW = clipped.right - clipped.left;
        m_settings->regionH = clipped.bottom - clipped.top;
        m_settings->Save();
        // Select the region kind (the SelectionChanged handler reloads the
        // source list, building the region source).
        if (m_kindBox.SelectedIndex() != 3)
            m_kindBox.SelectedIndex(3);
        else
            LoadSources();
    }

    void MainWindow::SyncSettingsControls()
    {
        if (!m_fpsBox || !m_languageBox)
            return;

        m_suppressSettings = true;

        int const fpsValues[] = { 5, 10, 15, 30, 60 };
        int fpsSelected = 0;
        for (int i = 0; i < static_cast<int>(std::size(fpsValues)); ++i)
        {
            if (fpsValues[i] == m_settings->fps)
            {
                fpsSelected = i;
                break;
            }
        }
        m_fpsBox.SelectedIndex(fpsSelected);
        m_languageBox.SelectedIndex(m_settings->language == L"es" ? 1 : 0);
        int const qualityValues[] = { 1'500'000, 3'000'000, 6'000'000, 12'000'000 };
        int qualitySelected = 1;
        int bestDistance = std::abs(m_settings->bitrate - qualityValues[1]);
        for (int i = 0; i < static_cast<int>(std::size(qualityValues)); ++i)
        {
            auto distance = std::abs(m_settings->bitrate - qualityValues[i]);
            if (distance < bestDistance)
            {
                bestDistance = distance;
                qualitySelected = i;
            }
        }
        m_qualityBox.SelectedIndex(qualitySelected);
        if (m_codecBox)
            m_codecBox.SelectedIndex(m_settings->codec == L"hevc" ? 1 : 0);
        UpdateSizeHint();
        if (m_profileBox)
            m_profileBox.SelectedIndex(DeriveProfile());
        m_askNameBox.IsChecked(m_settings->askFileName);
        if (m_checkUpdatesBox)
            m_checkUpdatesBox.IsChecked(m_settings->checkForUpdates);
        if (m_microphoneBox)
            m_microphoneBox.IsChecked(m_settings->microphoneEnabled);
        if (m_micBox)
            m_micBox.Visibility(m_settings->microphoneEnabled
                ? Visibility::Visible : Visibility::Collapsed);
        m_systemAudioBox.IsChecked(m_settings->systemAudio);
        if (m_systemGainBox)
            m_systemGainBox.SelectedIndex(m_settings->systemGainDb / 6);
        if (m_webOptimizeBox)
            m_webOptimizeBox.IsChecked(m_settings->webOptimize);
        m_showHudBox.IsChecked(m_settings->showHud);
        m_webcamBox.IsChecked(m_settings->webcamEnabled);
        if (m_recordHudBox)
            m_recordHudBox.IsChecked(m_settings->recordHud);

        int countdownSelected = 0;
        if (m_settings->countdownSeconds == 3)
            countdownSelected = 1;
        else if (m_settings->countdownSeconds == 5)
            countdownSelected = 2;
        else if (m_settings->countdownSeconds == 10)
            countdownSelected = 3;
        else if (m_settings->countdownSeconds > 0)
            countdownSelected = 4;
        m_countdownBox.SelectedIndex(countdownSelected);
        m_countdownCustom.Value(
            m_settings->countdownSeconds > 0 ? m_settings->countdownSeconds : 5);
        m_countdownCustom.Visibility(
            countdownSelected == 4 ? Visibility::Visible : Visibility::Collapsed);
        m_countdownValue.Text(winrt::hstring(std::to_wstring(
            m_settings->countdownSeconds > 0 ? m_settings->countdownSeconds : 5) + L" s"));
        m_countdownValue.Visibility(
            countdownSelected == 4 ? Visibility::Visible : Visibility::Collapsed);

        m_suppressSettings = false;
    }

    int MainWindow::DeriveProfile() const
    {
        auto derived = 3;
        if (m_settings->outputHeight == m_hardware.recommendedHeight &&
            m_settings->fps == m_hardware.recommendedFps &&
            m_settings->bitrate == m_hardware.recommendedBitrate)
            derived = 0;
        else if (m_settings->outputHeight == 720 && m_settings->fps == 10 &&
            m_settings->bitrate <= 4'000'000)
            derived = 1;
        else if (m_settings->outputHeight == 1080 && m_settings->fps == 30 &&
            m_settings->bitrate >= 10'000'000)
            derived = 2;
        Log(L"DeriveProfile: h=" + std::to_wstring(m_settings->outputHeight) +
            L" fps=" + std::to_wstring(m_settings->fps) +
            L" bitrate=" + std::to_wstring(m_settings->bitrate) +
            L" rec=" + std::to_wstring(m_hardware.recommendedHeight) + L"/" +
            std::to_wstring(m_hardware.recommendedFps) + L"/" +
            std::to_wstring(m_hardware.recommendedBitrate) +
            L" -> " + std::to_wstring(derived));
        return derived;
    }

    void MainWindow::MarkCustomProfile()
    {
        if (!m_profileBox || m_suppressSettings)
            return;
        m_suppressSettings = true;
        m_profileBox.SelectedIndex(3);
        m_suppressSettings = false;
    }

    void MainWindow::UpdateSizeHint()
    {
        if (!m_sizeHint)
            return;

        auto bitrate = m_settings->bitrate;
        auto factor = m_settings->codec == L"hevc" ? 0.6 : 1.0;
        // Video at the chosen bitrate plus ~192 kbps of AAC audio.
        auto megabytes = (bitrate / 8.0 / 1'000'000.0) * 60.0 * factor + 1.4;
        auto perMinute = static_cast<int>(megabytes + 0.5);
        auto minutesPerGb = static_cast<int>(1024.0 / std::max(0.1, megabytes) + 0.5);

        wchar_t text[128]{};
        auto format = Tr(L"~%d MB per minute  (%d min = 1 GB)",
            L"~%d MB por minuto  (1 GB cada %d min)");
        swprintf_s(text, std::size(text), format.c_str(),
            perMinute, std::max(1, minutesPerGb));
        m_sizeHint.Text(winrt::hstring(text));
    }

    void MainWindow::ApplyProfile(int index)
    {
        Log(L"ApplyProfile: " + std::to_wstring(index));
        if (index < 0 || index > 2)
            return;

        if (index == 0)
        {
            m_settings->outputHeight = m_hardware.recommendedHeight;
            m_settings->fps = m_hardware.recommendedFps;
            m_settings->bitrate = m_hardware.recommendedBitrate;
        }
        else if (index == 1)
        {
            m_settings->outputHeight = 720;
            m_settings->fps = 10;
            m_settings->bitrate = 3'000'000;
        }
        else
        {
            m_settings->outputHeight = 1080;
            m_settings->fps = 30;
            m_settings->bitrate = 12'000'000;
        }

        m_settings->Save();
        SyncSettingsControls();
        RefreshResolutionOptions();
        SetStatus(Tr(L"Profile applied", L"Perfil aplicado"));
    }

    std::wstring MainWindow::RecommendedSummary() const
    {
        return Tr(L"Recommended for this PC: ", L"Recomendado para este PC: ") +
            std::to_wstring(m_hardware.recommendedHeight) + L"p - " +
            std::to_wstring(m_hardware.recommendedFps) + L" fps - " +
            std::to_wstring(m_hardware.recommendedBitrate / 1'000'000) + L" Mbps";
    }

    std::wstring MainWindow::RecommendationReason() const
    {
        auto result = Tr(L"Detected: ", L"Detectado: ") + m_hardware.cpuName + L" (" +
            std::to_wstring(m_hardware.physicalCores) + L"C/" +
            std::to_wstring(m_hardware.logicalCores) + L"T), " +
            std::to_wstring(m_hardware.ramGB) + L" GB RAM, " +
            m_hardware.GpuSummary() + L". ";

        if (m_hardware.logicalCores <= 4 ||
            (m_hardware.ramGB > 0 && m_hardware.ramGB <= 8))
        {
            result += Tr(
                L"With 4 threads or less, 720p/10 fps keeps capture and encoding light; "
                L"3 Mbps balances quality and file size.",
                L"Con 4 hilos o menos, 720p/10 fps mantiene ligeras la captura y la "
                L"codificacion; 3 Mbps equilibra calidad y tamano.");
        }
        else if (m_hardware.logicalCores <= 8)
        {
            result += Tr(
                L"With 4-8 threads, 720p/15 fps gives smoother motion while keeping "
                L"CPU moderate; 3 Mbps is a good balance.",
                L"Con 4-8 hilos, 720p/15 fps da movimiento mas fluido manteniendo el "
                L"CPU moderado; 3 Mbps es un buen equilibrio.");
        }
        else
        {
            result += Tr(
                L"With more than 8 threads, 1080p/30 fps and 12 Mbps provide high "
                L"quality without saturating the CPU.",
                L"Con mas de 8 hilos, 1080p/30 fps y 12 Mbps ofrecen alta calidad "
                L"sin saturar el CPU.");
        }

        return result;
    }

    void MainWindow::ChooseSource()
    {
        SourceInfo source;
        bool region = false;
        if (!SourcePicker::Pick(GetActiveWindow(), source, region))
            return;

        if (region)
        {
            SelectRegion();
            return;
        }

        m_sources.clear();
        m_sources.push_back(source);
        m_selected = 0;
        RefreshResolutionOptions();
        UpdateSourceLabel();
        m_window.Activate();
        if (!m_recording)
            StartPreview();
    }

    void MainWindow::UpdateSourceLabel()
    {
        if (!m_sourceLabel)
            return;
        if (m_selected >= 0 && m_selected < static_cast<int>(m_sources.size()))
        {
            auto text = m_sources[m_selected].title;
            if (!m_sources[m_selected].subtitle.empty())
                text += L"  -  " + m_sources[m_selected].subtitle;
            m_sourceLabel.Text(winrt::hstring(text));
            UpdatePreviewHeight();
        }
        else
        {
            m_sourceLabel.Text(winrt::hstring(
                Tr(L"No source selected", L"Ninguna fuente seleccionada")));
        }
    }

    void MainWindow::UpdatePreviewHeight()
    {
        if (!m_previewCard || !m_previewPanel)
            return;

        // Collapsed: the title row stays, the image is out of the layout.
        if (m_previewCollapsed)
            return;

        double aspect = 16.0 / 9.0;
        if (m_selected >= 0 && m_selected < static_cast<int>(m_sources.size()))
        {
            auto const& source = m_sources[m_selected];
            if (source.width > 0 && source.height > 0)
                aspect = static_cast<double>(source.width) / source.height;
        }

        // The card has 5 px of horizontal padding per side; sizing the panel
        // from that real width makes it match the source aspect, so the live
        // preview fills the section instead of showing black bars. The card
        // grows on its own to fit the title row and this panel.
        auto width = m_previewCard.ActualWidth();
        if (width <= 20)
            width = 438;
        auto target = std::round((width - 10.0) / aspect);
        target = std::clamp(target, 140.0, 400.0);
        auto current = m_previewPanel.Height();
        if (std::isnan(current) || std::abs(current - target) > 1.0)
            m_previewPanel.Height(target);
    }

    void MainWindow::RefreshResolutionOptions()
    {
        if (!m_resolutionBox)
            return;

        // The recording canvas is fixed to the screen resolution.
        int canvasWidth = 0;
        int canvasHeight = 0;
        if (m_selected >= 0 && m_selected < static_cast<int>(m_sources.size()))
        {
            auto canvas = CanvasSize(m_sources[m_selected]);
            canvasWidth = canvas.first;
            canvasHeight = canvas.second;
        }
        if (canvasWidth <= 0 || canvasHeight <= 0)
        {
            canvasWidth = GetSystemMetrics(SM_CXSCREEN);
            canvasHeight = GetSystemMetrics(SM_CYSCREEN);
        }
        if (canvasWidth <= 0 || canvasHeight <= 0)
        {
            canvasWidth = 1920;
            canvasHeight = 1080;
        }

        m_suppressSettings = true;
        m_resolutionBox.Items().Clear();
        m_resolutionHeights.clear();

        auto addOption = [this](std::wstring const& label, int height)
        {
            m_resolutionBox.Items().Append(box_value(winrt::hstring(label)));
            m_resolutionHeights.push_back(height);
        };

        // One single option: the fixed canvas (the screen resolution). The
        // selected window, tab or region is fitted inside it.
        auto canvasSize = FitSize(canvasWidth, canvasHeight, 0);
        addOption(
            Tr(L"Screen", L"Pantalla") + L" - " + std::to_wstring(canvasSize.first) +
                L" x " + std::to_wstring(canvasSize.second),
            0);

        m_settings->outputHeight = 0;
        m_settings->Save();
        m_resolutionBox.SelectedIndex(0);
        m_suppressSettings = false;
    }

    void MainWindow::OpenOutputFolder()
    {
        if (!m_settings || m_settings->outputDir.empty())
            return;

        std::error_code error;
        std::filesystem::create_directories(m_settings->outputDir, error);
        auto result = ShellExecuteW(
            nullptr, L"open", m_settings->outputDir.c_str(),
            nullptr, nullptr, SW_SHOWNORMAL);
        if (reinterpret_cast<INT_PTR>(result) <= 32)
            SetStatus(Tr(L"Could not open the folder", L"No se pudo abrir la carpeta"));
    }

    void MainWindow::LoadMicrophones()
    {
        m_micIds.clear();
        m_micBox.Items().Clear();

        m_micBox.Items().Append(box_value(winrt::hstring(
            Tr(L"Default microphone", L"Micr\u00f3fono predeterminado"))));
        m_micIds.push_back(L"default");

        // Only real microphone devices are listed: "microphone on/off" and
        // "computer audio" are their own check boxes in the AUDIO section.
        auto devices = WasapiCapture::EnumerateMicrophones();
        for (auto const& device : devices)
        {
            auto text = device.name;
            if (device.isDefault)
                text += Tr(L" (default)", L" (predeterminado)");
            m_micBox.Items().Append(box_value(winrt::hstring(text)));
            m_micIds.push_back(device.id);
        }

        auto found = std::find(m_micIds.begin(), m_micIds.end(), m_settings->audioSource);
        if (found == m_micIds.end())
            m_settings->audioSource = L"default";
        m_micBox.SelectedIndex(static_cast<int>(
            std::distance(m_micIds.begin(), std::find(m_micIds.begin(), m_micIds.end(),
                m_settings->audioSource))));
    }

    void MainWindow::StartPreview()
    {
        StopPreview();
        if (!m_isActive || m_recording || m_selected < 0 ||
            m_selected >= static_cast<int>(m_sources.size()))
            return;

        try
        {
            auto item = SourceEnumerator::CreateItem(m_sources[m_selected]);
            auto const& source = m_sources[m_selected];

            // The preview shows the same fixed canvas as the recording: the
            // screen resolution, with the source fitted inside it.
            auto canvas = CanvasSize(source);
            auto previewSize = FitSize(canvas.first, canvas.second, 720);

            m_previewScaler.reset();
            std::shared_ptr<TabCropTracker> tabCrop;
            if (source.kind == SourceKind::Region)
            {
                m_previewScaler = std::make_unique<FrameScaler>(
                    previewSize.first, previewSize.second);
                m_previewScaler->SetSourceRect(
                    source.cropX, source.cropY, source.cropW, source.cropH);
            }
            else if (source.kind == SourceKind::Tab && source.hwnd)
            {
                // Preview exactly what will be recorded: the page content,
                // without the browser UI, following the window size.
                auto crop = SourceEnumerator::TabContentRect(source);
                auto cropWidth = crop.right - crop.left;
                auto cropHeight = crop.bottom - crop.top;
                if (cropWidth >= 32 && cropHeight >= 32)
                {
                    m_previewScaler = std::make_unique<FrameScaler>(
                        previewSize.first, previewSize.second);
                    m_previewScaler->SetSourceRect(
                        crop.left, crop.top, cropWidth, cropHeight);

                    tabCrop = std::make_shared<TabCropTracker>();
                    RECT client{};
                    if (GetClientRect(source.hwnd, &client))
                    {
                        tabCrop->left = std::max(0L, crop.left);
                        tabCrop->top = std::max(0L, crop.top);
                        tabCrop->right = std::max(0L, client.right - crop.right);
                        tabCrop->bottom = std::max(0L, client.bottom - crop.bottom);
                    }
                }
                else
                {
                    m_previewScaler = std::make_unique<FrameScaler>(
                        previewSize.first, previewSize.second);
                }
            }
            else if (source.kind == SourceKind::Window)
            {
                m_previewScaler = std::make_unique<FrameScaler>(
                    previewSize.first, previewSize.second);
            }

            // The label always reflects the fixed canvas resolution.
            if (m_selected >= 0 && m_selected < static_cast<int>(m_sources.size()) &&
                (m_sources[m_selected].width != canvas.first ||
                 m_sources[m_selected].height != canvas.second))
            {
                m_sources[m_selected].width = canvas.first;
                m_sources[m_selected].height = canvas.second;
                RefreshResolutionOptions();
                UpdateSourceLabel();
            }

            m_previewCapture = std::make_unique<WgcCapture>(
                item,
                m_settings->captureCursor,
                200,
                [this, tabCrop](com_ptr<ID3D11Texture2D> const& texture, int64_t)
                {
                    if (!m_preview)
                        return;
                    auto frame = texture.get();
                    if (m_previewScaler)
                    {
                        if (tabCrop)
                        {
                            D3D11_TEXTURE2D_DESC description{};
                            texture->GetDesc(&description);
                            tabCrop->Update(*m_previewScaler,
                                static_cast<int>(description.Width),
                                static_cast<int>(description.Height));
                        }
                        frame = m_previewScaler->Scale(frame);
                    }

                    m_preview->CopyFrame(frame);
                    m_window.DispatcherQueue().TryEnqueue([this]
                    {
                        if (m_preview)
                            m_preview->Render();
                    });
                });
            m_previewCapture->Start();
            m_previewMessage.Visibility(Visibility::Collapsed);
            SetStatus(Tr(L"Live preview", L"Vista previa"));
        }
        catch (...)
        {
            m_previewMessage.Text(Tr(L"Preview unavailable", L"Vista previa no disponible"));
            m_previewMessage.Visibility(Visibility::Visible);
            SetStatus(Tr(L"Preview unavailable", L"Vista previa no disponible"));
        }
    }

    void MainWindow::StopPreview()
    {
        m_previewCapture.reset();
        m_previewScaler.reset();
        if (m_preview)
            m_preview->ReleaseFrame();
        if (m_previewMessage)
        {
            m_previewMessage.Text(Tr(L"Select a source", L"Selecciona una fuente"));
            m_previewMessage.Visibility(Visibility::Visible);
        }
        TrimMemory();
    }

    void MainWindow::UpdateOutputLabel()
    {
        m_outputText.Text(winrt::hstring(m_settings->outputDir));
        ToolTipService::SetToolTip(m_outputText, box_value(winrt::hstring(m_settings->outputDir)));
    }

    winrt::fire_and_forget MainWindow::ShowSettings()
    {
        try
        {
        Log(L"Settings: opening");
        int sourceWidth = 0;
        int sourceHeight = 0;
        std::wstring sourceName = Tr(L"Current screen", L"Pantalla actual");

        if (m_selected >= 0 && m_selected < static_cast<int>(m_sources.size()))
        {
            auto const& source = m_sources[m_selected];
            sourceName = source.title;
            sourceWidth = source.width;
            sourceHeight = source.height;
        }

        if (sourceWidth <= 0 || sourceHeight <= 0)
        {
            sourceWidth = GetSystemMetrics(SM_CXSCREEN);
            sourceHeight = GetSystemMetrics(SM_CYSCREEN);
        }
        if (sourceWidth <= 0 || sourceHeight <= 0)
        {
            sourceWidth = 1920;
            sourceHeight = 1080;
        }

        auto pendingDir = std::make_shared<std::wstring>(m_settings->outputDir);

        auto dialog = ContentDialog();
        dialog.XamlRoot(m_window.Content().XamlRoot());
        dialog.Title(box_value(winrt::hstring(Tr(L"Settings", L"Ajustes"))));
        dialog.PrimaryButtonText(winrt::hstring(Tr(L"Save", L"Guardar")));
        dialog.CloseButtonText(winrt::hstring(Tr(L"Cancel", L"Cancelar")));
        dialog.DefaultButton(ContentDialogButton::Primary);

        auto panel = StackPanel();
        panel.Spacing(10);
        panel.Width(440);

        auto sourceLabel = Label(
            Tr(L"Source: ", L"Fuente: ") + sourceName + L"  (" +
                std::to_wstring(sourceWidth) + L" x " + std::to_wstring(sourceHeight) + L")",
            11, Brush(245, 245, 247));
        sourceLabel.TextWrapping(TextWrapping::Wrap);
        panel.Children().Append(sourceLabel);

        auto resolutionLabel = Label(
            Tr(L"Recording resolution", L"Resoluci\u00f3n de grabaci\u00f3n"),
            11, Brush(152, 152, 160));
        panel.Children().Append(resolutionLabel);

        auto resolution = ComboBox();
        resolution.HorizontalAlignment(HorizontalAlignment::Stretch);
        std::vector<int> heights;
        auto addResolution = [&](std::wstring const& label, int height)
        {
            resolution.Items().Append(box_value(winrt::hstring(label)));
            heights.push_back(height);
        };

        auto sourceSize = FitSize(sourceWidth, sourceHeight, 0);
        addResolution(
            Tr(L"Source", L"Origen") + L" - " + std::to_wstring(sourceSize.first) +
                L" x " + std::to_wstring(sourceSize.second),
            0);

        resolution.SelectedIndex(0);
        panel.Children().Append(resolution);

        auto fpsLabel = Label(Tr(L"Frame rate", L"Fotogramas por segundo"), 12, Brush(152, 152, 160));
        panel.Children().Append(fpsLabel);

        auto fpsCombo = ComboBox();
        fpsCombo.HorizontalAlignment(HorizontalAlignment::Stretch);
        int const fpsValues[] = { 5, 10, 15, 30, 60 };
        for (int fps : fpsValues)
            fpsCombo.Items().Append(box_value(winrt::hstring(
                std::to_wstring(fps) + L" fps")));

        int fpsSelected = 0;
        for (int i = 0; i < static_cast<int>(std::size(fpsValues)); ++i)
        {
            if (fpsValues[i] == m_settings->fps)
            {
                fpsSelected = i;
                break;
            }
        }
        fpsCombo.SelectedIndex(fpsSelected);
        panel.Children().Append(fpsCombo);

        auto languageLabel = Label(Tr(L"Language", L"Idioma"), 12, Brush(152, 152, 160));
        panel.Children().Append(languageLabel);

        auto languageCombo = ComboBox();
        languageCombo.HorizontalAlignment(HorizontalAlignment::Stretch);
        languageCombo.Items().Append(box_value(L"English"));
        languageCombo.Items().Append(box_value(L"Espa\u00f1ol"));
        languageCombo.SelectedIndex(m_settings->language == L"es" ? 1 : 0);
        panel.Children().Append(languageCombo);

        auto folderLabel = Label(Tr(L"Save folder", L"Carpeta de guardado"), 12, Brush(152, 152, 160));
        panel.Children().Append(folderLabel);

        auto folderRow = Grid();
        folderRow.ColumnDefinitions().Append(Col(GridLength{ 1, GridUnitType::Star }));
        folderRow.ColumnDefinitions().Append(Col(GridLength{ 1, GridUnitType::Auto }));

        auto folderText = Label(*pendingDir, 12, Brush(245, 245, 247));
        folderText.TextTrimming(TextTrimming::CharacterEllipsis);
        folderText.VerticalAlignment(VerticalAlignment::Center);
        folderRow.Children().Append(folderText);

        auto change = Button();
        change.Content(box_value(winrt::hstring(Tr(L"Change...", L"Cambiar..."))));
        change.Margin(Thickness{ 8, 0, 0, 0 });
        change.Click([pendingDir, folderText](auto const&, RoutedEventArgs const&)
        {
            std::wstring chosen;
            if (!PickFolder(*pendingDir, chosen))
                return;
            *pendingDir = chosen;
            folderText.Text(winrt::hstring(chosen));
        });
        Grid::SetColumn(change, 1);
        folderRow.Children().Append(change);
        panel.Children().Append(folderRow);

        auto ask = CheckBox();
        ask.Content(box_value(winrt::hstring(
            Tr(L"Ask for filename before saving", L"Preguntar el nombre antes de guardar"))));
        ask.IsChecked(m_settings->askFileName);
        panel.Children().Append(ask);

        auto updates = CheckBox();
        updates.Content(box_value(winrt::hstring(
            Tr(L"Check for updates automatically", L"Buscar actualizaciones automaticamente"))));
        updates.IsChecked(m_settings->checkForUpdates);
        panel.Children().Append(updates);

        auto systemAudio = CheckBox();
        systemAudio.Content(box_value(winrt::hstring(
            Tr(L"Record computer audio (system audio)", L"Grabar audio del ordenador"))));
        systemAudio.IsChecked(m_settings->systemAudio);
        panel.Children().Append(systemAudio);

        auto hint = Label(
            Tr(L"Videos always use the screen resolution as canvas; the selected "
               L"window, tab or region is fitted inside it. The filename prompt "
               L"appears when you stop recording. Language changes apply after restart.",
               L"Los videos usan siempre la resolución de la pantalla como lienzo; la "
               L"ventana, pestaña o región elegida se ajusta dentro. El nombre se pide "
               L"al detener la grabación. El idioma se aplica al reiniciar."),
            10.5, Brush(152, 152, 160));
        hint.TextWrapping(TextWrapping::Wrap);
        panel.Children().Append(hint);

        dialog.Content(panel);
        auto result = co_await dialog.ShowAsync();
        Log(L"Settings: dialog closed");
        if (result != ContentDialogResult::Primary)
            co_return;

        auto index = resolution.SelectedIndex();
        if (index >= 0 && index < static_cast<int>(heights.size()))
            m_settings->outputHeight = heights[index];

        auto fpsIndex = fpsCombo.SelectedIndex();
        if (fpsIndex >= 0 && fpsIndex < static_cast<int>(std::size(fpsValues)))
            m_settings->fps = fpsValues[fpsIndex];

        auto oldLanguage = m_settings->language;
        m_settings->language = languageCombo.SelectedIndex() == 1 ? L"es" : L"en";

        m_settings->outputDir = *pendingDir;
        auto checked = ask.IsChecked();
        m_settings->askFileName = checked ? checked.Value() : false;
        auto systemChecked = systemAudio.IsChecked();
        m_settings->systemAudio = systemChecked ? systemChecked.Value() : false;
        auto updatesChecked = updates.IsChecked();
        m_settings->checkForUpdates = updatesChecked ? updatesChecked.Value() : false;
        m_settings->Save();
        UpdateOutputLabel();
        if (m_settings->language != oldLanguage)
            SetStatus(Tr(L"Restart to apply language", L"Reinicia para aplicar el idioma"));
        else
            SetStatus(Tr(L"Settings saved", L"Ajustes guardados"));
        }
        catch (winrt::hresult_error const& ex)
        {
            Log(L"Settings error: " + std::wstring(ex.message().c_str()));
            SetStatus(Tr(L"Settings error", L"Error de ajustes"));
        }
        catch (std::exception const& ex)
        {
            Log(L"Settings error: " + std::wstring(winrt::to_hstring(ex.what()).c_str()));
            SetStatus(Tr(L"Settings error", L"Error de ajustes"));
        }
        catch (...)
        {
            Log(L"Settings error: unknown");
            SetStatus(Tr(L"Settings error", L"Error de ajustes"));
        }
    }

    winrt::fire_and_forget MainWindow::ShowInfo()
    {
        try
        {
            auto dialog = ContentDialog();
            dialog.XamlRoot(m_window.Content().XamlRoot());
            dialog.Title(box_value(winrt::hstring(Tr(L"About recrec", L"Acerca de recrec"))));
            dialog.CloseButtonText(winrt::hstring(Tr(L"Close", L"Cerrar")));

            auto panel = StackPanel();
            panel.Spacing(6);
            panel.Width(470);

            auto add = [&](std::wstring const& text, double size, bool bold)
            {
                auto block = Label(text, size, Brush(245, 245, 247));
                block.TextWrapping(TextWrapping::Wrap);
                if (bold)
                    block.FontWeight(winrt::Windows::UI::Text::FontWeights::SemiBold());
                panel.Children().Append(block);
            };

            add(L"recrec " + Updater::CurrentVersion(), 18, true);

            add(Tr(L"This PC", L"Este equipo"), 14, true);
            add(L"CPU: " + m_hardware.cpuName + L" (" +
                std::to_wstring(m_hardware.physicalCores) + L"C/" +
                std::to_wstring(m_hardware.logicalCores) + L"T)", 10, false);
            add(L"RAM: " + std::to_wstring(m_hardware.ramGB) + L" GB", 10, false);
            add(L"GPU: " + m_hardware.GpuSummary(), 10, false);
            add(RecommendedSummary(), 11, true);
            add(RecommendationReason(), 10, false);
            add(L"", 4, false);

            add(L"C++20 - WinUI 3 - Windows App SDK 1.7", 11, false);
            add(L"Windows Graphics Capture - Direct3D 11", 11, false);
            add(Tr(L"WASAPI microphone + system loopback", L"Micrófono WASAPI + audio del sistema"), 11, false);
            add(L"Media Foundation H.264 + AAC MP4", 11, false);
            add(Tr(L"Hardware encoding: Intel Quick Sync / NVIDIA NVENC / AMD AMF when available",
                   L"Codificaci\u00f3n por hardware: Intel Quick Sync / NVIDIA NVENC / AMD AMF cuando est\u00e9 disponible"),
                10, false);
            add(Tr(L"JSON settings - CMake - Git", L"Ajustes JSON - CMake - Git"), 10, false);
            add(Tr(L"Version ", L"Versi\u00f3n ") + Updater::CurrentVersion(), 10, false);

            dialog.Content(panel);
            co_await dialog.ShowAsync();
        }
        catch (winrt::hresult_error const& ex)
        {
            Log(L"Info error: " + std::wstring(ex.message().c_str()));
        }
        catch (...)
        {
            Log(L"Info error: unknown");
        }
    }

    void MainWindow::ToggleRecording()
    {
        if (m_countdownActive)
        {
            CancelCountdown();
            return;
        }

        if (m_recording)
        {
            StopRecording(true);
            return;
        }

        if (m_selected < 0 || m_selected >= static_cast<int>(m_sources.size()))
        {
            SetStatus(Tr(L"Select a source first", L"Selecciona una fuente primero"));
            return;
        }

        if (m_settings->countdownSeconds > 0)
        {
            StartCountdown();
            return;
        }

        BeginRecording();
    }

    void MainWindow::BeginRecording()
    {
        StopPreview();
        std::wstring error;
        auto started = false;
        Log(L"UI: starting recording");
        m_lastRecordingPreview = 0;
        m_recordingFolder.clear();
        m_defaultFinalPath.clear();
        m_screenshotIndex = 1;
        if (m_controller)
        {
            m_controller->SetUnexpectedStopHandler([this](std::wstring const& reason)
            {
                auto reasonCopy = reason;
                m_window.DispatcherQueue().TryEnqueue([this, reasonCopy]
                {
                    if (!m_recording || m_shuttingDown)
                        return;

                    auto message = Tr(
                        L"Recording stopped unexpectedly. The video was saved.\n\n",
                        L"La grabación se detuvo inesperadamente. El video se guardó.\n\n");
                    message += reasonCopy;
                    StopRecording(false);
                    MessageBoxW(nullptr, message.c_str(), L"recrec",
                        MB_OK | MB_ICONWARNING);
                });
            });

            started = m_controller->Start(
                m_sources[m_selected],
                {},
                error);
        }
        Log(started ? L"UI: recording started" : L"UI: recording failed: " + error);

        if (!started)
        {
            SetStatus(error.empty() ? Tr(L"Recording failed", L"Error al grabar") : error);
            StartPreview();
            return;
        }

        m_recording = true;
        m_started = std::chrono::steady_clock::now();
        m_paused = false;
        m_micEnabled = true;
        m_systemEnabled = m_settings->systemAudio;
        m_screenshotIndex = 1;
        if (m_controller)
        {
            if (m_controller->UsingTemporaryOutput())
            {
                if (m_selected >= 0 &&
                    m_selected < static_cast<int>(m_sources.size()))
                {
                    m_defaultFinalPath = RecordingController::BuildOutputPath(
                        *m_settings, m_sources[m_selected]);
                }
                else
                {
                    auto folder = std::filesystem::path(m_settings->outputDir) /
                        L"recording";
                    std::error_code folderError;
                    std::filesystem::create_directories(folder, folderError);
                    m_defaultFinalPath =
                        (folder / L"recording.mp4").wstring();
                }
                m_recordingFolder = std::filesystem::path(m_defaultFinalPath)
                    .parent_path().wstring();
            }
            else
            {
                m_defaultFinalPath = m_controller->OutputPath();
                m_recordingFolder = std::filesystem::path(m_defaultFinalPath)
                    .parent_path().wstring();
            }
        }
        m_pausedTotal = std::chrono::steady_clock::duration{};
        if (m_previewCard)
        {
            m_previewCard.BorderBrush(Brush(239, 68, 68));
            m_previewCard.BorderThickness(Thickness{ 2, 2, 2, 2 });
        }
        if (m_settings->showHud)
            ShowHud();
        m_previewMessage.Visibility(Visibility::Collapsed);
        SetRecordButtonState(true, Tr(L"Stop recording", L"Detener grabaci\u00f3n"));
        m_timer.Start();
        SetStatus(Tr(L"Recording  00:00", L"Grabando  00:00"), true);
    }

    void MainWindow::SetRecordButtonState(bool recording, std::wstring const& label)
    {
        if (!m_startButton)
            return;

        auto base = recording ? Brush(220, 38, 38) : Brush(34, 197, 94);
        auto hover = recording ? Brush(239, 68, 68) : Brush(45, 212, 105);
        auto pressed = recording ? Brush(185, 28, 28) : Brush(25, 168, 78);

        if (m_chooseSourceButton)
            m_chooseSourceButton.IsEnabled(!recording);
        if (m_sourceList)
            m_sourceList.IsEnabled(!recording);

        auto accessibleName = recording
            ? label
            : Tr(L"Start recording", L"Iniciar grabaci\u00f3n");
        winrt::Microsoft::UI::Xaml::Automation::AutomationProperties::SetName(
            m_startButton, winrt::hstring(accessibleName));
        m_startButton.Background(base);
        m_startButton.Resources().Insert(box_value(L"ButtonBackgroundPointerOver"), hover);
        m_startButton.Resources().Insert(box_value(L"ButtonBackgroundPressed"), pressed);
        m_startButton.Foreground(Brush(255, 255, 255));
        if (m_startText)
            m_startText.Text(winrt::hstring(label));
        if (m_startGlyphRing)
        {
            auto radius = recording ? 2.0 : 6.5;
            m_startGlyphRing.CornerRadius(CornerRadius{ radius, radius, radius, radius });
            m_startGlyphRing.Background(Brush(255, 255, 255));
        }
    }

    void MainWindow::OnRecordingTick()
    {
        if (!m_recording)
            return;

        // Telemetry: a heartbeat in the log so a future stall can be diagnosed.
        auto now = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count();
        if (now - m_lastLogTick >= 5000 && m_controller)
        {
            m_lastLogTick = now;
            auto since = m_controller->MillisecondsSinceLastFrame();
            auto seconds = std::chrono::duration_cast<std::chrono::seconds>(
                std::chrono::steady_clock::now() - m_started).count();
            Log(L"REC: " + std::to_wstring(seconds) + L"s frames=" +
                std::to_wstring(m_controller->FramesWritten()) +
                L" lastFrame=" + std::to_wstring(since) + L"ms" +
                (m_paused ? L" paused" : L"") +
                (m_systemEnabled ? L" sys=on" : L" sys=off") +
                (m_micEnabled ? L" mic=on" : L" mic=off"));

            if (!m_paused && since > 8000)
                Log(L"WATCHDOG: no frames for " + std::to_wstring(since) + L"ms");
        }

        // A stall must be visible, not only in the log: if nothing has been
        // encoded for 8 s the user is told here, including what is still
        // safe (the audio keeps recording and stopping saves the file).
        if (!m_paused && m_controller &&
            m_controller->MillisecondsSinceLastFrame() > 8000)
        {
            if (!m_stalled)
            {
                m_stalled = true;
                Log(L"WATCHDOG: showing the stall warning");
            }
            auto stalledSeconds = m_controller->MillisecondsSinceLastFrame() / 1000;
            SetStatus(Tr(L"⚠ Stalled ", L"⚠ Atascada ") +
                std::to_wstring(stalledSeconds) +
                Tr(L"s - no new frames (", L"s - sin fotogramas nuevos (") +
                std::to_wstring(m_controller->FramesWritten()) +
                Tr(L" saved). Audio keeps recording; stop to keep what is captured.",
                    L" guardados). El audio sigue grabando; detén para conservarlo."));
            m_statusText.Foreground(Brush(250, 204, 21));
            return;
        }

        if (m_stalled)
        {
            m_stalled = false;
            Log(L"WATCHDOG: frames resumed");
            SetStatus(Tr(L"Recovered - the recording continues",
                L"Recuperada - la grabación continúa"));
        }

        if (m_paused)
        {
            SetStatus(Tr(L"Paused  ", L"En pausa  ") +
                ElapsedText(std::chrono::steady_clock::now() - m_started - m_pausedTotal -
                    (std::chrono::steady_clock::now() - m_pauseBegan)), true);
            return;
        }

        SetStatus(Tr(L"Recording  ", L"Grabando  ") +
            ElapsedText(std::chrono::steady_clock::now() - m_started - m_pausedTotal), true);
    }

    void MainWindow::StartCountdown()
    {
        m_countdownRemaining = std::clamp(m_settings->countdownSeconds, 1, 60);
        m_countdownActive = true;
        m_countdownText.Text(winrt::hstring(std::to_wstring(m_countdownRemaining)));
        m_countdownText.Visibility(Visibility::Visible);
        SetRecordButtonState(true, Tr(L"Cancel", L"Cancelar"));
        SetStatus(Tr(L"Starting in ", L"Empieza en ") +
            std::to_wstring(m_countdownRemaining) + L"...");
        m_countdownTimer.Start();
    }

    void MainWindow::OnCountdownTick()
    {
        if (!m_countdownActive)
            return;

        --m_countdownRemaining;
        if (m_countdownRemaining <= 0)
        {
            m_countdownTimer.Stop();
            m_countdownActive = false;
            m_countdownText.Visibility(Visibility::Collapsed);
            BeginRecording();
            return;
        }

        m_countdownText.Text(winrt::hstring(std::to_wstring(m_countdownRemaining)));
        SetStatus(Tr(L"Starting in ", L"Empieza en ") +
            std::to_wstring(m_countdownRemaining) + L"...");
    }

    void MainWindow::CancelCountdown()
    {
        m_countdownTimer.Stop();
        m_countdownActive = false;
        m_countdownText.Visibility(Visibility::Collapsed);
        SetRecordButtonState(false, Tr(L"Record video", L"Grabar v\u00eddeo"));
        SetStatus(Tr(L"Ready", L"Listo"));
    }

    void MainWindow::ShowHud()
    {
        if (!m_settings->showHud || m_hud || !m_recording)
            return;

        m_hud = std::make_unique<HudWindow>(
            m_settings,
            [this]
            {
                auto elapsed = std::chrono::steady_clock::now() - m_started - m_pausedTotal;
                if (m_paused)
                    elapsed -= std::chrono::steady_clock::now() - m_pauseBegan;
                return ElapsedText(elapsed);
            },
            [this]
            {
                m_window.DispatcherQueue().TryEnqueue([this]
                {
                    StopRecording(true);
                });
            },
            [this]
            {
                return TogglePause();
            },
            [this]
            {
                return ToggleMicrophone();
            },
            [this]
            {
                return ToggleSystemAudio();
            },
            [this]
            {
                CaptureScreenshot();
            },
            [this]
            {
                return m_paused;
            },
            [this]
            {
                return m_micEnabled;
            },
            [this]
            {
                return m_systemEnabled;
            },
            [this]
            {
                return m_controller ? m_controller->MicrophoneLevel() : 0.0f;
            },
            [this]
            {
                return m_controller ? m_controller->SystemLevel() : 0.0f;
            });
        m_hud->Show();
    }

    void MainWindow::CaptureScreenshot()
    {
        if (!m_recording || !m_controller)
            return;

        if (m_recordingFolder.empty())
        {
            auto output = m_controller->OutputPath();
            if (!output.empty())
                m_recordingFolder = std::filesystem::path(output)
                    .parent_path().wstring();
        }
        if (m_recordingFolder.empty())
            return;

        std::error_code folderError;
        std::filesystem::create_directories(m_recordingFolder, folderError);

        RECT capture{};
        if (m_selected >= 0 &&
            m_selected < static_cast<int>(m_sources.size()))
        {
            auto const& source = m_sources[m_selected];
            if ((source.kind == SourceKind::Display ||
                    source.kind == SourceKind::Region) &&
                source.monitor)
            {
                MONITORINFO info{};
                info.cbSize = sizeof(info);
                if (GetMonitorInfoW(source.monitor, &info))
                {
                    capture = info.rcMonitor;
                    if (source.kind == SourceKind::Region)
                    {
                        capture.left = info.rcMonitor.left + source.cropX;
                        capture.top = info.rcMonitor.top + source.cropY;
                        capture.right = capture.left + source.cropW;
                        capture.bottom = capture.top + source.cropH;
                    }
                }
            }
            else if (source.hwnd)
            {
                GetWindowRect(source.hwnd, &capture);
                if (source.kind == SourceKind::Tab &&
                    source.cropW > 0 && source.cropH > 0)
                {
                    capture.left += source.cropX;
                    capture.top += source.cropY;
                    capture.right = capture.left + source.cropW;
                    capture.bottom = capture.top + source.cropH;
                }
            }
        }

        if (capture.right <= capture.left ||
            capture.bottom <= capture.top)
        {
            capture.left = GetSystemMetrics(SM_XVIRTUALSCREEN);
            capture.top = GetSystemMetrics(SM_YVIRTUALSCREEN);
            capture.right = capture.left + GetSystemMetrics(SM_CXVIRTUALSCREEN);
            capture.bottom = capture.top + GetSystemMetrics(SM_CYVIRTUALSCREEN);
        }

        auto width = capture.right - capture.left;
        auto height = capture.bottom - capture.top;
        if (width <= 0 || height <= 0)
            return;

        // The HUD is a layered window; hide it so it is not in the picture.
        auto hud = m_hud ? m_hud->Handle() : nullptr;
        if (hud)
            ShowWindow(hud, SW_HIDE);
        std::this_thread::sleep_for(std::chrono::milliseconds(80));

        auto screenDc = GetDC(nullptr);
        auto memoryDc = CreateCompatibleDC(screenDc);
        auto bitmap = CreateCompatibleBitmap(screenDc, width, height);
        auto old = SelectObject(memoryDc, bitmap);
        auto copied = BitBlt(memoryDc, 0, 0, width, height, screenDc,
            capture.left, capture.top, SRCCOPY | CAPTUREBLT);
        SelectObject(memoryDc, old);
        DeleteDC(memoryDc);
        ReleaseDC(nullptr, screenDc);

        if (hud)
            ShowWindow(hud, SW_SHOWNOACTIVATE);

        if (!copied)
        {
            DeleteObject(bitmap);
            SetStatus(Tr(L"Could not capture the screen",
                L"No se pudo capturar la pantalla"));
            return;
        }

        wchar_t name[64]{};
        swprintf_s(name, L"screenshot-%03d.png", m_screenshotIndex++);
        auto target = (std::filesystem::path(m_recordingFolder) / name)
            .wstring();
        std::wstring error;
        auto saved = SaveHBitmapAsPng(bitmap, target, error);
        DeleteObject(bitmap);
        if (!saved)
        {
            SetStatus(Tr(L"Screenshot failed: ", L"Error al capturar: ") +
                error);
            Log(L"Screenshot: " + error);
            return;
        }

        SetStatus(Tr(L"Screenshot saved", L"Captura guardada"));
        Log(L"Screenshot: saved " + target);
    }

    bool MainWindow::TogglePause()
    {
        if (!m_recording || !m_controller)
            return false;

        m_paused = !m_paused;
        if (m_paused)
        {
            m_pauseBegan = std::chrono::steady_clock::now();
            m_controller->SetPaused(true);
            SetStatus(Tr(L"Paused", L"En pausa"));
        }
        else
        {
            m_pausedTotal += std::chrono::steady_clock::now() - m_pauseBegan;
            m_controller->SetPaused(false);
            SetStatus(Tr(L"Recording  ", L"Grabando  ") +
                ElapsedText(std::chrono::steady_clock::now() - m_started - m_pausedTotal), true);
        }
        return m_paused;
    }

    bool MainWindow::ToggleMicrophone()
    {
        if (m_controller && m_recording)
            m_micEnabled = m_controller->ToggleMicrophone();
        else
            m_micEnabled = !m_micEnabled;
        SetStatus(m_micEnabled
            ? Tr(L"Microphone on", L"Micrófono activado")
            : Tr(L"Microphone off", L"Micrófono desactivado"));
        return m_micEnabled;
    }

    bool MainWindow::ToggleSystemAudio()
    {
        if (m_controller && m_recording)
            m_systemEnabled = m_controller->ToggleSystemAudio();
        else
            m_systemEnabled = !m_systemEnabled;

        SetStatus(m_systemEnabled
            ? Tr(L"System audio on", L"Audio del sistema activado")
            : Tr(L"System audio off", L"Audio del sistema desactivado"));
        return m_systemEnabled;
    }

    void MainWindow::PromptTranscribeRecording(std::wstring const& path)
    {
        // Hex detects the spoken language; no language prompt is needed.
        if (!FindTranscriptionEngine().IsReady())
        {
            RevealInExplorer(path);
            return;
        }
        StartTranscription(path);
    }

    void MainWindow::TranscribeAudioFile()
    {
        std::wstring file;
        if (!PickAudioFile(file))
            return;
        StartTranscription(file);
    }

    void MainWindow::StartTranscription(std::wstring const& file)
    {
        auto engine = FindTranscriptionEngine();
        if (!engine.IsReady())
        {
            auto message = Tr(
                L"Local transcription uses Hex.\n\n"
                L"Install Hex from https://anoma.ly/hex and try again.\n\n"
                L"Hex runs the speech model locally; RECREC does not upload the audio.",
                L"La transcripción local usa Hex.\n\n"
                L"Instala Hex desde https://anoma.ly/hex y vuelve a intentarlo.\n\n"
                L"Hex ejecuta el modelo de voz localmente; RECREC no sube el audio.");
            MessageBoxW(nullptr, message.c_str(), L"recrec",
                MB_OK | MB_ICONINFORMATION);
            ShellExecuteW(nullptr, L"open", L"https://anoma.ly/hex",
                nullptr, nullptr, SW_SHOWNORMAL);
            return;
        }
        // Every recording lives in its own folder; keep the text and the
        // word-timed JSON next to the video.
        auto outputFolder = std::filesystem::path(file).parent_path().wstring();
        if (outputFolder.empty())
            outputFolder = m_settings->outputDir;

        if (m_transcribeButton)
            m_transcribeButton.IsEnabled(false);
        SetStatus(Tr(L"Detecting language and transcribing...",
            L"Detectando el idioma y transcribiendo..."));

        ShowBusy(Tr(L"Detecting language and transcribing...",
            L"Detectando el idioma y transcribiendo..."));

        auto queue = m_window.DispatcherQueue();
        std::thread([this, engine, file, outputFolder, queue]()
        {
            std::wstring textPath;
            std::wstring jsonPath;
            std::wstring error;
            auto ok = TranscribeFile(engine, file, outputFolder,
                [this, queue](std::wstring const& step)
                {
                    queue.TryEnqueue([this, step]()
                    {
                        if (!m_shuttingDown)
                            ShowBusy(step);
                    });
                },
                textPath, jsonPath, error);
            queue.TryEnqueue([this, file, ok, textPath, jsonPath, error]()
            {
                if (m_transcribeButton)
                    m_transcribeButton.IsEnabled(true);
                HideBusy();
                if (!ok)
                {
                    UploadTranscriptionFailureFor(file, error);
                    SetStatus(Tr(L"Transcription failed", L"Fallo al transcribir"));
                    auto message = Tr(
                        L"Transcription failed:\n\n",
                        L"Fallo al transcribir:\n\n") + error;
                    MessageBoxW(nullptr, message.c_str(), L"recrec",
                        MB_OK | MB_ICONWARNING);
                    return;
                }

                m_pendingTranscriptionFailures.erase(file);
                SetStatus(Tr(L"Transcription saved: ",
                    L"Transcripción guardada: ") +
                    std::filesystem::path(textPath).filename().wstring());
                m_pendingTranscripts[file] = jsonPath;
                UploadTranscriptFor(file);
                auto message = Tr(
                    L"Transcription saved with word timestamps.\n\nText:\n",
                    L"Transcripción guardada con tiempos por palabra.\n\nTexto:\n") +
                    textPath + L"\n\nJSON:\n" + jsonPath;
                MessageBoxW(nullptr, message.c_str(), L"recrec",
                    MB_OK | MB_ICONINFORMATION);
                auto folder = std::filesystem::path(textPath).parent_path().wstring();
                ShellExecuteW(nullptr, L"open", folder.c_str(),
                    nullptr, nullptr, SW_SHOWNORMAL);
            });
        }).detach();
    }

    void MainWindow::HideHud()
    {
        if (!m_hud)
            return;
        m_hud->Close();
        m_hud.reset();
    }

    void MainWindow::StartWebcam()
    {
        if (m_webcam)
            return;

        auto overlay = std::make_unique<WebcamOverlay>(m_settings);
        std::wstring error;
        if (!overlay->Start(error))
        {
            Log(L"Webcam start error: " + error);
            m_settings->webcamEnabled = false;
            m_settings->Save();
            if (m_webcamBox)
                m_webcamBox.IsChecked(false);
            SetStatus(error.empty()
                ? Tr(L"Webcam unavailable", L"Cámara no disponible")
                : error);
            return;
        }

        m_webcam = std::move(overlay);
        SetStatus(Tr(L"Webcam on", L"Cámara activada"));
    }

    void MainWindow::StopWebcam()
    {
        if (!m_webcam)
            return;
        m_webcam->Stop();
        m_webcam.reset();
    }

    void MainWindow::StopRecording(bool allowPrompt)
    {
        if (m_countdownActive)
            CancelCountdown();

        if (!m_recording || !m_controller)
            return;

        if (m_saving)
            return; // a save is already finishing (or stuck in the background)

        // The visible part of stopping happens immediately: the UI must be
        // correct even if the encoder below takes a long time to hand the
        // file back.
        HideHud();
        m_paused = false;
        m_stalled = false;
        if (m_controller)
            m_controller->SetPaused(false);
        if (m_previewCard)
        {
            m_previewCard.BorderBrush(Brush(41, 41, 46));
            m_previewCard.BorderThickness(Thickness{ 1, 1, 1, 1 });
        }
        m_recording = false;
        m_timer.Stop();
        SetRecordButtonState(false, Tr(L"Record video", L"Grabar v\u00eddeo"));

        // Where the file ends up. With "ask for a name" the picker runs now,
        // on the UI thread, before any blocking work starts.
        auto finalPath = m_controller->OutputPath();
        if (m_controller->UsingTemporaryOutput())
        {
            std::wstring defaultPath = m_defaultFinalPath;
            if (defaultPath.empty())
            {
                if (m_selected >= 0 &&
                    m_selected < static_cast<int>(m_sources.size()))
                {
                    defaultPath = RecordingController::BuildOutputPath(
                        *m_settings, m_sources[m_selected]);
                }
                else
                {
                    defaultPath = (std::filesystem::path(m_settings->outputDir) /
                        L"recording.mp4").wstring();
                }
            }

            finalPath = defaultPath;
            Log(L"Stop: asking for filename");
            if (allowPrompt && m_settings->askFileName && !m_shuttingDown)
            {
                std::wstring chosen;
                if (PickSaveFile(defaultPath, chosen))
                    finalPath = chosen;
            }
        }
        m_savePath = finalPath.empty() ? m_controller->OutputPath() : finalPath;
        m_saveFragmented = m_controller->OutputIsFragmented();

        if (m_shuttingDown)
        {
            // Exit path: finish synchronously, exactly like before.
            std::wstring commitError;
            if (!m_controller->StopAndCommit(finalPath, commitError) &&
                !m_savePath.empty())
                Log(L"Stop: " + commitError);
            return;
        }

        // The heavy part (thread joins, MP4 finalize, file move) runs off the
        // UI thread: a stuck encoder triggers the saving watchdog in the busy
        // timer instead of freezing the window forever.
        m_saving = true;
        m_saveRescued = false;
        m_saveBegan = std::chrono::steady_clock::now();
        ShowBusy(Tr(L"Saving video...", L"Guardando video..."));

        std::thread([this, finalPath]
        {
            std::wstring commitError;
            auto saved = m_controller->StopAndCommit(finalPath, commitError);

            m_window.DispatcherQueue().TryEnqueue(
                [this, finalPath, saved, commitError]
            {
                m_saving = false;
                HideBusy();

                if (m_shuttingDown)
                    return;

                if (!saved)
                {
                    SetStatus(commitError.empty()
                        ? Tr(L"Could not save the recording",
                            L"No se pudo guardar la grabaci\u00f3n")
                        : commitError);
                    if (m_isActive)
                        StartPreview();
                    else
                        StopPreview();
                    return;
                }

                UpdateOutputLabel();
                SetStatus(Tr(L"Saved", L"Guardado"));
                if (m_isActive)
                    StartPreview();
                else
                    StopPreview();
                TrimMemory();

                if (m_recording)
                    return; // a new recording is already running: leave it alone

                auto savedPath = finalPath.empty() ? m_savePath : finalPath;
                if (savedPath.empty())
                    return;

                auto targetFolder = std::filesystem::path(savedPath)
                    .parent_path().wstring();
                if (!m_recordingFolder.empty() && !targetFolder.empty() &&
                    _wcsicmp(m_recordingFolder.c_str(),
                        targetFolder.c_str()) != 0)
                {
                    MoveScreenshots(m_recordingFolder, targetFolder);
                    m_recordingFolder = targetFolder;
                }

                auto hadAudio = m_settings->audioSource != L"none" ||
                    m_settings->systemAudio;
                CloudConfig cloudConfig{
                    m_settings->cloudEndpoint,
                    m_settings->cloudBucket,
                    m_settings->cloudAccessKey,
                    m_settings->cloudSecretKey,
                    m_settings->cloudPublicBase,
                    m_settings->cloudPrefix };
                bool cloudWillUpload = m_settings->cloudEnabled &&
                    !m_saveRescued && CloudConfigComplete(cloudConfig);
                bool deferTranscription = hadAudio && !m_saveRescued &&
                    m_settings->transcribeAfterUpload && cloudWillUpload;

                if (deferTranscription)
                {
                    auto* record = &m_uploadHistory.Upsert(savedPath);
                    record->transcribeAfterUpload = true;
                    m_uploadHistory.Save();
                }

                if (cloudWillUpload)
                    StartCloudUpload(savedPath);

                if (hadAudio && !m_saveRescued && !deferTranscription)
                    PromptTranscribeRecording(savedPath);
                else if (!hadAudio && !m_saveRescued)
                    RevealInExplorer(savedPath);
            });
        }).detach();
    }

    void MainWindow::ShowBusy(std::wstring const& text)
    {
        if (!m_busyOverlay)
            return;
        m_busyBase = text;
        m_busyPhase = 0;
        m_busyText.Text(winrt::hstring(text));
        m_busyOverlay.Visibility(Visibility::Visible);
        m_busyTimer.Start();
    }

    void MainWindow::HideBusy()
    {
        if (!m_busyOverlay)
            return;
        m_busyTimer.Stop();
        m_busyOverlay.Visibility(Visibility::Collapsed);
    }

    void MainWindow::ScheduleUpdateChecks()
    {
        m_updateTimer = DispatcherTimer();
        // Let the window show and settle before touching the network.
        m_updateTimer.Interval(std::chrono::seconds(5));
        m_updateTimer.Tick([this](auto const&, auto const&)
        {
            m_updateTimer.Stop();

            if (m_settings->checkForUpdates)
            {
                auto now = static_cast<long long>(std::time(nullptr));
                auto due = m_firstUpdateCheck ||
                    now - m_settings->lastUpdateCheck >= 24 * 60 * 60;
                m_firstUpdateCheck = false;
                if (due)
                    CheckForUpdates(false);
            }

            // Re-check every hour against the stored date, so a laptop that
            // sleeps for days still looks for updates when it wakes up.
            m_updateTimer.Interval(std::chrono::minutes(60));
            m_updateTimer.Start();
        });
        m_updateTimer.Start();
    }

    void MainWindow::CheckForUpdates(bool manual)
    {
        if (m_updateBusy.exchange(true))
            return;

        if (manual)
            SetStatus(Tr(L"Checking for updates...", L"Buscando actualizaciones..."));
        Log(L"Update: checking " + Updater::ManifestUrl());

        auto manifestUrl = Updater::ManifestUrl();
        auto window = m_window;
        std::thread([this, manifestUrl, window, manual]
        {
            UpdateManifest manifest;
            std::wstring error;
            auto fetched = Updater::FetchManifest(manifestUrl, manifest, error);
            auto current = Updater::CurrentVersion();
            auto newer = fetched && Updater::IsNewer(manifest.version, current);

            window.DispatcherQueue().TryEnqueue([this, fetched, newer, manifest, error, current, manual]
            {
                m_updateBusy = false;
                if (!fetched)
                {
                    Log(L"Update: check failed: " + error);
                    if (manual)
                        SetStatus(Tr(L"Could not check for updates", L"No se pudo buscar actualizaciones"));
                    return;
                }

                m_settings->lastUpdateCheck =
                    static_cast<long long>(std::time(nullptr));
                m_settings->Save();

                if (!newer)
                {
                    Log(L"Update: up to date (" + current + L")");
                    if (manual)
                        SetStatus(Tr(L"recrec is up to date", L"recrec esta actualizado") +
                            L" (" + current + L")");
                    return;
                }
                if (m_settings->skippedUpdateVersion == manifest.version)
                {
                    Log(L"Update: " + manifest.version + L" skipped by the user");
                    if (manual)
                        SetStatus(Tr(L"Skipped version ", L"Version saltada ") +
                            manifest.version);
                    return;
                }
                if (!manual && m_recording)
                {
                    Log(L"Update: " + manifest.version +
                        L" available; waiting because a recording is in progress");
                    return;
                }

                Log(L"Update: " + manifest.version + L" available");
                ShowUpdateAvailable(manifest, !manual);
            });
        }).detach();
    }

    winrt::fire_and_forget MainWindow::ShowUpdateAvailable(
        UpdateManifest manifest, bool automatic)
    {
        if (m_updateDialogOpen)
            co_return;
        m_updateDialogOpen = true;

        try
        {
            auto dialog = ContentDialog();
            dialog.XamlRoot(m_window.Content().XamlRoot());
            dialog.Title(box_value(winrt::hstring(
                Tr(L"Update available", L"Actualizacion disponible"))));
            dialog.PrimaryButtonText(winrt::hstring(Tr(L"Update now", L"Actualizar ahora")));
            dialog.SecondaryButtonText(winrt::hstring(
                Tr(L"Skip this version", L"Saltar esta version")));
            dialog.CloseButtonText(winrt::hstring(Tr(L"Later", L"Mas tarde")));
            dialog.DefaultButton(ContentDialogButton::Primary);

            auto panel = StackPanel();
            panel.Spacing(8);
            panel.Width(420);
            auto summary = Label(
                Tr(L"recrec ", L"recrec ") + manifest.version +
                    Tr(L" is available. You have ", L" esta disponible. Tienes ") +
                    Updater::CurrentVersion() + L".",
                12, Brush(245, 245, 247));
            summary.TextWrapping(TextWrapping::Wrap);
            panel.Children().Append(summary);

            if (automatic)
            {
                auto hint = Label(
                    Tr(L"recrec checks for updates at startup and every 24 hours.",
                       L"recrec busca actualizaciones al iniciar y cada 24 horas."),
                    11, Brush(152, 152, 160));
                hint.TextWrapping(TextWrapping::Wrap);
                panel.Children().Append(hint);
            }

            if (!manifest.notes.empty())
            {
                auto notes = Label(manifest.notes, 12, Brush(152, 152, 160));
                notes.TextWrapping(TextWrapping::Wrap);
                panel.Children().Append(notes);
            }
            dialog.Content(panel);

            auto result = co_await dialog.ShowAsync();
            if (result == ContentDialogResult::Primary)
            {
                StartUpdateDownload(manifest);
            }
            else if (result == ContentDialogResult::Secondary)
            {
                m_settings->skippedUpdateVersion = manifest.version;
                m_settings->Save();
                Log(L"Update: " + manifest.version + L" skipped until a newer release");
                SetStatus(Tr(L"Version skipped: ", L"Version saltada: ") + manifest.version);
            }
        }
        catch (winrt::hresult_error const& ex)
        {
            Log(L"Update: cannot show the dialog: " +
                std::wstring(ex.message().c_str()));
        }
        catch (...)
        {
            Log(L"Update: cannot show the dialog");
        }
        m_updateDialogOpen = false;
    }

    void MainWindow::StartUpdateDownload(UpdateManifest manifest)
    {
        if (m_updateBusy.exchange(true))
            return;

        ShowBusy(Tr(L"Downloading update...", L"Descargando actualizacion..."));
        auto destination = Updater::TempInstallerPath(manifest);
        auto window = m_window;

        std::thread([this, manifest, destination, window]
        {
            std::wstring error;
            auto downloaded = Updater::Download(manifest, destination,
                [this, window](int percent)
                {
                    window.DispatcherQueue().TryEnqueue([this, percent]
                    {
                        if (!m_busyText)
                            return;
                        m_busyBase = Tr(L"Downloading update ", L"Descargando actualizacion ") +
                            std::to_wstring(percent) + L"%";
                        m_busyText.Text(winrt::hstring(m_busyBase));
                    });
                }, error);

            window.DispatcherQueue().TryEnqueue([this, downloaded, error, destination]
            {
                m_updateBusy = false;
                if (!downloaded)
                {
                    HideBusy();
                    Log(L"Update: download failed: " + error);
                    SetStatus(Tr(L"Update download failed", L"Error al descargar la actualizacion"));
                    MessageBoxW(nullptr, error.c_str(), L"recrec", MB_OK | MB_ICONWARNING);
                    return;
                }

                if (Updater::DryRunEnabled())
                {
                    HideBusy();
                    Log(L"Update: dry run OK (" + destination + L")");
                    SetStatus(Tr(L"Update verified (dry run)", L"Actualizacion verificada (simulacion)"));
                    return;
                }

                std::wstring launchError;
                if (!Updater::LaunchInstaller(destination, launchError))
                {
                    HideBusy();
                    Log(L"Update: launch failed: " + launchError);
                    MessageBoxW(nullptr, launchError.c_str(), L"recrec", MB_OK | MB_ICONWARNING);
                    SetStatus(Tr(L"Could not start the update", L"No se pudo iniciar la actualizacion"));
                    return;
                }

                Log(L"Update: installer launched; closing the app");
                HideBusy();
                m_window.Close();
            });
        }).detach();
    }

    void MainWindow::SetStatus(std::wstring const& text, bool recording)
    {
        m_statusText.Text(winrt::hstring(text));
        m_statusText.Foreground(recording ? Brush(239, 68, 68) : Brush(152, 152, 160));
    }
}
