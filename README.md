# recrec native

Native Windows screen recorder built with **C++20**, **WinUI 3**, **Windows
Graphics Capture**, **Direct3D 11**, **WASAPI**, and **Media Foundation**.

This is the native rewrite of the earlier C#/WPF `recrec` app. It lives beside
the existing projects so nothing is overwritten.

## Setup guide

New to Cloudflare or Hex? Follow the step-by-step guide with screenshots
(in Spanish): [docs/GUIA-CONFIGURACION.md](docs/GUIA-CONFIGURACION.md).

## Screenshots

| Main window | Sections and Cloudflare R2 |
| --- | --- |
| ![RECREC main window](docs/screenshots/recrec-main.png) | ![RECREC sections and cloud upload](docs/screenshots/recrec-cloud.png) |

<p align="center">
  <img src="docs/screenshots/recrec-cloud-dialog.png" alt="Cloudflare R2 configuration" width="620">
</p>

<p align="center">
  <img src="docs/screenshots/recrec-setup.png" alt="Automatic Cloudflare admin site setup" width="620">
</p>

<p align="center">
  <img src="docs/screenshots/recrec-admin.png" alt="RECREC video admin panel with quality metadata" width="900">
</p>

<p align="center">
  <img src="docs/screenshots/recrec-editor.png" alt="RECREC clip editor with draggable In/Out handles" width="900">
</p>

<p align="center">
  <img src="docs/screenshots/recrec-admin-upload.png" alt="RECREC manual upload dialog with quality presets" width="900">
</p>

<p align="center">
  <img src="docs/screenshots/recrec-admin-preview.png" alt="RECREC in-panel video preview" width="900">
</p>

<p align="center">
  <img src="docs/screenshots/recrec-uploads.png" alt="RECREC local upload history and recovery tasks" width="620">
</p>

<p align="center">
  <img src="docs/screenshots/recrec-watch.png" alt="RECREC shared video watch page with quality metadata" width="900">
</p>

## Stack

| Technology | Location | Purpose |
| --- | --- | --- |
| C++20 | `src/` | Main language |
| WinUI 3 (code-only, no XAML compiler) | `src/ui/` | User interface |
| Windows App SDK 1.7 | `src/ui/`, `src/app/` | App framework and bootstrap |
| Windows Graphics Capture | `src/capture/` | Display/window capture |
| Direct3D 11 | `src/graphics/` | GPU capture, preview, scaling |
| WASAPI capture | `src/audio/` | Microphone |
| WASAPI loopback | `src/audio/` | System audio |
| Media Foundation | `src/encoding/` | H.264 + AAC encoding and MP4 output |
| H.264 / AVC | `src/encoding/` | Video compression |
| NVENC / AMF / Quick Sync | `src/encoding/` | Hardware encoding through Media Foundation |
| AAC | `src/encoding/` | Audio compression |
| JSON | `config/` | Settings format |
| CMake | project root | Build configuration |
| Visual Studio 2022/2026 | development | Compiler and IDE |
| Git + GitHub | project root | Version control |

## Layout

One responsive column inside a vertical scroll viewer: sources, live preview,
record button, settings (language, video, recording), audio, save, cloud upload
and transcription. Every titled block collapses from its header and the
settings start collapsed, so the record button is visible as soon as the app
opens. Below 470 DIP the paired rows (resolution/FPS, quality/format, switches,
save buttons) stack vertically. The window opens at 640 x 900 DIP, resizes
freely and the column caps at 720 DIP, centered on wide screens.

## Cloud uploads (optional)

Finished recordings can be uploaded to **Cloudflare R2** (S3-compatible)
automatically. Configure the endpoint, bucket, API token and public URL in
**CLOUD > Configure connection...**; after saving a recording, RECREC uploads it
in the background, copies the public link and keeps the local file. Files over
3 GB use multipart upload. The feature is off by default and the credentials
stay in the per-user settings file. Videos over 50 MB are transcoded with
ffmpeg to a web-friendly 720p/~3 Mbps copy before upload, so the viewer starts
faster; the local original is kept. The CLOUD switch **Optimize uploads for web
(720p)** is on by default; ffmpeg is external (the app finds it on PATH or in
the WinGet links folder and falls back to the original when it is missing).
Every upload is probed with ffprobe and gets a small `.meta.json` sidecar with
its resolution, FPS, bitrate, codecs and original size. The admin panel and the
watch page show that quality line and mark the web-optimized copies.

