cmake_minimum_required(VERSION 3.22)

project(FakePiano VERSION 0.6.0 LANGUAGES C CXX)

include(CTest)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(APPLE AND NOT CMAKE_OSX_DEPLOYMENT_TARGET)
    set(CMAKE_OSX_DEPLOYMENT_TARGET "11.0" CACHE STRING "Minimum macOS version" FORCE)
endif()

include(FetchContent)

set(JUCE_DIR "" CACHE PATH "Path to a JUCE source checkout")

if(JUCE_DIR)
    add_subdirectory("${JUCE_DIR}" "${CMAKE_BINARY_DIR}/JUCE")
elseif(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/../JUCE/CMakeLists.txt")
    add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/../JUCE" "${CMAKE_BINARY_DIR}/JUCE")
else()
    FetchContent_Declare(juce
        URL https://github.com/juce-framework/JUCE/archive/refs/tags/8.0.9.tar.gz
        URL_HASH SHA256=5203f2509d7bf0a907f89dcc40ecbf875b44102aa86f0acf2003d2a633078450
        DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
    FetchContent_MakeAvailable(juce)
endif()

FetchContent_Declare(clap-juce-extensions
    GIT_REPOSITORY https://github.com/free-audio/clap-juce-extensions.git
    GIT_TAG 3837f4a6ed2ab0ba46aba69ae5b7041c7c64ce74)
FetchContent_MakeAvailable(clap-juce-extensions)

add_library(FakePianoCore STATIC
    Source/DSP/FeltPianoEngine.cpp
    Source/DSP/FeltPianoEngine.h
    Source/DSP/DeterministicRng.h)

target_include_directories(FakePianoCore PUBLIC Source)
target_compile_features(FakePianoCore PUBLIC cxx_std_20)

if(MSVC)
    target_compile_options(FakePianoCore PRIVATE /W4)
else()
    target_compile_options(FakePianoCore PRIVATE -Wall -Wextra -Wpedantic)
endif()

juce_add_plugin(FakePiano
    COMPANY_NAME "SpaceKidLabs"
    BUNDLE_ID "com.openfeltlab.fakepiano"
    PLUGIN_MANUFACTURER_CODE OFLb
    PLUGIN_CODE FkPn
    FORMATS VST3 AU
    PRODUCT_NAME "FakePiano"
    DESCRIPTION "A sample-free procedural felt piano"
    IS_SYNTH TRUE
    NEEDS_MIDI_INPUT TRUE
    NEEDS_MIDI_OUTPUT FALSE
    IS_MIDI_EFFECT FALSE
    COPY_PLUGIN_AFTER_BUILD FALSE
    VST3_CATEGORIES Instrument Synth)

juce_generate_juce_header(FakePiano)

target_sources(FakePiano PRIVATE
    Source/PluginEditor.cpp
    Source/PluginEditor.h
    Source/PluginProcessor.cpp
    Source/PluginProcessor.h
    Source/Presets.cpp
    Source/Presets.h
    Source/PreparationState.h
    Source/UI/KeyShapes.h
    Source/UI/UpdateBanner.cpp
    Source/UI/UpdateBanner.h
    ThirdParty/mts-esp/libMTSClient.cpp
    ThirdParty/mts-esp/libMTSClient.h)
target_include_directories(FakePiano PRIVATE ThirdParty/mts-esp)
# Vendored unmodified; its warnings are not ours.
set_source_files_properties(ThirdParty/mts-esp/libMTSClient.cpp PROPERTIES COMPILE_OPTIONS "-w")

# The editor's piano, rendered in Blender by Tools/gui-render/fakepiano_player.py
juce_add_binary_data(FakePianoUiAssets SOURCES
    Resources/ui/backdrop@2x.png
    Resources/ui/white-down@2x.png
    Resources/ui/black-down@2x.png)

target_compile_definitions(FakePiano PUBLIC
    JUCE_REPORT_APP_USAGE=0
    JUCE_USE_CURL=0
    JUCE_WEB_BROWSER=0
    JUCE_VST3_CAN_REPLACE_VST2=0)

target_link_libraries(FakePiano PRIVATE
    FakePianoCore
    FakePianoUiAssets
    juce::juce_audio_utils
    juce::juce_recommended_config_flags
    juce::juce_recommended_lto_flags
    juce::juce_recommended_warning_flags)

clap_juce_extensions_plugin(TARGET FakePiano
    CLAP_ID "com.openfeltlab.fakepiano"
    CLAP_FEATURES instrument synthesizer stereo)

if(APPLE)
    add_custom_command(TARGET FakePiano_VST3 POST_BUILD
        COMMAND /usr/bin/codesign --force --deep --sign -
                "$<TARGET_BUNDLE_DIR:FakePiano_VST3>"
        COMMENT "Ad-hoc signing FakePiano VST3 after manifest generation"
        VERBATIM)
    add_custom_command(TARGET FakePiano_CLAP POST_BUILD
        COMMAND /usr/bin/codesign --force --deep --sign -
                "$<TARGET_BUNDLE_DIR:FakePiano_CLAP>"
        COMMENT "Ad-hoc signing FakePiano CLAP"
        VERBATIM)
    add_custom_command(TARGET FakePiano_AU POST_BUILD
        COMMAND /usr/bin/codesign --force --deep --sign -
                "$<TARGET_BUNDLE_DIR:FakePiano_AU>"
        COMMENT "Ad-hoc signing FakePiano AU"
        VERBATIM)
endif()

add_executable(FakePianoRender
    Tools/OfflineRenderer.cpp)
target_link_libraries(FakePianoRender PRIVATE
    FakePianoCore
    juce::juce_audio_formats
    juce::juce_audio_basics
    juce::juce_core
    juce::juce_recommended_config_flags
    juce::juce_recommended_warning_flags)

# Saves a PNG of the editor, for checking the look without a DAW:
#   FakePianoEditorSnapshot out.png [scale] [midi notes to hold...]
add_executable(FakePianoEditorSnapshot
    Tools/EditorSnapshot.cpp)
target_link_libraries(FakePianoEditorSnapshot PRIVATE
    FakePiano
    juce::juce_recommended_config_flags)
target_include_directories(FakePianoEditorSnapshot PRIVATE
    $<TARGET_PROPERTY:FakePiano,INCLUDE_DIRECTORIES>)
target_compile_definitions(FakePianoEditorSnapshot PRIVATE
    $<TARGET_PROPERTY:FakePiano,COMPILE_DEFINITIONS>)

# Plays the real processor under an MTS-ESP master and checks its pitch:
#   FakePianoMtsCheck   (macOS; needs the MTS-ESP runtime installed)
if(APPLE)
    add_executable(FakePianoMtsCheck
        Tools/MtsCheck.cpp)
    target_link_libraries(FakePianoMtsCheck PRIVATE
        FakePiano
        juce::juce_recommended_config_flags)
    target_include_directories(FakePianoMtsCheck PRIVATE
        $<TARGET_PROPERTY:FakePiano,INCLUDE_DIRECTORIES>)
    target_compile_definitions(FakePianoMtsCheck PRIVATE
        $<TARGET_PROPERTY:FakePiano,COMPILE_DEFINITIONS>)
endif()

# Saves and restores a prepared session and checks it sounds the same:
#   FakePianoStateCheck
add_executable(FakePianoStateCheck
    Tools/StateCheck.cpp)
target_link_libraries(FakePianoStateCheck PRIVATE
    FakePiano
    juce::juce_recommended_config_flags)
target_include_directories(FakePianoStateCheck PRIVATE
    $<TARGET_PROPERTY:FakePiano,INCLUDE_DIRECTORIES>)
target_compile_definitions(FakePianoStateCheck PRIVATE
    $<TARGET_PROPERTY:FakePiano,COMPILE_DEFINITIONS>)

add_executable(FakePianoBenchmark
    Tools/EngineBenchmark.cpp)
target_link_libraries(FakePianoBenchmark PRIVATE FakePianoCore)

if(BUILD_TESTING)
    add_executable(FakePianoTests
        Tests/EngineTests.cpp)
    target_link_libraries(FakePianoTests PRIVATE FakePianoCore)
    add_test(NAME FakePianoEngineTests COMMAND FakePianoTests)
endif()
