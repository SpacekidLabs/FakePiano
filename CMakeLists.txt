cmake_minimum_required(VERSION 3.22)

project(AdditivePiano VERSION 0.6.0 LANGUAGES C CXX)

include(CTest)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(APPLE AND NOT CMAKE_OSX_DEPLOYMENT_TARGET)
    set(CMAKE_OSX_DEPLOYMENT_TARGET "11.0" CACHE STRING "Minimum macOS version" FORCE)
endif()

set(JUCE_DIR "" CACHE PATH "Path to a JUCE source checkout")

if(JUCE_DIR)
    add_subdirectory("${JUCE_DIR}" "${CMAKE_BINARY_DIR}/JUCE")
elseif(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/../JUCE/CMakeLists.txt")
    add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/../JUCE" "${CMAKE_BINARY_DIR}/JUCE")
else()
    message(FATAL_ERROR
        "JUCE was not found. Clone JUCE next to this repository or configure with "
        "-DJUCE_DIR=/absolute/path/to/JUCE")
endif()

add_library(AdditivePianoCore STATIC
    Source/DSP/FeltPianoEngine.cpp
    Source/DSP/FeltPianoEngine.h
    Source/DSP/DeterministicRng.h)

target_include_directories(AdditivePianoCore PUBLIC Source)
target_compile_features(AdditivePianoCore PUBLIC cxx_std_20)

if(MSVC)
    target_compile_options(AdditivePianoCore PRIVATE /W4)
else()
    target_compile_options(AdditivePianoCore PRIVATE -Wall -Wextra -Wpedantic)
endif()

juce_add_plugin(AdditivePiano
    COMPANY_NAME "Open Felt Lab"
    BUNDLE_ID "com.openfeltlab.additivepiano"
    PLUGIN_MANUFACTURER_CODE AdPn
    PLUGIN_CODE FlPi
    FORMATS AU VST3
    PRODUCT_NAME "Additive Piano"
    DESCRIPTION "A sample-free procedural felt piano"
    IS_SYNTH TRUE
    NEEDS_MIDI_INPUT TRUE
    NEEDS_MIDI_OUTPUT FALSE
    IS_MIDI_EFFECT FALSE
    COPY_PLUGIN_AFTER_BUILD FALSE
    VST3_CATEGORIES Instrument Synth)

juce_generate_juce_header(AdditivePiano)

target_sources(AdditivePiano PRIVATE
    Source/PluginEditor.cpp
    Source/PluginEditor.h
    Source/PluginProcessor.cpp
    Source/PluginProcessor.h)

target_compile_definitions(AdditivePiano PUBLIC
    JUCE_REPORT_APP_USAGE=0
    JUCE_USE_CURL=0
    JUCE_WEB_BROWSER=0
    JUCE_VST3_CAN_REPLACE_VST2=0)

target_link_libraries(AdditivePiano PRIVATE
    AdditivePianoCore
    juce::juce_audio_utils
    juce::juce_recommended_config_flags
    juce::juce_recommended_lto_flags
    juce::juce_recommended_warning_flags)

if(APPLE)
    add_custom_command(TARGET AdditivePiano_VST3 POST_BUILD
        COMMAND /usr/bin/codesign --force --deep --sign -
                "$<TARGET_BUNDLE_DIR:AdditivePiano_VST3>"
        COMMENT "Ad-hoc signing Additive Piano VST3 after manifest generation"
        VERBATIM)
    add_custom_command(TARGET AdditivePiano_AU POST_BUILD
        COMMAND /usr/bin/codesign --force --deep --sign -
                "$<TARGET_BUNDLE_DIR:AdditivePiano_AU>"
        COMMENT "Ad-hoc signing Additive Piano AU"
        VERBATIM)
endif()

add_executable(AdditivePianoRender
    Tools/OfflineRenderer.cpp)
target_link_libraries(AdditivePianoRender PRIVATE
    AdditivePianoCore
    juce::juce_audio_formats
    juce::juce_audio_basics
    juce::juce_core
    juce::juce_recommended_config_flags
    juce::juce_recommended_warning_flags)

add_executable(AdditivePianoBenchmark
    Tools/EngineBenchmark.cpp)
target_link_libraries(AdditivePianoBenchmark PRIVATE AdditivePianoCore)

if(BUILD_TESTING)
    add_executable(AdditivePianoTests
        Tests/EngineTests.cpp)
    target_link_libraries(AdditivePianoTests PRIVATE AdditivePianoCore)
    add_test(NAME AdditivePianoEngineTests COMMAND AdditivePianoTests)
endif()