### Upload history and recovery

The **UPLOADS** card lists every local recording with its upload status:
uploaded, pending, uploading, failed, local (found on disk but not tracked yet)
or file missing. The history survives restarts in
`%LOCALAPPDATA%\Recrec\uploads.json`.

If an upload fails, RECREC keeps it as a recovery task with the error, the
attempt count and a backoff time. Due tasks are retried on startup and every two
minutes; **Retry pending** forces them immediately, **Scan folder** finds new
local files and **Sync with Cloud** matches existing cloud videos by sanitized
name (and size when metadata exists) so old recordings are not uploaded twice.
The sync uses the admin password, not the R2 keys, so it still works when the
upload credentials are broken.

When Cloudflare returns `403 SignatureDoesNotMatch`, the R2 access key and
secret no longer belong to the same token. Create a new R2 API token in
Cloudflare, paste its values in **Configure connection...**, then press
**Retry pending** in UPLOADS: no pending video is lost.
`tests/e2e-upload-history.ps1` exercises this flow against a local HTTPS mock:
two pending videos upload, a forced failure creates a recovery task, and a retry
after the server recovers uploads the third file.

An optional password-protected **admin panel** (Cloudflare Worker or Pages)
lists every upload with its date, duration and size, share counters, and the disabled
and deleted videos. It also serves the links, so disabling or deleting a video
really blocks it. A storage bar at the top compares the used space with the
10 GB included in the R2 Free plan (extra storage at $0.015/GB-month). Each
active video has a small frame thumbnail and a **Preview** button that open an
in-panel player with its quality metadata; **Open watch page** inside the
preview opens the public page in a new tab. Each active video also has an **Edit** button: drag the In/Out
handles (or tap the
timeline) to preview the cut live, download a small clip, or publish it as a new
video with its own share link. Clips are recorded in the browser and show
"Clip sin transcripción" until transcribed.

The panel also has an **Upload video** button: choose any local MP4/WebM, set a
title and a quality preset. **Original** uploads the exact file (up to 100 MB);
**1080p**, **720p** and **480p** re-encode in the browser while the video plays.
Manual uploads show their quality in the panel and "Vídeo subido manualmente"
in the watch page (they have no transcript). This path goes through the Worker
R2 binding, not the app's S3 keys, so it keeps working when automatic uploads
need new credentials.

HUD screenshots saved next to each recording are uploaded with the video and
shown in the Preview gallery. Click a capture to open a full-screen viewer with
previous/next arrows; videos that have captures show a **Screenshots · N** label
in the list, and videos without them show no extra label. The compact row actions are **Preview**, **Share**
and **Edit**; **More settings** holds rename, copy link, disable/enable and
delete. Above each video the panel shows **Transcription** in green when the
transcript is in R2, or **Transcription failed: <reason>** in yellow when it is
missing or the app reported an error; manual uploads and clips show a neutral
"no transcription" note. The **Hex usage** card at the top shows how many videos
and minutes were transcribed and marks the remaining quota as **Unlimited**:
Hex runs locally, is free and has no account, word or minute limit, so there is
no credit balance to run out.

Closing the main window does not quit RECREC: it hides to the notification area
and keeps uploads and transcription running. Use the tray icon's **Open
RECREC** or **Exit RECREC** menu; only Exit fully stops the app.

The TRANSCRIPTION section has an **Upload the video first, then transcribe**
switch (on by default). With it enabled, RECREC finishes the video upload before
it extracts the audio locally, obtains the word-timed text and uploads the
transcript. If the video upload fails, it still transcribes locally so the text
is not lost, and uploads that transcript automatically when the video recovery
task succeeds.

