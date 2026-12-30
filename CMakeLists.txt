cmake_minimum_required(VERSION 3.22)

# macOS Apple Silicon 専用（arm64 のみ、最低 macOS 12.3 Monterey。ScreenCaptureKit が 12.3+）
# project() より前に書く。project() が空の値でキャッシュに登録するため、後に書くと効かず、
# ビルドした Mac の macOS が最低バージョンになる。既存のビルドフォルダに空の値が
# 残っていても反映されるよう、空のときは FORCE で上書きする。
# Release ワークフローが、配布物の minos がこの値と一致するかを検査する。
set(DAWCAST_MACOS_MIN_VERSION "12.3")
if(NOT CMAKE_OSX_DEPLOYMENT_TARGET)
    set(CMAKE_OSX_DEPLOYMENT_TARGET "${DAWCAST_MACOS_MIN_VERSION}"
        CACHE STRING "Oldest macOS version the binaries run on." FORCE)
endif()
if(NOT CMAKE_OSX_ARCHITECTURES)
    set(CMAKE_OSX_ARCHITECTURES "arm64" CACHE STRING "Build arm64 only" FORCE)
endif()

project(DawCast VERSION 0.2.1)

# 配布するファイルの名前とタグに付ける（例: 0.2.0-beta）。正式版では空にする。
# プラグイン自体のバージョンには数字しか使えないので、上の VERSION には書けない
set(DAWCAST_VERSION_SUFFIX "-beta")

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# SonarQube用のコンパイルコマンド出力
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# JUCEのパスを指定（CI では -DJUCE_PATH=... で上書き）
set(JUCE_PATH "/Volumes/AUDITIVE/development/JUCE" CACHE PATH "Path to JUCE")
add_subdirectory(${JUCE_PATH} JUCE)

# 配布ビルド設定: Hardened Runtime + entitlements
# 開発時はデフォルト OFF（毎ビルドの再署名は TCC をリセットするため）。
# CI/配布ビルドでは -DDAWCAST_DISTRIBUTION=ON を指定する。
option(DAWCAST_DISTRIBUTION "Enable Hardened Runtime and entitlements for distribution" OFF)

if(DAWCAST_DISTRIBUTION)
    set(DAWCAST_HARDENED_RUNTIME TRUE)
else()
    set(DAWCAST_HARDENED_RUNTIME FALSE)
endif()

# ─── VST プラグイン（DawCastPlugin） ──────────────────────────────

juce_add_plugin(DawCastPlugin
    COMPANY_NAME "Auditive"
    IS_SYNTH FALSE
    NEEDS_MIDI_INPUT FALSE
    NEEDS_MIDI_OUTPUT FALSE
    IS_MIDI_EFFECT FALSE
    EDITOR_WANTS_KEYBOARD_FOCUS FALSE
    COPY_PLUGIN_AFTER_BUILD FALSE
    PLUGIN_MANUFACTURER_CODE AudI
    PLUGIN_CODE DwCt
    BUNDLE_ID "com.auditive.dawcast"
    FORMATS AU VST3
    PRODUCT_NAME "DawCast"
    HARDENED_RUNTIME_ENABLED ${DAWCAST_HARDENED_RUNTIME}
)

target_sources(DawCastPlugin
    PRIVATE
        Source/PluginProcessor.cpp
        Source/PluginEditor.cpp
        Source/ExtraWindowsPanel.cpp
        Source/DSP/AudioRingBuffer.cpp
        Source/DSP/IPCClient.cpp
        Source/DSP/RecorderAppLauncher.cpp
)

target_compile_definitions(DawCastPlugin
    PUBLIC
        JUCE_WEB_BROWSER=0
        JUCE_USE_CURL=0
        JUCE_VST3_CAN_REPLACE_VST2=0
)

target_include_directories(DawCastPlugin
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/Source
)

target_link_libraries(DawCastPlugin
    PRIVATE
        juce::juce_audio_utils
    PUBLIC
        juce::juce_recommended_config_flags
        juce::juce_recommended_lto_flags
        juce::juce_recommended_warning_flags
)

# ─── 録画アプリ（DawCastRecorder） ───────────────────────────────

juce_add_gui_app(DawCastRecorder
    BUNDLE_ID "com.auditive.dawcast.recorder"
    PRODUCT_NAME "DawCastRecorder"
    HARDENED_RUNTIME_ENABLED ${DAWCAST_HARDENED_RUNTIME}
    HARDENED_RUNTIME_OPTIONS "com.apple.security.device.screen-capture"
    PLIST_TO_MERGE "<plist version=\"1.0\"><dict><key>NSScreenCaptureUsageDescription</key><string>DawCastRecorder needs screen recording permission to capture the screen while recording your DAW session.</string><key>LSUIElement</key><true/></dict></plist>"
)

