#pragma once

#include <functional>
#include <string>

namespace recrec
{
    struct UpdateManifest
    {
        std::wstring version;
        std::wstring url;
        std::wstring sha256;
        std::wstring notes;
        long long size = 0;
    };

    // Self updater: fetches a small JSON manifest over HTTPS, downloads the
    // Inno Setup installer, verifies its SHA-256 and launches it silently.
    class Updater
    {
    public:
        static std::wstring CurrentVersion();
        static std::wstring ManifestUrl();

        // Returns true when remote > local (semantic version, numeric parts).
        static bool IsNewer(std::wstring const& remote, std::wstring const& local);

        static bool FetchManifest(
            std::wstring const& url,
            UpdateManifest& manifest,
            std::wstring& error);

        static bool Download(
            UpdateManifest const& manifest,
            std::wstring const& destination,
            std::function<void(int)> const& progress,
            std::wstring& error);

        static std::wstring TempInstallerPath(UpdateManifest const& manifest);

        // Runs the installer silently and immediately (no UI), leaving the
        // caller to close the app so the files can be replaced.
        static bool LaunchInstaller(std::wstring const& installerPath, std::wstring& error);

        static bool DryRunEnabled();
    };
}
