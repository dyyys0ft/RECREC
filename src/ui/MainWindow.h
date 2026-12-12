#pragma once

#include "app/HardwareInfo.h"
#include "app/Settings.h"
#include "app/Updater.h"
#include "app/UploadHistory.h"
#include "ui/TrayIcon.h"
#include "capture/SourceEnumerator.h"

#include <chrono>
#include <deque>
#include <map>
#include <atomic>
#include <memory>
#include <vector>
#include <winrt/Microsoft.UI.Dispatching.h>
#include <winrt/Microsoft.UI.Xaml.h>
#include <winrt/Microsoft.UI.Xaml.Controls.h>

namespace recrec
{
    class PreviewRenderer;
    class RecordingController;
    class WgcCapture;
    class FrameScaler;
    class HudWindow;
    class WebcamOverlay;

    class MainWindow
    {
    public:
        explicit MainWindow(std::shared_ptr<Settings> settings);
        ~MainWindow();

        void Show();

    private:
        void BuildUi();
        void LoadSources();
        void LoadMicrophones();
        void RefreshResolutionOptions();
        void SyncSettingsControls();
        void OpenOutputFolder();
        void SelectRegion();
        void ApplyProfile(int index);
        int DeriveProfile() const;
        void MarkCustomProfile();
        void UpdateSizeHint();
        std::wstring RecommendedSummary() const;
        std::wstring RecommendationReason() const;
        void StartCountdown();
        void CancelCountdown();
        void SetRecordButtonState(bool recording, std::wstring const& label);
        void StartCloudUpload(std::wstring const& path);
        void EnqueueUpload(std::wstring const& path, bool manual, bool notify = false);
        void QueueDueUploads();
        void SyncUploadHistory();
        void RefreshUploadHistory();
        void HideToTray();
        void ShowFromTray();
        void QuitFromTray();
        void ScanUploadFolder();
        void CaptureScreenshot();
        void UploadNextCloudFile();
        void RefreshCloudStatus();
        void CopyLastCloudLink();
        void OpenAdminPanel();
        void ScheduleUploadBanner();
        void UploadTranscriptFor(std::wstring const& videoPath);
        void UploadTranscriptionFailureFor(std::wstring const& videoPath,
            std::wstring const& error);
        void ShowUploadBanner();
        void HideUploadBanner();
        void CreateCloudSite();
        void OnCountdownTick();
        void ShowHud();
        void HideHud();
        void TranscribeAudioFile();
        bool TogglePause();
        bool ToggleMicrophone();
        bool ToggleSystemAudio();
        void StartWebcam();
        void StopWebcam();
        void BeginRecording();
        void UpdatePreviewHeight();
        void UpdateSourceLabel();
        void ChooseSource();
        void StartPreview();
        void StopPreview();
        void UpdateOutputLabel();
        void ToggleRecording();
        void StopRecording(bool allowPrompt);
        void ShowBusy(std::wstring const& text);
        void HideBusy();
        void StartTranscription(std::wstring const& file);
        void PromptTranscribeRecording(std::wstring const& path);
        winrt::fire_and_forget ShowSettings();
        winrt::fire_and_forget ShowInfo();
        winrt::fire_and_forget ShowAdminPasswordDialog();
        winrt::fire_and_forget ShowCloudflareSetupError(std::wstring error);
        void CheckForUpdates(bool manual = true);
        void ScheduleUpdateChecks();
        winrt::fire_and_forget ShowUpdateAvailable(
            UpdateManifest manifest, bool automatic);
        void StartUpdateDownload(UpdateManifest manifest);
        void SetStatus(std::wstring const& text, bool recording = false);
        void OnRecordingTick();

        winrt::Microsoft::UI::Xaml::Window m_window{ nullptr };
        std::shared_ptr<Settings> m_settings;
        HardwareInfo m_hardware;
        std::unique_ptr<RecordingController> m_controller;
        std::unique_ptr<PreviewRenderer> m_preview;
        std::unique_ptr<WgcCapture> m_previewCapture;
        std::unique_ptr<FrameScaler> m_previewScaler;
        std::unique_ptr<HudWindow> m_hud;
        std::unique_ptr<WebcamOverlay> m_webcam;
        winrt::Microsoft::UI::Xaml::DispatcherTimer m_timer{ nullptr };
        winrt::Microsoft::UI::Xaml::DispatcherTimer m_countdownTimer{ nullptr };
        std::chrono::steady_clock::time_point m_started{};