target_sources(DawCastRecorder
    PRIVATE
        Source/Recorder/Main.cpp
        Source/Recorder/RecorderApp.cpp
        Source/Recorder/CaptureTrack.cpp
        Source/Recorder/AudioFileTrack.cpp
        Source/Recorder/CaptureBudget.cpp
        Source/Recorder/ScreenRecorder.mm
        Source/Recorder/RegionSelectorWindow.mm
        Source/Recorder/RecordingBorderWindow.mm
        Source/Recorder/AudioReceiver.cpp
        Source/Recorder/FFmpegMuxer.cpp
        Source/Recorder/IPCServer.cpp
        Source/Recorder/OutputManager.cpp
)

target_compile_definitions(DawCastRecorder
    PRIVATE
        JUCE_WEB_BROWSER=0
        JUCE_USE_CURL=0
        DAWCAST_VERSION_STRING="${PROJECT_VERSION}"
)

target_include_directories(DawCastRecorder
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/Source
)

# FFmpeg: 必要な機能だけを静的ライブラリとして自前でビルドしてリンクする。
# Homebrew の dylib にリンクすると、brew upgrade や配布先の環境で
# 録画アプリが起動しなくなるため（理由の詳細は cmake/build_ffmpeg.sh）。
# 初回の configure でダウンロードとビルドを行い（数分）、以降はビルド済みなら何もしない。
set(DAWCAST_FFMPEG_PREFIX "${CMAKE_CURRENT_SOURCE_DIR}/third_party/ffmpeg"
    CACHE PATH "Install prefix of the static FFmpeg built by cmake/build_ffmpeg.sh")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/cmake/build_ffmpeg.sh")
execute_process(
    COMMAND "${CMAKE_CURRENT_SOURCE_DIR}/cmake/build_ffmpeg.sh"
        "${DAWCAST_FFMPEG_PREFIX}"
        "${CMAKE_CURRENT_SOURCE_DIR}/third_party/ffmpeg-src"
        "${CMAKE_OSX_DEPLOYMENT_TARGET}"
    RESULT_VARIABLE DAWCAST_FFMPEG_BUILD_RESULT
)
if(NOT DAWCAST_FFMPEG_BUILD_RESULT EQUAL 0)
    message(FATAL_ERROR "Failed to build FFmpeg (cmake/build_ffmpeg.sh)")
endif()

target_include_directories(DawCastRecorder
    PRIVATE
        ${DAWCAST_FFMPEG_PREFIX}/include
)

# ScreenRecorder.mm は ARC（自動参照カウント）が必要
set_source_files_properties(Source/Recorder/ScreenRecorder.mm
    PROPERTIES COMPILE_FLAGS "-fobjc-arc")
set_source_files_properties(Source/Recorder/RegionSelectorWindow.mm
    PROPERTIES COMPILE_FLAGS "-fobjc-arc")
set_source_files_properties(Source/Recorder/RecordingBorderWindow.mm
    PROPERTIES COMPILE_FLAGS "-fobjc-arc")

target_link_libraries(DawCastRecorder
    PRIVATE
        juce::juce_audio_utils
        "-framework ScreenCaptureKit"
        "-framework VideoToolbox"
        "-framework AudioToolbox"
        "-framework AVFoundation"
        "-framework CoreMedia"
        "-framework CoreVideo"
        "-framework Metal"
        # 静的ライブラリは依存される側を後に並べる（pkg-config --static --libs の順）
        "${DAWCAST_FFMPEG_PREFIX}/lib/libavformat.a"
        "${DAWCAST_FFMPEG_PREFIX}/lib/libavcodec.a"
        "${DAWCAST_FFMPEG_PREFIX}/lib/libswresample.a"
        "${DAWCAST_FFMPEG_PREFIX}/lib/libavutil.a"
        "-framework CoreFoundation"
        "-framework CoreServices"
        m
    PUBLIC
        juce::juce_recommended_config_flags
        juce::juce_recommended_lto_flags
        juce::juce_recommended_warning_flags
)

# ─── パッケージング: DawCastRecorder.app を VST3 バンドルに同梱 ─

# ─── 配布ビルド: Hardened Runtime + entitlements で署名し直す ─
if(DAWCAST_DISTRIBUTION)
    add_custom_command(TARGET DawCastRecorder POST_BUILD
        COMMAND /usr/bin/codesign --force --sign -
            --options runtime
            --entitlements "${CMAKE_CURRENT_BINARY_DIR}/DawCastRecorder_artefacts/JuceLibraryCode/DawCastRecorder.entitlements"
            --deep
            "$<TARGET_BUNDLE_DIR:DawCastRecorder>"
        COMMENT "Re-signing DawCastRecorder.app with Hardened Runtime"
        VERBATIM
    )
