#include "app/Settings.h"
#include "util/Log.h"

#include <windows.h>
#include <shlobj.h>
#include <winrt/Windows.Data.Json.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/base.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <sstream>

using namespace winrt::Windows::Data::Json;

namespace recrec
{
    namespace
    {
        std::wstring KnownFolder(REFKNOWNFOLDERID id)
        {
            PWSTR raw = nullptr;
            if (FAILED(SHGetKnownFolderPath(id, KF_FLAG_DEFAULT, nullptr, &raw)))
                return {};

            std::wstring result(raw);
            CoTaskMemFree(raw);
            return result;
        }

        std::wstring ReadFile(const std::wstring& path)
        {
            std::ifstream stream(std::filesystem::path(path), std::ios::binary);
            if (!stream)
                return {};

            std::ostringstream buffer;
            buffer << stream.rdbuf();
            auto utf8 = buffer.str();
            if (utf8.size() >= 3 &&
                static_cast<unsigned char>(utf8[0]) == 0xEF &&
                static_cast<unsigned char>(utf8[1]) == 0xBB &&
                static_cast<unsigned char>(utf8[2]) == 0xBF)
                utf8.erase(0, 3);

            return winrt::to_hstring(utf8).c_str();
        }

        void WriteFile(const std::wstring& path, const std::string& utf8)
        {
            std::filesystem::create_directories(std::filesystem::path(path).parent_path());
            std::ofstream stream(std::filesystem::path(path), std::ios::binary | std::ios::trunc);
            stream.write(utf8.data(), static_cast<std::streamsize>(utf8.size()));
        }
    }

    std::wstring Settings::DefaultOutputDir()
    {
        auto videos = KnownFolder(FOLDERID_Videos);
        if (videos.empty())
        {
            auto profile = KnownFolder(FOLDERID_Profile);
            videos = profile.empty() ? L"." : profile + L"\\Videos";
        }
        return videos + L"\\recrec";
    }

    std::wstring Settings::FallbackDir()
    {
        auto profile = KnownFolder(FOLDERID_Profile);
        if (profile.empty())
            return L".\\recrec";
        return profile + L"\\Documents\\recrec";
    }

    bool Settings::EnsureWritable(std::wstring const& directory)
    {
        try
        {
            std::filesystem::create_directories(std::filesystem::path(directory));
            auto probe = std::filesystem::path(directory) / L".recrec-write-test";
            std::ofstream stream(probe, std::ios::binary | std::ios::trunc);
            stream << "ok";
            stream.close();
            std::filesystem::remove(probe);
            return true;
        }
        catch (...)
        {
            return false;
        }
    }

    std::wstring Settings::ConfigPath()
    {
        wchar_t overridePath[MAX_PATH * 2]{};
        auto overrideSize = GetEnvironmentVariableW(L"RECREC_SETTINGS_PATH",
            overridePath, static_cast<DWORD>(std::size(overridePath)));
        if (overrideSize > 0 && overrideSize < std::size(overridePath))
            return overridePath;

        auto local = KnownFolder(FOLDERID_LocalAppData);
        if (local.empty())
            local = L".";
        return local + L"\\Recrec\\settings.json";
    }

    std::wstring Settings::DefaultMicrophoneId()
    {
        return L"default";
    }

