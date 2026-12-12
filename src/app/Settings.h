#pragma once

#include <string>

namespace recrec
{
    struct Settings
    {
        std::wstring outputDir;
        int fps = 10;
        int outputHeight = 1080; // 0 = source, 480, 720, 1080
        // Microphone device id, or "default" for the system default. The
        // old "none"/"loopback" values are migrated on load.
        std::wstring audioSource = L"default";
        // Record the microphone at all. When false the mic device list is
        // hidden in the UI and only the computer audio is captured.
        bool microphoneEnabled = true;
        bool captureCursor = true;
        bool askFileName = false;
        bool systemAudio = true;
        bool showHud = true;
        bool recordHud = false;
        bool webcamEnabled = false;
        std::wstring webcamDevice;
        int webcamX = 0;
        int webcamY = 0;
        int webcamSize = 220;
        int hudX = 0;
        int hudY = 0;
        int countdownSeconds = 0;
        std::wstring language = L"en";
        int lastSourceKind = 0;
        int regionX = 0;
        int regionY = 0;
        int regionW = 0;
        int regionH = 0;
        int bitrate = 3'000'000;
        // h264 = compatible with everything (default). hevc = ~50 % smaller
        // files, needs Windows 10 with the HEVC extension or Windows 11.
        std::wstring codec = L"h264";
        // Extra boost applied on top of automatic level matching (0..36 dB,
        // step 6). Only needed to record louder than the source itself.
        int systemGainDb = 0;
        // Keep the recorded computer audio as loud as the source: loopback
        // capture happens after the Windows output volume, so the endpoint
        // volume is divided back out. False restores the old manual-only
        // behaviour (used as a fallback if a driver already captures at
        // unity).
        bool autoLevel = true;
        // Check for updates automatically at startup and every 24 hours.
        bool checkForUpdates = true;
        // Newest version the user chose to skip from the update dialog.
        std::wstring skippedUpdateVersion;
        // Unix time (seconds) of the last successful update check.
        long long lastUpdateCheck = 0;

        // Optional upload of finished recordings to Cloudflare R2 (S3 API).
        bool cloudEnabled = false;
        bool cloudCopyLink = true;
        bool webOptimize = true;
        // Upload the video first, then extract the audio locally and upload
        // the transcript once the video is in R2.
        bool transcribeAfterUpload = true;
        std::wstring cloudEndpoint;
        std::wstring cloudBucket;
        std::wstring cloudAccessKey;
        std::wstring cloudSecretKey;
        std::wstring cloudPublicBase;
        std::wstring cloudPrefix = L"recrec";
        std::wstring cloudAdminPassword;

        static Settings Load();
        void Save() const;

        static std::wstring DefaultOutputDir();
        static std::wstring FallbackDir();
        static std::wstring ConfigPath();
        static std::wstring DefaultMicrophoneId();
        static bool EnsureWritable(std::wstring const& directory);
    };
}
