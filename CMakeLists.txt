cmake_minimum_required(VERSION 3.22)

if(APPLE)
    # must come before project(); native arch only by default (set to "arm64;x86_64" for universal)
    set(CMAKE_OSX_DEPLOYMENT_TARGET "10.13" CACHE STRING "Minimum macOS")
endif()

project(sqrt_sampler VERSION 0.10.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(MSVC)
    add_compile_definitions(_USE_MATH_DEFINES NOMINMAX)   # M_PI on Windows
    add_compile_options(/utf-8 /bigobj)
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")   # no VC++ redistributable needed
endif()
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

option(SQS_BUILD_PLUGIN "Build the JUCE plugin (AU, VST3, Standalone)" ON)
option(SQS_COPY_PLUGIN "Copy the built plugins into the system plug-in folders" ON)
option(SQS_BUILD_TESTS "Build the offline engine test" ON)

# ---- DSP: plain C++17, no JUCE --------------------------------------------------
add_library(paula_dsp STATIC
    src/blep.cpp
    src/paula.cpp
    src/amiga_sample.cpp
    src/sampler_engine.cpp
    src/chop_sequencer.cpp)
target_include_directories(paula_dsp PUBLIC src)
set_target_properties(paula_dsp PROPERTIES POSITION_INDEPENDENT_CODE ON)
if(NOT MSVC)
    target_compile_options(paula_dsp PRIVATE $<$<CONFIG:Release>:-O3>)
endif()

if(SQS_BUILD_TESTS)
    add_executable(engine_test test/engine_test.cpp)
    target_link_libraries(engine_test PRIVATE paula_dsp)
endif()

# ---- JUCE plugin -------------------------------------------------------------------
if(SQS_BUILD_PLUGIN)
    # -DJUCE_DIR=/path/to/JUCE reuses a local checkout, otherwise JUCE 8.0.4 is downloaded once.
    if(JUCE_DIR)
        add_subdirectory(${JUCE_DIR} JUCE)
    else()
        include(FetchContent)
        FetchContent_Declare(JUCE
            GIT_REPOSITORY https://github.com/juce-framework/JUCE.git
            GIT_TAG 8.0.4
            GIT_SHALLOW TRUE)
        FetchContent_MakeAvailable(JUCE)
    endif()

    juce_add_plugin(SqrtSampler
        PRODUCT_NAME "SQRT sampler"
        COMPANY_NAME "stepoli"
        BUNDLE_ID com.stepoli.sqrtsampler
        PLUGIN_MANUFACTURER_CODE Stpl
        PLUGIN_CODE Sqsm
        FORMATS AU VST3 Standalone
        IS_SYNTH TRUE
        NEEDS_MIDI_INPUT TRUE
        NEEDS_MIDI_OUTPUT FALSE
        IS_MIDI_EFFECT FALSE
        EDITOR_WANTS_KEYBOARD_FOCUS FALSE
        VST3_CATEGORIES Instrument Sampler
        AU_MAIN_TYPE kAudioUnitType_MusicDevice
        COPY_PLUGIN_AFTER_BUILD ${SQS_COPY_PLUGIN})

    # Chicago-style bitmap font (ChicagoFLF, public domain) for the classic Mac look.
    # resources/init_break.wav, if present, becomes the sample a new instance starts with
    # (otherwise a drum break synthesised in code).
    set(SQS_DATA resources/ChicagoFLF.ttf)
    set(SQS_INIT_WAV 0)
    if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/resources/init_break.wav)
        list(APPEND SQS_DATA resources/init_break.wav)
        set(SQS_INIT_WAV 1)
    endif()
    juce_add_binary_data(SqrtSamplerData SOURCES ${SQS_DATA})

    target_sources(SqrtSampler PRIVATE
        plugin/PluginProcessor.cpp
        plugin/PluginEditor.cpp
        plugin/RetroWidgets.cpp
        plugin/WaveformView.cpp
        plugin/GenerateView.cpp)

    target_compile_definitions(SqrtSampler PUBLIC
        JUCE_WEB_BROWSER=0
        JUCE_USE_CURL=0
        JUCE_VST3_CAN_REPLACE_VST2=0
        JUCE_DISPLAY_SPLASH_SCREEN=0
        SQS_INIT_WAV=${SQS_INIT_WAV})

    target_link_libraries(SqrtSampler
        PRIVATE
            paula_dsp
            SqrtSamplerData
            juce::juce_audio_utils
            juce::juce_audio_processors
            juce::juce_audio_formats
            juce::juce_gui_basics
        PUBLIC
            juce::juce_recommended_config_flags
            juce::juce_recommended_lto_flags
            juce::juce_recommended_warning_flags)

    # developer check: instantiates the processor headless, plays notes, round-trips state
    option(SQS_BUILD_PLUGIN_CHECK "Build the headless plugin check" OFF)
    if(SQS_BUILD_PLUGIN_CHECK)
        juce_add_console_app(PluginCheck PRODUCT_NAME "plugin_check")
        target_sources(PluginCheck PRIVATE test/plugin_check.cpp plugin/PluginProcessor.cpp plugin/PluginEditor.cpp
            plugin/RetroWidgets.cpp plugin/WaveformView.cpp plugin/GenerateView.cpp)
        target_compile_definitions(PluginCheck PRIVATE JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_MODAL_LOOPS_PERMITTED=1 SQS_INIT_WAV=${SQS_INIT_WAV}
            JucePlugin_Name="SQRT sampler" JucePlugin_IsSynth=1 JucePlugin_WantsMidiInput=1
            JucePlugin_ProducesMidiOutput=0 JucePlugin_IsMidiEffect=0)
        target_link_libraries(PluginCheck PRIVATE paula_dsp SqrtSamplerData juce::juce_audio_utils juce::juce_audio_processors
            juce::juce_audio_formats juce::juce_gui_basics juce::juce_recommended_config_flags)
    endif()
endif()