    Settings Settings::Load()
    {
        Settings settings;
        settings.outputDir = DefaultOutputDir();

        const auto path = ConfigPath();
        const auto text = ReadFile(path);
        if (!text.empty())
        {
            try
            {
                auto json = JsonObject::Parse(winrt::hstring(text));
                if (json.HasKey(L"outputDir"))
                    settings.outputDir = json.GetNamedString(L"outputDir").c_str();
                if (json.HasKey(L"fps"))
                    settings.fps = static_cast<int>(json.GetNamedNumber(L"fps"));
                if (json.HasKey(L"outputHeight"))
                    settings.outputHeight = static_cast<int>(json.GetNamedNumber(L"outputHeight"));
                if (json.HasKey(L"audioSource"))
                    settings.audioSource = json.GetNamedString(L"audioSource").c_str();
                if (json.HasKey(L"microphoneEnabled"))
                    settings.microphoneEnabled = json.GetNamedBoolean(L"microphoneEnabled");
                else
                {
                    // Settings from before the "Microphone" check box used the
                    // device selection to disable audio. Translate them.
                    if (settings.audioSource == L"none")
                        settings.microphoneEnabled = false;
                    else if (settings.audioSource == L"loopback")
                    {
                        settings.microphoneEnabled = false;
                        settings.systemAudio = true;
                    }
                    if (settings.audioSource == L"none" || settings.audioSource == L"loopback")
                        settings.audioSource = L"default";
                }
                if (json.HasKey(L"captureCursor"))
                    settings.captureCursor = json.GetNamedBoolean(L"captureCursor");
                if (json.HasKey(L"askFileName"))
                    settings.askFileName = json.GetNamedBoolean(L"askFileName");
                if (json.HasKey(L"systemAudio"))
                    settings.systemAudio = json.GetNamedBoolean(L"systemAudio");
                if (json.HasKey(L"showHud"))
                    settings.showHud = json.GetNamedBoolean(L"showHud");
                if (json.HasKey(L"recordHud"))
                    settings.recordHud = json.GetNamedBoolean(L"recordHud");
                if (json.HasKey(L"webcamEnabled"))
                    settings.webcamEnabled = json.GetNamedBoolean(L"webcamEnabled");
                if (json.HasKey(L"webcamDevice"))
                    settings.webcamDevice = json.GetNamedString(L"webcamDevice").c_str();
                if (json.HasKey(L"webcamX"))
                    settings.webcamX = static_cast<int>(json.GetNamedNumber(L"webcamX"));
                if (json.HasKey(L"webcamY"))
                    settings.webcamY = static_cast<int>(json.GetNamedNumber(L"webcamY"));
                if (json.HasKey(L"webcamSize"))
                    settings.webcamSize = static_cast<int>(json.GetNamedNumber(L"webcamSize"));
                if (json.HasKey(L"hudX"))
                    settings.hudX = static_cast<int>(json.GetNamedNumber(L"hudX"));
                if (json.HasKey(L"hudY"))
                    settings.hudY = static_cast<int>(json.GetNamedNumber(L"hudY"));
                if (json.HasKey(L"countdownSeconds"))
                    settings.countdownSeconds = static_cast<int>(json.GetNamedNumber(L"countdownSeconds"));
                if (json.HasKey(L"language"))
                    settings.language = json.GetNamedString(L"language").c_str();
                if (json.HasKey(L"lastSourceKind"))
                    settings.lastSourceKind = static_cast<int>(json.GetNamedNumber(L"lastSourceKind"));
                if (json.HasKey(L"regionX"))
                    settings.regionX = static_cast<int>(json.GetNamedNumber(L"regionX"));
                if (json.HasKey(L"regionY"))
                    settings.regionY = static_cast<int>(json.GetNamedNumber(L"regionY"));
                if (json.HasKey(L"regionW"))
                    settings.regionW = static_cast<int>(json.GetNamedNumber(L"regionW"));
                if (json.HasKey(L"regionH"))
                    settings.regionH = static_cast<int>(json.GetNamedNumber(L"regionH"));
                if (json.HasKey(L"bitrate"))
                    settings.bitrate = static_cast<int>(json.GetNamedNumber(L"bitrate"));
                if (json.HasKey(L"codec"))
                    settings.codec = std::wstring(json.GetNamedString(L"codec"));
                if (json.HasKey(L"systemGainDb"))
                    settings.systemGainDb = static_cast<int>(json.GetNamedNumber(L"systemGainDb"));
                if (json.HasKey(L"autoLevel"))
                    settings.autoLevel = json.GetNamedBoolean(L"autoLevel");
                else
                {
                    // Settings written before automatic level matching used
                    // the manual boost to work around the loopback capture
                    // following the output volume. Drop that boost: keeping it
                    // on top of the compensation would drive the recording
                    // into the limiter.
                    settings.autoLevel = true;
                    settings.systemGainDb = 0;
                }
                if (json.HasKey(L"checkForUpdates"))
                    settings.checkForUpdates = json.GetNamedBoolean(L"checkForUpdates");
                if (json.HasKey(L"skippedUpdateVersion"))
                    settings.skippedUpdateVersion =
                        json.GetNamedString(L"skippedUpdateVersion").c_str();
                if (json.HasKey(L"lastUpdateCheck"))
                    settings.lastUpdateCheck =
                        static_cast<long long>(json.GetNamedNumber(L"lastUpdateCheck"));
                if (json.HasKey(L"cloudEnabled"))
                    settings.cloudEnabled = json.GetNamedBoolean(L"cloudEnabled");
                if (json.HasKey(L"cloudCopyLink"))
                    settings.cloudCopyLink = json.GetNamedBoolean(L"cloudCopyLink");
                if (json.HasKey(L"webOptimize"))
                    settings.webOptimize = json.GetNamedBoolean(L"webOptimize");
                if (json.HasKey(L"transcribeAfterUpload"))
                    settings.transcribeAfterUpload =
                        json.GetNamedBoolean(L"transcribeAfterUpload");
                if (json.HasKey(L"cloudEndpoint"))
                    settings.cloudEndpoint = json.GetNamedString(L"cloudEndpoint").c_str();
                if (json.HasKey(L"cloudBucket"))
                    settings.cloudBucket = json.GetNamedString(L"cloudBucket").c_str();
                if (json.HasKey(L"cloudAccessKey"))
                    settings.cloudAccessKey = json.GetNamedString(L"cloudAccessKey").c_str();
                if (json.HasKey(L"cloudSecretKey"))
                    settings.cloudSecretKey = json.GetNamedString(L"cloudSecretKey").c_str();
                if (json.HasKey(L"cloudPublicBase"))
                    settings.cloudPublicBase = json.GetNamedString(L"cloudPublicBase").c_str();
                if (json.HasKey(L"cloudPrefix"))
                    settings.cloudPrefix = json.GetNamedString(L"cloudPrefix").c_str();
                if (json.HasKey(L"cloudAdminPassword"))
                    settings.cloudAdminPassword = json.GetNamedString(L"cloudAdminPassword").c_str();
            }
            catch (...)
            {
                settings = Settings{};
                settings.outputDir = DefaultOutputDir();
            }
        }

        if (settings.outputDir.empty())
            settings.outputDir = DefaultOutputDir();
        if (settings.fps != 15 && settings.fps != 30 && settings.fps != 60)
            settings.fps = 10;
        if (settings.outputHeight != 0 && settings.outputHeight != 480 &&
            settings.outputHeight != 720 && settings.outputHeight != 1080)
            settings.outputHeight = 720;
        if (settings.bitrate < 1'000'000)
            settings.bitrate = 3'000'000;
        if (settings.codec != L"hevc")
            settings.codec = L"h264";
        if (settings.systemGainDb < 0 || settings.systemGainDb % 6 != 0)
            settings.systemGainDb = 0;
        if (settings.systemGainDb > 36)
            settings.systemGainDb = 36;
        if (settings.lastUpdateCheck < 0)
            settings.lastUpdateCheck = 0;

        if (!EnsureWritable(settings.outputDir))
        {
            auto fallback = FallbackDir();
            if (EnsureWritable(fallback))
            {
                Log(L"Output folder blocked; using " + fallback);
                settings.outputDir = fallback;
            }
            else
            {
                auto local = KnownFolder(FOLDERID_LocalAppData);
                if (!local.empty())
                {
                    auto localFallback = local + L"\\Recrec\\recordings";
                    if (EnsureWritable(localFallback))
                    {
                        Log(L"Output folder blocked; using " + localFallback);
                        settings.outputDir = localFallback;
                    }
                }
            }
        }

        settings.Save();
        return settings;
    }