Long recordings are split into about five-minute PCM chunks before calling
Hex's local API, then the word timestamps are merged with their chunk offsets.
This avoids Hex's request-size limit (HTTP 413, resource-exhausted), which is a
local transport limit, not a usage quota.


For a new Cloudflare account, **CLOUD -> Create admin site automatically**
does the whole setup: it creates the R2 bucket, deploys the admin panel to
Pages, connects the bucket, generates the admin password and fills the app
settings. The only manual step is creating a one-time API token with the
prefilled permissions (the dialog opens the Cloudflare form). The token is
used only during setup; RECREC keeps the derived R2 credentials. The first
time you press **Open admin panel**, RECREC shows the generated password and
stores its hash in R2; no Cloudflare secrets are required. The manual Worker
and deployment steps live in
[`cloud/admin-worker`](cloud/admin-worker/README.md).

Every recording link opens a branded **watch page** (`recrec`) with an HTML5
player, a seek bar, a view counter and a right-hand transcription panel. The
transcript groups the text into 5-second blocks (2–3 seconds when the text is
dense) and shows the timestamp next to each block; click a block to seek,
search for a word, copy with timestamps or copy the plain text. Under the title
the watch page shows the resolution, FPS, bitrate and codecs of the file. The
admin panel shows the view count for every video. Videos can be renamed from the admin panel; the custom
title is used on the watch page and in the admin list, while the R2 key stays
underneath.

## Pipeline

```text
WinUI 3 + Windows App SDK
        |
RecordingController (C++20)
        |
        +-- Windows Graphics Capture -> D3D11 texture
        |        |
        |        +-- Direct3D 11 preview (SwapChainPanel)
        |        +-- Media Foundation H.264 encoder
        |
        +-- WASAPI microphone / system loopback
                 |
                 +-- dedicated mixer thread (48 kHz, 2 ch, 16 bit)
                          |
                          +-- queued audio writer -> Media Foundation AAC encoder
                                   |
                                   +-- MP4 file
```

## Audio capture

Audio is the part most sensitive to the machine it runs on, so the capture path
is built to tolerate slow disks, busy CPUs and unusual drivers:

- **Event driven WASAPI** (`AUDCLNT_STREAMFLAGS_EVENTCALLBACK`) instead of
  polling, with the capture threads at `THREAD_PRIORITY_TIME_CRITICAL` inside
  the `Audio` MMCSS task. A late callback is a lost packet; this keeps the loop
  ahead of the engine period (10 ms on most systems).
- **Shared mode with `AUTOCONVERTPCM`** at 48 kHz / 2 ch / 16 bit, so any
  device format (44.1 kHz, float, 6 channels) is converted by Windows.
- **Non blocking audio path**: `Mp4Recorder::WriteAudio` only enqueues the
  sample; a dedicated writer thread performs the blocking
  `SinkWriter::WriteSample`. The capture thread can never be blocked by the
  encoder (that is what used to sound choppy on slower PCs). The queue holds
  up to 5 s and is drained on `Finalize`.
- **Silence fill on a wall clock (QPC)**: WASAPI loopback delivers *no packets
  at all* while the system is silent, and a stalled machine can miss callbacks.
  When no packet arrived for 250 ms the capture inserts silence so the audio
  track stays exactly as long as the video. While the stream is healthy the
  clock is re-anchored, so ordinary device-clock drift never turns into gaps.
- **Device recovery**: `AUDCLNT_E_DEVICE_INVALIDATED` (driver update, device
  change, audio service restart) reopens the endpoint and continues.
- **Fallbacks**: if the microphone fails, recording continues with system
  audio; if the event driven stream is rejected, capture falls back to polling.
- Every session logs a summary (`Audio: mic session 9.4 s, 945 packets,
  453600 frames, 0 discontinuities, 0 gaps filled`) that the automated tests
  and support can read.

