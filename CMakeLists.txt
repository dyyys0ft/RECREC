cmake_minimum_required(VERSION 3.25)
project(recrec_native VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

set(NUGET "$ENV{USERPROFILE}/.nuget/packages")
set(WASDK "${NUGET}/microsoft.windowsappsdk/1.7.250401001")
set(CPPWINRT "${NUGET}/microsoft.windows.cppwinrt/2.0.240111.5/bin/cppwinrt.exe")
set(WEBVIEW2_WINMD "${NUGET}/microsoft.web.webview2/1.0.2903.40/lib/Microsoft.Web.WebView2.Core.winmd")
set(GENERATED "${CMAKE_BINARY_DIR}/generated")

if(NOT EXISTS "${CPPWINRT}")
    message(FATAL_ERROR "C++/WinRT not found at ${CPPWINRT}. Restore NuGet packages first.")
endif()

if(NOT EXISTS "${GENERATED}/winrt/Microsoft.UI.Xaml.Controls.h")
    message(STATUS "Generating C++/WinRT projections...")
    execute_process(
        COMMAND "${CPPWINRT}"
            -input sdk
            -input "${WASDK}/lib/uap10.0"
            -input "${WASDK}/lib/uap10.0.18362"
            -input "${WASDK}/lib/uap10.0.17763"
            -input "${WEBVIEW2_WINMD}"
            -output "${GENERATED}"
            -overwrite
        RESULT_VARIABLE CPPWINRT_RESULT)
    if(NOT CPPWINRT_RESULT EQUAL 0)
        message(FATAL_ERROR "cppwinrt failed with ${CPPWINRT_RESULT}")
    endif()
endif()

set(RECREC_SOURCES
    src/app/main.cpp
    src/app/App.cpp
    src/app/RecordingController.cpp
    src/app/Updater.cpp
    src/app/Settings.cpp
    src/app/AdminAuth.cpp
    src/app/CloudflareSetup.cpp
    src/app/VideoTools.cpp
    src/app/UploadHistory.cpp
    src/app/Transcriber.cpp
    src/app/Localization.cpp
    src/app/HardwareInfo.cpp
    src/net/R2Uploader.cpp
    src/net/CloudAdminClient.cpp
    src/ui/CloudSettingsDialog.cpp
    src/ui/CloudflareSetupDialog.cpp
    src/util/Log.cpp
    src/ui/MainWindow.cpp
    src/ui/TrayIcon.cpp
    src/ui/HudWindow.cpp
    src/ui/WebcamOverlay.cpp
    src/ui/SourcePicker.cpp
    src/capture/SourceEnumerator.cpp
    src/capture/WgcCapture.cpp
    src/capture/RegionSelector.cpp
    src/capture/WebcamCapture.cpp
    src/graphics/D3DContext.cpp
    src/graphics/FrameScaler.cpp
    src/graphics/Nv12Converter.cpp
    src/graphics/PreviewRenderer.cpp
    src/audio/WasapiCapture.cpp
    src/audio/AudioMixer.cpp
    src/encoding/Mp4Recorder.cpp
)

add_executable(recrec WIN32 ${RECREC_SOURCES} app.manifest)

target_include_directories(recrec PRIVATE
    "${CMAKE_SOURCE_DIR}/src"
    "${CMAKE_SOURCE_DIR}/resources"
    "${GENERATED}"
    "${WASDK}/include"
)

target_compile_definitions(recrec PRIVATE
    UNICODE
    _UNICODE
    WIN32_LEAN_AND_MEAN
    NOMINMAX
    _WIN32_WINNT=0x0A00
)

target_compile_options(recrec PRIVATE
    /EHsc
    /permissive-
    /Zc:__cplusplus
    /utf-8
    /MP
)

target_link_directories(recrec PRIVATE "${WASDK}/lib/win10-x64")

if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/assets/recrec.ico")
    target_sources(recrec PRIVATE resources/app.rc)
    set_source_files_properties(resources/app.rc PROPERTIES OBJECT_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/assets/recrec.ico")
endif()

target_link_libraries(recrec PRIVATE
    windowsapp
    d3d11
    dxgi
    d3dcompiler
    dwmapi
    comctl32
    mf
    mfplat
    mfreadwrite
    mfuuid
    wmcodecdspuuid
    ole32
    oleaut32
    uuid
    advapi32
    shell32
    shlwapi
    propsys
    windowscodecs
    runtimeobject
    avrt
    uiautomationcore
    winhttp
    bcrypt
    Microsoft.WindowsAppRuntime.Bootstrap
)

add_custom_command(TARGET recrec POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${WASDK}/runtimes/win-x64/native/Microsoft.WindowsAppRuntime.Bootstrap.dll"
        "$<TARGET_FILE_DIR:recrec>"
)

set_property(DIRECTORY PROPERTY VS_STARTUP_PROJECT recrec)