        winrt::Microsoft::UI::Xaml::Controls::ComboBox m_kindBox{ nullptr };
        winrt::Microsoft::UI::Xaml::Controls::ListView m_sourceList{ nullptr };
        winrt::Microsoft::UI::Xaml::Controls::Button m_chooseSourceButton{ nullptr };
        winrt::Microsoft::UI::Xaml::Controls::TextBlock m_previewMessage{ nullptr };
        winrt::Microsoft::UI::Xaml::Controls::TextBlock m_sourceLabel{ nullptr };
        winrt::Microsoft::UI::Xaml::Controls::TextBlock m_busyText{ nullptr };
        bool m_previewCollapsed = false;

        winrt::Microsoft::UI::Xaml::Controls::Primitives::ToggleButton m_cloudEnabledBox{ nullptr };
        winrt::Microsoft::UI::Xaml::Controls::Primitives::ToggleButton m_cloudCopyBox{ nullptr };
        winrt::Microsoft::UI::Xaml::Controls::Primitives::ToggleButton m_webOptimizeBox{ nullptr };
        winrt::Microsoft::UI::Xaml::Controls::TextBlock m_cloudStatusText{ nullptr };
        winrt::Microsoft::UI::Xaml::Controls::Button m_cloudCopyButton{ nullptr };
        winrt::Microsoft::UI::Xaml::Controls::Button m_adminPanelButton{ nullptr };
        winrt::Microsoft::UI::Xaml::Controls::Button m_createCloudButton{ nullptr };
        winrt::Microsoft::UI::Xaml::Controls::Border m_uploadBanner{ nullptr };
        winrt::Microsoft::UI::Xaml::Controls::TextBlock m_uploadSpinner{ nullptr };
        winrt::Microsoft::UI::Xaml::Controls::TextBlock m_uploadBannerText{ nullptr };
        winrt::Microsoft::UI::Xaml::Controls::TextBlock m_uploadBannerDetail{ nullptr };
        winrt::Microsoft::UI::Xaml::Controls::Border m_uploadProgressFill{ nullptr };
        winrt::Microsoft::UI::Xaml::DispatcherTimer m_uploadSpinTimer{ nullptr };
        int m_uploadSpinIndex = 0;
        winrt::Microsoft::UI::Xaml::DispatcherTimer m_uploadBannerTimer{ nullptr };
        bool m_adminAuthBusy = false;
        bool m_cloudSetupBusy = false;
        std::wstring m_lastCloudLink;
        std::map<std::wstring, std::wstring> m_cloudKeys;
        std::map<std::wstring, std::wstring> m_pendingTranscripts;
        std::map<std::wstring, std::wstring> m_pendingTranscriptionFailures;
        std::map<std::wstring, bool> m_uploadNotify;
        bool m_uploading = false;
        std::deque<std::wstring> m_uploadQueue;
        std::wstring m_currentUploadPath;
        UploadHistory m_uploadHistory;
        winrt::Microsoft::UI::Xaml::Controls::StackPanel m_uploadListPanel{ nullptr };
        winrt::Microsoft::UI::Xaml::Controls::TextBlock m_uploadSummaryText{ nullptr };
        winrt::Microsoft::UI::Xaml::Controls::Button m_uploadRetryButton{ nullptr };
        winrt::Microsoft::UI::Xaml::Controls::Button m_uploadSyncButton{ nullptr };
        winrt::Microsoft::UI::Xaml::DispatcherTimer m_uploadRetryTimer{ nullptr };
        winrt::Microsoft::UI::Xaml::DispatcherTimer m_uploadStartupTimer{ nullptr };
        std::atomic<bool> m_uploadSyncBusy{ false };
        std::unique_ptr<TrayIcon> m_trayIcon;
        bool m_trayHintShown = false;
        bool m_forceQuit = false;
        std::atomic<int> m_lastUploadPercent{ -1 };
        winrt::Microsoft::UI::Xaml::Controls::TextBlock m_busyIcon{ nullptr };
        winrt::Microsoft::UI::Xaml::DispatcherTimer m_busyTimer{ nullptr };
        winrt::Microsoft::UI::Xaml::DispatcherTimer m_updateTimer{ nullptr };
        std::wstring m_busyBase;
        int m_busyPhase = 0;
        winrt::Microsoft::UI::Xaml::Controls::Grid m_busyOverlay{ nullptr };
        winrt::Microsoft::UI::Xaml::Controls::Border m_previewCard{ nullptr };
        winrt::Microsoft::UI::Xaml::Controls::TextBlock m_countdownText{ nullptr };
        winrt::Microsoft::UI::Xaml::Controls::SwapChainPanel m_previewPanel{ nullptr };
        winrt::Microsoft::UI::Xaml::Controls::Primitives::ToggleButton m_microphoneBox{ nullptr };
        winrt::Microsoft::UI::Xaml::Controls::ComboBox m_micBox{ nullptr };
        winrt::Microsoft::UI::Xaml::Controls::ComboBox m_systemGainBox{ nullptr };
        winrt::Microsoft::UI::Xaml::Controls::ComboBox m_resolutionBox{ nullptr };
        winrt::Microsoft::UI::Xaml::Controls::ComboBox m_fpsBox{ nullptr };
        winrt::Microsoft::UI::Xaml::Controls::ComboBox m_qualityBox{ nullptr };
        winrt::Microsoft::UI::Xaml::Controls::ComboBox m_codecBox{ nullptr };
        winrt::Microsoft::UI::Xaml::Controls::TextBlock m_sizeHint{ nullptr };
        winrt::Microsoft::UI::Xaml::Controls::ComboBox m_profileBox{ nullptr };
        winrt::Microsoft::UI::Xaml::Controls::ComboBox m_languageBox{ nullptr };
        winrt::Microsoft::UI::Xaml::Controls::ComboBox m_countdownBox{ nullptr };
        winrt::Microsoft::UI::Xaml::Controls::Button m_transcribeButton{ nullptr };
        winrt::Microsoft::UI::Xaml::Controls::Primitives::ToggleButton m_transcribeAfterUploadBox{ nullptr };
        winrt::Microsoft::UI::Xaml::Controls::TextBlock m_transcribeHint{ nullptr };
        bool m_transcriptionReady = false;
        winrt::Microsoft::UI::Xaml::Controls::Slider m_countdownCustom{ nullptr };
        winrt::Microsoft::UI::Xaml::Controls::TextBlock m_countdownValue{ nullptr };
        winrt::Microsoft::UI::Xaml::Controls::Primitives::ToggleButton m_showHudBox{ nullptr };
        winrt::Microsoft::UI::Xaml::Controls::Primitives::ToggleButton m_webcamBox{ nullptr };
        winrt::Microsoft::UI::Xaml::Controls::Primitives::ToggleButton m_recordHudBox{ nullptr };
        winrt::Microsoft::UI::Xaml::Controls::Primitives::ToggleButton m_askNameBox{ nullptr };
        winrt::Microsoft::UI::Xaml::Controls::Primitives::ToggleButton m_checkUpdatesBox{ nullptr };
        winrt::Microsoft::UI::Xaml::Controls::Primitives::ToggleButton m_systemAudioBox{ nullptr };
        winrt::Microsoft::UI::Xaml::Controls::TextBlock m_outputText{ nullptr };
        winrt::Microsoft::UI::Xaml::Controls::TextBlock m_statusText{ nullptr };
        winrt::Microsoft::UI::Xaml::Controls::Button m_startButton{ nullptr };
        winrt::Microsoft::UI::Xaml::Controls::TextBlock m_startText{ nullptr };
        winrt::Microsoft::UI::Xaml::Controls::Border m_startGlyphRing{ nullptr };
        winrt::Microsoft::UI::Xaml::Controls::Border m_startGlyphSquare{ nullptr };
        winrt::Microsoft::UI::Xaml::Controls::Button m_regionButton{ nullptr };
        winrt::Microsoft::UI::Xaml::Controls::Button m_updateButton{ nullptr };