See [tests/README.md](tests/README.md) for the automated audio tests and
[tools/audiocheck/README.md](tools/audiocheck/README.md) for the standalone
diagnostic tool.

## Features

- Displays, application windows, and **browser tabs** in a WinUI 3 source picker.
  Selecting a tab activates it before capture. Screens and windows are listed
  in under 200 ms; browser tabs are scanned on a background thread (UI
  Automation, 2.5 s timeout per browser) so a slow or hung browser can never
  freeze the picker.
- GPU-backed live preview using a DXGI composition swap chain.
- MP4 recording through Media Foundation (`H.264` by default, optional
  **HEVC/H.265** for ~40 % smaller files, `AAC` audio).
- Media Foundation hardware transforms are enabled when available
  (Intel Quick Sync, NVIDIA NVENC, AMD AMF); software encoding is the fallback.
- Microphone capture, system-audio loopback, or **microphone + system audio**
  mixed together.
- Sources panel above the preview; preview, inline settings, audio and output
  folder below it.
- **Recommended profile (this PC)** detected from CPU, physical/logical cores,
  RAM and GPUs. It selects 720p/10/6 Mbps on 4-thread or 8 GB machines,
  720p/15/6 Mbps on mid-range machines, and 1080p/30/12 Mbps on 8+ thread
  machines. The Info dialog shows the detected hardware and the reason.
- Profiles: Recommended, Maximum performance, Maximum quality, Custom.
- Source types: displays, application windows, browser tabs, and a **screen
  region** selected visually by dragging a rectangle.
- **Recording countdown**: none, 3, 5, 10 seconds, or a custom value (1-60 s).
- **Floating HUD** (can be shown/hidden in settings): vertical minimalist panel
  with a thick purple border. From top to bottom: recording dot (pulsing while
  recording, steady when paused), elapsed time, microphone button with a level
  dot that pulses with the detected audio, system-audio button (same pulse, click
  cancels or restores system audio), pause/resume, stop, minimize and a drag bar.
  A **red strike-through line** covers the microphone or speaker icon while that
  source is off (clearer than a dimmed icon).
  Minimized mode keeps only the red dot and the expand button. The HUD is
  excluded from the recording (`WDA_EXCLUDEFROMCAPTURE`).
- **Saving and transcription loaders**: a spinner overlay appears while the MP4
  is finalized and while Hex is transcribing.
- **Transcribe right after recording**: when a recording finishes and it had
  audio, Hex detects the spoken language and transcribes automatically. No
  language prompt.
- **Webcam overlay**: circular, always-on-top, draggable bubble captured in
  display and region recordings. If the camera delivers a black frame (closed
  privacy shutter or covered lens) the bubble says "No image" instead of showing
  a mystery black circle.
- **Pause/resume** and **microphone mute** during recording without breaking the
  A/V timeline: paused time is removed from the output.
- **App logo**: `assets\recrec.png` for the header and `assets\recrec.ico` for the
  window/taskbar icon (see `assets\README.txt`).
- **One folder per recording**: every new recording gets its own folder with
  the video, the transcription and the screenshots. The HUD has a camera
  button; each click saves `screenshot-001.png`, `screenshot-002.png`... in
  that folder.
