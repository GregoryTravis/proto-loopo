cmake_minimum_required(VERSION 3.22)

# Apple Silicon by default; "x86_64" for Intel, "arm64;x86_64" for universal
# (build.sh --intel / --universal). Set before project(): without it CMake
# builds for the architecture *it* runs as, and the CMake in /usr/local
# (Intel Homebrew) runs under Rosetta, so everything came out x86_64 only.
set(CMAKE_OSX_ARCHITECTURES "arm64" CACHE STRING "Architectures to build")

# Run the compiler and linker natively on Apple Silicon. A process started by
# an Intel (Rosetta) process gets the Intel half of a universal binary, so
# with the Intel CMake/Ninja in /usr/local, Xcode's clang ran under Rosetta.
# Launching each compile/link through Tools/arm64-launch.sh (`arch -arm64`)
# avoids that. (One path, not "arch -arm64": JUCE passes the launcher on to
# its juceaide sub-build, where a space breaks it.)
execute_process(COMMAND sysctl -n hw.optional.arm64 OUTPUT_VARIABLE _loopo2_arm_host
                OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
if(_loopo2_arm_host STREQUAL "1")
    foreach(lang C CXX OBJC OBJCXX)
        set(CMAKE_${lang}_COMPILER_LAUNCHER "${CMAKE_CURRENT_SOURCE_DIR}/Tools/arm64-launch.sh" CACHE STRING "")
        set(CMAKE_${lang}_LINKER_LAUNCHER "${CMAKE_CURRENT_SOURCE_DIR}/Tools/arm64-launch.sh" CACHE STRING "")
    endforeach()
endif()

# Raise this whenever the outputs or parameters change, so hosts re-read them.
project(Loopo2 VERSION 0.2.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_OSX_DEPLOYMENT_TARGET "11.0" CACHE STRING "Minimum macOS version")

# JUCE lives outside the repo (same place v1 used).
set(JUCE_DIR "$ENV{HOME}/JUCE" CACHE PATH "Path to the JUCE checkout")
add_subdirectory("${JUCE_DIR}" "${CMAKE_BINARY_DIR}/JUCE")

# Off by default: a normal build never touches ~/Library/Audio/Plug-Ins.
option(LOOPO2_INSTALL "Copy the plugin into ~/Library/Audio/Plug-Ins after building" OFF)

# Always optimized: dev and release builds differ only in identity.
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

# Identity. "dev" builds are a separate plugin ("Loopo2Dev", code Lp2D), so
# installing one never replaces the real Loopo2, and both can be loaded in
# Logic at once. Release builds are "Loopo2" (code Lop2).
set(LOOPO2_IDENTITY "dev" CACHE STRING "Plugin identity: dev or release")
set_property(CACHE LOOPO2_IDENTITY PROPERTY STRINGS dev release)
if(LOOPO2_IDENTITY STREQUAL "release")
    set(LOOPO2_NAME "Loopo2")
    set(LOOPO2_PLUGIN_CODE "Lop2")
    set(LOOPO2_BUNDLE_ID "com.mrt.loopo2")
elseif(LOOPO2_IDENTITY STREQUAL "dev")
    set(LOOPO2_NAME "Loopo2Dev")
    set(LOOPO2_PLUGIN_CODE "Lp2D")
    set(LOOPO2_BUNDLE_ID "com.mrt.loopo2dev")
else()
    message(FATAL_ERROR "LOOPO2_IDENTITY must be dev or release, not '${LOOPO2_IDENTITY}'")
endif()
message(STATUS "Loopo2: building as ${LOOPO2_NAME} (aumu ${LOOPO2_PLUGIN_CODE} Mrtl), ${CMAKE_BUILD_TYPE}")

# Everything except the plugin wrapper and the editor. Compiled into the
# plugin and into the command-line tools/tests, so those don't need a host.
set(LOOPO2_CORE_SOURCES
    Source/Engine/LoopSample.cpp
    Source/Engine/LoopEngine.cpp
    Source/Engine/TransportTracker.cpp
    Source/Plugin/PluginState.cpp
    Source/Plugin/PluginProcessor.cpp
    Source/Plugin/Diagnostics.cpp)

set(LOOPO2_UI_SOURCES
    Source/UI/PluginEditor.cpp
    Source/UI/KeyRow.cpp)

set(LOOPO2_JUCE_MODULES
    juce::juce_audio_utils
    juce::juce_audio_formats
    juce::juce_audio_processors
    juce::juce_gui_basics)

set(LOOPO2_COMMON_DEFS
    JUCE_WEB_BROWSER=0
    JUCE_USE_CURL=0
    JUCE_USE_FLAC=1)

# ---------------------------------------------------------------------------
# The plugin. Identity is deliberately different from v1 ("SamplerPlugin",
# manufacturer "Manu") so it installs alongside it. The AU export prefix
# differs per identity too: both bundles can be loaded into one Logic
# process, and their Objective-C class names must not clash.
juce_add_plugin(Loopo2
    PRODUCT_NAME "${LOOPO2_NAME}"
    PLUGIN_NAME "${LOOPO2_NAME}"
    COMPANY_NAME "MRT"
    BUNDLE_ID "${LOOPO2_BUNDLE_ID}"
    DESCRIPTION "Beat-synchronized loop sampler"
    PLUGIN_MANUFACTURER_CODE Mrtl
    PLUGIN_CODE ${LOOPO2_PLUGIN_CODE}
    AU_EXPORT_PREFIX ${LOOPO2_NAME}AU
    FORMATS AU VST3 Standalone
    IS_SYNTH TRUE
    NEEDS_MIDI_INPUT TRUE
    NEEDS_MIDI_OUTPUT FALSE
    IS_MIDI_EFFECT FALSE
    EDITOR_WANTS_KEYBOARD_FOCUS FALSE
    AU_MAIN_TYPE kAudioUnitType_MusicDevice
    VST3_CATEGORIES Instrument Sampler
    COPY_PLUGIN_AFTER_BUILD ${LOOPO2_INSTALL})

target_sources(Loopo2 PRIVATE ${LOOPO2_CORE_SOURCES} ${LOOPO2_UI_SOURCES})
target_include_directories(Loopo2 PRIVATE Source)
target_compile_definitions(Loopo2 PUBLIC ${LOOPO2_COMMON_DEFS} JUCE_VST3_CAN_REPLACE_VST2=0)
target_link_libraries(Loopo2
    PRIVATE ${LOOPO2_JUCE_MODULES}
    PUBLIC juce::juce_recommended_config_flags
           juce::juce_recommended_lto_flags
           juce::juce_recommended_warning_flags)

# ---------------------------------------------------------------------------
# Command-line tools. They compile the same core (and UI, because the
# processor creates its editor) directly, so they need no host.
function(loopo2_console_app name)
    juce_add_console_app(${name} PRODUCT_NAME ${name})
    target_sources(${name} PRIVATE ${ARGN} ${LOOPO2_CORE_SOURCES} ${LOOPO2_UI_SOURCES})
    target_include_directories(${name} PRIVATE Source Tools)
    target_compile_definitions(${name} PRIVATE ${LOOPO2_COMMON_DEFS}
        JUCE_STANDALONE_APPLICATION=1
        JUCE_PLUGINHOST_VST3=1
        JUCE_PLUGINHOST_AU=1)
    target_link_libraries(${name}
        PRIVATE ${LOOPO2_JUCE_MODULES}
        PUBLIC juce::juce_recommended_config_flags
               juce::juce_recommended_warning_flags)
endfunction()

loopo2_console_app(loopo2-render
    Tools/render/RenderMain.cpp
    Tools/render/MidiTimeline.cpp
    Tools/render/Fixtures.cpp
    Tools/render/HostedState.cpp
    Tools/render/AllocCounter.cpp
    Tools/render/AuRegistration.cpp)

# `--plugin au` / `--plugin vst3` mean this build's own bundles.
target_compile_definitions(loopo2-render PRIVATE
    "LOOPO2_BUILT_AU=\"$<TARGET_BUNDLE_DIR:Loopo2_AU>\""
    "LOOPO2_BUILT_VST3=\"$<TARGET_BUNDLE_DIR:Loopo2_VST3>\"")
add_dependencies(loopo2-render Loopo2_AU Loopo2_VST3)

loopo2_console_app(loopo2-compare
    Tools/compare/CompareMain.cpp)

# Drives the AU through the raw AudioUnit API the way a DAW might (buses
# pulled one by one, odd block sizes, repeated or frozen positions, reset,
# other threads) and checks the audio. See Tools/hostsim/HostSimMain.cpp.
loopo2_console_app(loopo2-hostsim
    Tools/hostsim/HostSimMain.cpp
    Tools/render/AuRegistration.cpp)
target_compile_definitions(loopo2-hostsim PRIVATE
    LOOPO2_PLUGIN_CODE="${LOOPO2_PLUGIN_CODE}"
    "LOOPO2_BUILT_AU=\"$<TARGET_BUNDLE_DIR:Loopo2_AU>\"")
add_dependencies(loopo2-hostsim Loopo2_AU)
# Drives the built AU the way a host might (frozen or jittery positions, buses
# pulled separately, changing block sizes, reset, state calls from another
# thread...) and checks the output for breaks. See the top of HostSimMain.cpp.
add_test(NAME hostsim-au COMMAND loopo2-hostsim --plugin dev)

loopo2_console_app(loopo2-tests
    Tests/TestMain.cpp
    Tests/EngineTests.cpp
    Tests/StateTests.cpp
    Tests/ProcessorTests.cpp
    Tests/EditTests.cpp
    Tests/DiagnosticsTests.cpp
    Tools/render/MidiTimeline.cpp
    Tests/TimelineTests.cpp)

# ---------------------------------------------------------------------------
# Tests: `ctest` from the build dir (or ./build.sh --test).
enable_testing()

add_test(NAME unit COMMAND loopo2-tests)

set(LOOPO2_FIXTURES_DIR "${CMAKE_BINARY_DIR}/fixtures")
set(LOOPO2_GOLDEN_DIR   "${CMAKE_CURRENT_SOURCE_DIR}/Tests/golden")
set(LOOPO2_RENDER_DIR   "${CMAKE_BINARY_DIR}/renders")

add_test(NAME make-fixtures COMMAND loopo2-render make-fixtures "${LOOPO2_FIXTURES_DIR}")
set_tests_properties(make-fixtures PROPERTIES FIXTURES_SETUP loopo2_fixtures)

include(Tests/GoldenCases.cmake)

# The audio thread must never touch the heap: every note held, at a small
# block size, with tempo changes; through the built-in processor, and through
# the real AU (JUCE's AU wrapper would malloc every block at >= 32 channels,
# which is why there are 15 stereo outputs, not 16).
add_test(NAME no-alloc
         COMMAND loopo2-render --loop C2=${LOOPO2_FIXTURES_DIR}/loop-a.wav
                               --loop D2=${LOOPO2_FIXTURES_DIR}/loop-b.wav
                               --loop E2=${LOOPO2_FIXTURES_DIR}/loop-c.wav
                               --route D2=3-4 --speed E2=4x
                               --midi ${LOOPO2_FIXTURES_DIR}/tempo-change.mid
                               --hold-all --block 32 --bench --require-no-alloc)
set_tests_properties(no-alloc PROPERTIES FIXTURES_REQUIRED loopo2_fixtures)
add_test(NAME no-alloc-au
         COMMAND loopo2-render --plugin au
                               --loop C2=${LOOPO2_FIXTURES_DIR}/loop-a.wav
                               --loop D2=${LOOPO2_FIXTURES_DIR}/loop-b.wav
                               --route D2=3-4
                               --midi ${LOOPO2_FIXTURES_DIR}/tempo-change.mid
                               --hold-all --block 32 --bench --require-no-alloc)
set_tests_properties(no-alloc-au PROPERTIES FIXTURES_REQUIRED loopo2_fixtures)