        std::vector<SourceInfo> m_sources;
        std::vector<std::wstring> m_micIds;
        std::vector<int> m_resolutionHeights;
        int m_selected = -1;
        bool m_recording = false;
        bool m_shuttingDown = false;
        bool m_isActive = true;
        bool m_suppressSettings = false;
        bool m_countdownActive = false;
        int m_countdownRemaining = 0;
        bool m_paused = false;
        bool m_micEnabled = true;
        bool m_systemEnabled = true;
        std::chrono::steady_clock::time_point m_pauseBegan{};
        std::chrono::steady_clock::duration m_pausedTotal{};
        int64_t m_lastLogTick = 0;
        // Stall / stuck-save reporting state.
        bool m_stalled = false;
        bool m_saving = false;
        bool m_saveRescued = false;
        bool m_saveFragmented = true;
        std::chrono::steady_clock::time_point m_saveBegan{};
        std::wstring m_savePath;
        std::wstring m_recordingFolder;
        std::wstring m_defaultFinalPath;
        int m_screenshotIndex = 1;
        std::atomic<int64_t> m_lastRecordingPreview{ 0 };
        std::atomic<bool> m_updateBusy{ false };
        bool m_updateDialogOpen = false;
        bool m_firstUpdateCheck = true;
    };
}