    void Settings::Save() const
    {
        JsonObject json;
        json.SetNamedValue(L"outputDir", JsonValue::CreateStringValue(winrt::hstring(outputDir)));
        json.SetNamedValue(L"fps", JsonValue::CreateNumberValue(fps));
        json.SetNamedValue(L"outputHeight", JsonValue::CreateNumberValue(outputHeight));
        json.SetNamedValue(L"audioSource", JsonValue::CreateStringValue(winrt::hstring(audioSource)));
        json.SetNamedValue(L"microphoneEnabled", JsonValue::CreateBooleanValue(microphoneEnabled));
        json.SetNamedValue(L"captureCursor", JsonValue::CreateBooleanValue(captureCursor));
        json.SetNamedValue(L"askFileName", JsonValue::CreateBooleanValue(askFileName));
        json.SetNamedValue(L"systemAudio", JsonValue::CreateBooleanValue(systemAudio));
        json.SetNamedValue(L"showHud", JsonValue::CreateBooleanValue(showHud));
        json.SetNamedValue(L"recordHud", JsonValue::CreateBooleanValue(recordHud));
        json.SetNamedValue(L"webcamEnabled", JsonValue::CreateBooleanValue(webcamEnabled));
        json.SetNamedValue(L"webcamDevice", JsonValue::CreateStringValue(winrt::hstring(webcamDevice)));
        json.SetNamedValue(L"webcamX", JsonValue::CreateNumberValue(webcamX));
        json.SetNamedValue(L"webcamY", JsonValue::CreateNumberValue(webcamY));
        json.SetNamedValue(L"webcamSize", JsonValue::CreateNumberValue(webcamSize));
        json.SetNamedValue(L"hudX", JsonValue::CreateNumberValue(hudX));
        json.SetNamedValue(L"hudY", JsonValue::CreateNumberValue(hudY));
        json.SetNamedValue(L"countdownSeconds", JsonValue::CreateNumberValue(countdownSeconds));
        json.SetNamedValue(L"language", JsonValue::CreateStringValue(winrt::hstring(language)));
        json.SetNamedValue(L"lastSourceKind", JsonValue::CreateNumberValue(lastSourceKind));
        json.SetNamedValue(L"regionX", JsonValue::CreateNumberValue(regionX));
        json.SetNamedValue(L"regionY", JsonValue::CreateNumberValue(regionY));
        json.SetNamedValue(L"regionW", JsonValue::CreateNumberValue(regionW));
        json.SetNamedValue(L"regionH", JsonValue::CreateNumberValue(regionH));
        json.SetNamedValue(L"bitrate", JsonValue::CreateNumberValue(bitrate));
        json.SetNamedValue(L"codec", JsonValue::CreateStringValue(codec));
        json.SetNamedValue(L"systemGainDb", JsonValue::CreateNumberValue(systemGainDb));
        json.SetNamedValue(L"autoLevel", JsonValue::CreateBooleanValue(autoLevel));
        json.SetNamedValue(L"checkForUpdates", JsonValue::CreateBooleanValue(checkForUpdates));
        json.SetNamedValue(L"skippedUpdateVersion",
            JsonValue::CreateStringValue(winrt::hstring(skippedUpdateVersion)));
        json.SetNamedValue(L"lastUpdateCheck",
            JsonValue::CreateNumberValue(static_cast<double>(lastUpdateCheck)));
        json.SetNamedValue(L"cloudEnabled", JsonValue::CreateBooleanValue(cloudEnabled));
        json.SetNamedValue(L"cloudCopyLink", JsonValue::CreateBooleanValue(cloudCopyLink));
        json.SetNamedValue(L"webOptimize", JsonValue::CreateBooleanValue(webOptimize));
        json.SetNamedValue(L"transcribeAfterUpload",
            JsonValue::CreateBooleanValue(transcribeAfterUpload));
        json.SetNamedValue(L"cloudEndpoint", JsonValue::CreateStringValue(winrt::hstring(cloudEndpoint)));
        json.SetNamedValue(L"cloudBucket", JsonValue::CreateStringValue(winrt::hstring(cloudBucket)));
        json.SetNamedValue(L"cloudAccessKey", JsonValue::CreateStringValue(winrt::hstring(cloudAccessKey)));
        json.SetNamedValue(L"cloudSecretKey", JsonValue::CreateStringValue(winrt::hstring(cloudSecretKey)));
        json.SetNamedValue(L"cloudPublicBase", JsonValue::CreateStringValue(winrt::hstring(cloudPublicBase)));
        json.SetNamedValue(L"cloudPrefix", JsonValue::CreateStringValue(winrt::hstring(cloudPrefix)));
        json.SetNamedValue(L"cloudAdminPassword",
            JsonValue::CreateStringValue(winrt::hstring(cloudAdminPassword)));

        WriteFile(ConfigPath(), winrt::to_string(json.Stringify()));
    }
}