- **Local audio-to-text with word timestamps**: pick an audio or video file and
  get a `.txt` plus a `.json` in the recording folder. Uses [Hex](https://github.com/anomalyco/hex),
  the local speech engine, with Parakeet word timings (the audio is decoded with
  Media Foundation, so no ffmpeg is needed). The engine is optional and only
  runs while a transcription is in progress; nothing is started at launch.
- Inline **settings card** between the preview and the output-folder row:
  - resolution options generated from the selected source
  - 5 / 10 / 15 / 30 / 60 fps
  - **quality**: Light (1.5 Mbps), Normal (3), High (6), Maximum (12)
  - **format**: H.264 (compatible) or HEVC (smaller)
  - estimated size under both controls (`~15 MB per minute (1 GB every 69 min)`)
  - output folder with **Change** and **Open folder**
  - optional filename prompt before saving
  - record-computer-audio toggle
  - English / Spanish language selector (applies after restart)
- The last settings (resolution, fps, quality, folder, language, checkboxes,
  source type, region) are persisted in JSON and restored on startup.
- Info dialog shows CPU, cores/threads, RAM, GPUs, the recommended settings and
  the reasoning used for the current PC.
- Info dialog with the technology stack used by the recorder.
- Settings persisted as JSON in `%LOCALAPPDATA%\Recrec\settings.json`.
- Output name: `<source>_DATE_dd_MM_yyyy.mp4` with duplicate suffixes.
- File Explorer opens and selects the video after stopping.

## Project layout

```text
CMakeLists.txt
CMakePresets.json
build.ps1
app.manifest
config/settings.json
src/
  app/        main, App, RecordingController, Settings, Localization, HardwareInfo
  ui/         MainWindow (WinUI 3 code-only UI), HudWindow, WebcamOverlay
  capture/    source enumeration, WGC frame pool, browser tabs, region selector,
              webcam (Media Foundation)
  graphics/   D3D11 device, SwapChainPanel preview renderer
  audio/      WASAPI capture, loopback, microphone + system mixer
  encoding/   Media Foundation SinkWriter MP4 recorder
  util/       logging
tools/
  audiocheck/ standalone audio diagnostic (recrec-audiocheck.exe)
  release.ps1 version bump + build + installer + update manifest
  publish.ps1 upload the installer and manifest to GitHub Releases
tests/        end to end, audio, A/V, performance and stress suites
```

## Requirements

- Windows 10 2004+ or Windows 11
- Visual Studio 2022 17.13+ with **Desktop development with C++**
  (Visual Studio 2026 works too)
- Windows SDK 10.0.22621
- CMake 3.25+ (the copy bundled with Visual Studio works)
- Windows App SDK 1.7 runtime with the **DDLM** package
- NuGet packages already restored on this machine:
  - `Microsoft.WindowsAppSDK` 1.7.250401001
  - `Microsoft.Windows.CppWinRT` 2.0.240111.5
  - `Microsoft.Web.WebView2` 1.0.2903.40 (metadata only)

If the runtime package exists but unpackaged WinUI apps fail to launch with
`STATEREPOSITORY_E_DEPENDENCY_NOT_RESOLVED`, install the official runtime:

```powershell
winget install Microsoft.WindowsAppRuntime.1.7
# or download WindowsAppRuntimeInstall-x64.exe from aka.ms/windowsappsdk
```

## Build

```powershell
cd C:\Users\dyane\Documents\recrec-native
.\build.ps1
```

Or manually:

```powershell
cmake -S . -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Release -- /m
```

Output: `build\Release\recrec.exe`

The C++/WinRT projections are generated into `build/generated` at configure
time, so no XAML compiler or C# projection step is required.

## Run

```powershell
.\build\Release\recrec.exe
```

The app is unpackaged and bootstraps the Windows App Runtime 1.7.

## Logo

The green app icon lives in:

```text
assets\recrec.png   -> shown in the window header
assets\recrec.ico   -> window, taskbar and installer icon
```

For the published build use `dist\assets\recrec.png` and `dist\assets\recrec.ico`.
A per-user fallback is also supported: `%LOCALAPPDATA%\Recrec\recrec.png` and
`%LOCALAPPDATA%\Recrec\recrec.ico`. See `assets\README.txt`.

## Installer

Build the Windows installer with Inno Setup (per-user, no admin required):

```powershell
& "$env:LOCALAPPDATA\Programs\Inno Setup 6\ISCC.exe" installer\recrec.iss
```

Output: `dist\installer\recrec-setup-<ver>.exe`. It installs to
`%LOCALAPPDATA%\Programs\recrec`, creates Start Menu and desktop shortcuts and
registers an uninstaller. Requirements: Windows 10 2004+ / Windows 11 x64 and
the Windows App Runtime 1.7.

`tools\release.ps1` also builds the **fast installer**: a 2.7 MB setup plus a
`payload` folder next to it (`dist\recrec_<ver>.zip`). An unsigned 67 MB setup
takes a few seconds to start the first time because Windows Defender scans the
whole file; the split version starts in ~2 s. See `docs/installer.md`.

## Updates

recrec checks
`https://github.com/dyyys0ft/RECREC/releases/latest/download/latest.json` five
seconds after startup, then once every 24 hours while it runs. The automatic
check can be turned off in **Settings**. When the manifest has a newer version,
the app shows a dialog with the release notes and three choices: update now,
skip that version, or later. The installer is downloaded with a progress
overlay, verified against the SHA-256 in the manifest and started silently.
"Skip this version" is remembered, so the same release is not offered again
until a newer one exists.

Publish a new version with:

```powershell
powershell -ExecutionPolicy Bypass -File tools\release.ps1 -Version 1.0.15 -Notes "...release notes..."
```

`release.ps1` bumps the version, builds the app and installer, writes
`dist\latest.json` and calls `tools\publish.ps1`, which uploads the installer
first and the manifest last so the updater never points at a missing file. It
uses `GH_TOKEN`/`GITHUB_TOKEN`, or the token stored by Git Credential Manager
(sign in once with `gh auth login`).

## Local transcription with Hex (optional)

recrec turns an audio or video file into a `.txt` and a `.json` without sending
anything online. It uses [Hex](https://github.com/anomalyco/hex), the local
speech engine, and **Media Foundation** to decode the audio, so no ffmpeg is
needed. Hex runs the speech model on your machine; RECREC does not upload the
audio. The engine only runs while you are transcribing; there is no background
service and nothing loads at startup.

Install Hex from <https://anoma.ly/hex> (the installer puts `hex` on the PATH).
RECREC finds `hex.com` or `hex.exe`, turns on Hex Labs' **Timestamps in API
transcripts**, and asks the local Hex service for word timings. If Hex is not
installed, the **Audio to text...** button stays disabled and the card shows a
**Get Hex** button; everything else works the same.

Transcription uses Parakeet v3, which detects the spoken language and returns
word timings. If it is not installed yet, Hex downloads it the first time
(about 739 MB) and RECREC shows the progress.

Supported inputs are the formats Windows can decode: MP4, MOV, AVI, MP3, WAV,
M4A, WMA and the app's own recordings. For FLAC, OGG or Opus, install ffmpeg
(then it is used as a fallback).

The text is saved as `<file>.txt` and the full transcript as `<file>.json`.
The `.json` contains the transcript, segments and every word with its
`startMs`/`endMs`, which the watch page uses to show timestamps and search:

```text
[00:00.720] Hello, world. This is a transcription test.
[00:05.200] ...
```

- New recordings live in their own folder, so the video, the `.txt`, the
  `.json` and the `screenshot-*.png` files stay together.
- Manual files save the transcription next to the input file.
- When the video was uploaded to R2, RECREC uploads `<key>.json` next to it;
  the watch page reads `/transcript/<key>` and shows the text in 5-second
  blocks (2–3 seconds when dense) with clickable timestamps and a word search
  box.

The folder containing the result is opened when the transcription finishes.

## Current implementation notes

- Preview is GPU-composited through `SwapChainPanel`.
- Recording scales on the GPU, converts BGRA to NV12 on the GPU with
  `ID3D11VideoProcessor` (BT.709) and reads back only 1.5 bytes per pixel before
  handing NV12 frames to Media Foundation. Hardware H.264 encoders require NV12,
  so this is what keeps the encode on the GPU. If the video processor is not
  available, the app falls back to a CPU BGRA -> NV12 conversion.
- Measured app CPU on this laptop at 1280x720 / 10 fps with the recommended
  profile: **~2.7% without audio**, **~2.8% with microphone + system audio**,
  **~0.3% idle with preview**. The browser process is separate; Chrome itself can
  use 7-10% CPU while rendering a recorded tab.
- Media Foundation hardware transforms are requested first; the recorder falls
  back to software if the hardware encoder rejects the stream.
- A true zero-copy path (feeding DXGI surfaces straight to the encoder) is the
  next optimization; the current GPU NV12 readback already stays under 3% CPU.
- Window and tab captures are always scaled to a fixed even output size. The
  Windows Graphics Capture frame pool is recreated on the owner thread when the
  window resizes, so resizing during a recording no longer stops it or produces
  mixed frame sizes.
- Browser tabs are discovered through UI Automation. A minimized browser window
  must be restored before its tabs appear in the list.
- HEVC/WebM output selection is not in the native UI yet; the pipeline is
  MP4/H.264/AAC.
- If `Videos\recrec` is blocked (for example by Controlled Folder Access), the
  app falls back to `Documents\recrec` automatically.

## Settings

A sample is in `config/settings.json`. The live file is written to:

```text
%LOCALAPPDATA%\Recrec\settings.json
```

Fields:

```json
{
  "outputDir": "C:\\Users\\<you>\\Videos\\recrec",
  "fps": 10,
  "outputHeight": 720,
  "audioSource": "default",
  "microphoneEnabled": true,
  "autoLevel": true,
  "captureCursor": true,
  "askFileName": false,
  "systemAudio": true,
  "showHud": true,
  "countdownSeconds": 0,
  "webcamEnabled": false,
  "webcamDevice": "",
  "webcamX": 0,
  "webcamY": 0,
  "webcamSize": 220,
  "hudX": 0,
  "hudY": 0,
  "language": "en",
  "lastSourceKind": 0,
  "regionX": 0,
  "regionY": 0,
  "regionW": 0,
  "regionH": 0,
  "bitrate": 3000000,
  "codec": "h264",
  "systemGainDb": 0
}
```

`outputHeight` can be `0` (source), `480`, `720`, or `1080`.
`autoLevel` (default true) keeps the recorded computer audio at the source's
own level. WASAPI loopback is tapped *after* the Windows output volume, so a
recording used to be as quiet as the speakers happened to be set (and as quiet
as the ducking Windows applies while a microphone is in use). The app reads the
endpoint volume in dB and adds it back, so the same source records at the same
level at 20 % or 100 % speaker volume. Set it to false to record the raw
loopback level instead.

`systemGainDb` adds extra gain on top of that (0-36 dB in steps of 6). It is
only needed to make the recording louder than the source itself; a soft
limiter keeps boosted peaks clean. It is also exposed as **Computer audio
level** in the AUDIO section of the UI ("Same as live (automatic)" is 0 dB).
`audioSource` can be `default`, `loopback`, `none`, or a WASAPI endpoint id.
`systemAudio` mixes the default system-audio loopback with the selected
microphone (on by default). `showHud` toggles the floating control.
`countdownSeconds` is `0` (off) or `1`-`60`. `hudX`/`hudY` store the last HUD
position (`0,0` means bottom-right). `language` is `en` or `es` and applies
after restarting the app.
`lastSourceKind` is `0` displays, `1` windows, `2` browser tabs, `3` region.

## File size

Measured with the same 10 s of desktop at 1080p30 (this PC):

| Quality | Format | MB per minute | 1 hour |
|---|---|---|---|
| Maximum 12 Mbps | H.264 | 76 MB | 4.5 GB |
| High 6 Mbps | H.264 | 38 MB | 2.3 GB |
| Normal 3 Mbps | H.264 | 19 MB | 1.1 GB |
| Light 1.5 Mbps | H.264 | 12 MB | 0.7 GB |
| High 6 Mbps | HEVC | 20 MB | 1.2 GB |
| Normal 3 Mbps | HEVC | 10 MB | 0.6 GB |

HEVC asks the encoder for 60 % of the H.264 bitrate (same visual quality) and
uses a regular MP4 instead of the fragmented one, so a crash mid-recording can
leave the file unplayable. H.264 keeps the fragmented MP4 (crash-safe) and plays
everywhere. The UI shows the estimate under the two controls.