endif()

# ─── 開発時署名: 自己署名証明書 "DawCast Dev" を使用 ─────────────────────────
# ad-hoc 署名（--sign -）はビルドごとに CDHash が変わり TCC が毎回ダイアログを出す。
# 自己署名証明書なら TCC が「証明書アンカー + Bundle ID」で追跡するため
# コードを変更してリビルドしてもダイアログが再表示されない。
# 配布ビルド（DAWCAST_DISTRIBUTION=ON）は上の POST_BUILD で署名するため影響なし。
if(NOT DAWCAST_DISTRIBUTION)
    # ビルド時は ad-hoc 署名（パスワード不要）。
    # TCC が必要な "DawCast Dev" 署名は make install 時に実施する。
    set_target_properties(DawCastRecorder PROPERTIES
        XCODE_ATTRIBUTE_CODE_SIGN_IDENTITY "-"
        XCODE_ATTRIBUTE_CODE_SIGN_STYLE "Manual"
    )
endif()

# VST3 ビルド前に DawCastRecorder のビルドを保証する
add_dependencies(DawCastPlugin_VST3 DawCastRecorder)
add_dependencies(DawCastPlugin_AU DawCastRecorder)

add_custom_command(TARGET DawCastPlugin_VST3 POST_BUILD
    # DawCastRecorder.app を VST3 ビルドアーティファクトに同梱する。
    # make install がここからコピーするため、インストール・署名は行わない。
    COMMAND ${CMAKE_COMMAND} -E make_directory
        "$<TARGET_FILE_DIR:DawCastPlugin_VST3>/../Resources/DawCastRecorder.app"
    COMMAND /usr/bin/rsync -a --delete --checksum
        "$<TARGET_BUNDLE_DIR:DawCastRecorder>/"
        "$<TARGET_FILE_DIR:DawCastPlugin_VST3>/../Resources/DawCastRecorder.app/"
    COMMENT "Embedding DawCastRecorder.app into VST3 build artifact"
    VERBATIM
)

# ─── パッケージング: DawCastRecorder.app を AU バンドルに同梱 ────
add_custom_command(TARGET DawCastPlugin_AU POST_BUILD
    # DawCastRecorder.app を AU ビルドアーティファクトに同梱する。
    # make install がここからコピーするため、インストール・署名は行わない。
    COMMAND ${CMAKE_COMMAND} -E make_directory
        "$<TARGET_FILE_DIR:DawCastPlugin_AU>/../Resources/DawCastRecorder.app"
    COMMAND /usr/bin/rsync -a --delete --checksum
        "$<TARGET_BUNDLE_DIR:DawCastRecorder>/"
        "$<TARGET_FILE_DIR:DawCastPlugin_AU>/../Resources/DawCastRecorder.app/"
    COMMENT "Embedding DawCastRecorder.app into AU build artifact"
    VERBATIM
)

# ─── Unit Tests ───────────────────────────────────────────────

include(FetchContent)
FetchContent_Declare(
    Catch2
    GIT_REPOSITORY https://github.com/catchorg/Catch2.git
    GIT_TAG        v3.7.1
    GIT_SHALLOW    TRUE
)
FetchContent_MakeAvailable(Catch2)

enable_testing()
include(CTest)

juce_add_console_app(DawCastTests PRODUCT_NAME "DawCastTests")
target_sources(DawCastTests PRIVATE
    Source/DSP/AudioRingBuffer.cpp
    Source/DSP/IPCClient.cpp
    Source/DSP/RecorderAppLauncher.cpp
    Source/PluginProcessor.cpp
    Source/PluginEditor.cpp
    Source/ExtraWindowsPanel.cpp
    # Tests/TestAudioRingBuffer.cpp  # 追加予定
)
target_compile_definitions(DawCastTests PRIVATE
    JUCE_USE_CURL=0
    JUCE_WEB_BROWSER=0
    JucePlugin_Name="DawCast"
    JucePlugin_VersionString="${PROJECT_VERSION}"
)
target_include_directories(DawCastTests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/Source
)
target_link_libraries(DawCastTests
    PRIVATE
        Catch2::Catch2WithMain
        juce::juce_audio_utils
        juce::juce_recommended_config_flags
)

# ── Coverage instrumentation (llvm source-based) ──
target_compile_options(DawCastTests PRIVATE
    -fprofile-instr-generate -fcoverage-mapping)
target_link_options(DawCastTests PRIVATE
    -fprofile-instr-generate -fcoverage-mapping)

include(Catch)
catch_discover_tests(DawCastTests DISCOVERY_MODE PRE_TEST)
