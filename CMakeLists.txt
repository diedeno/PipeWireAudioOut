cmake_minimum_required(VERSION 3.22)

project(PipeWireAudioOut
    VERSION 1.1.0
    LANGUAGES C CXX
)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "" FORCE)
endif()

set(JUCE_DIR "" CACHE PATH "Path to JUCE source")

if(NOT EXISTS "${JUCE_DIR}/CMakeLists.txt")
    message(FATAL_ERROR
        "Set JUCE_DIR to your JUCE source directory"
    )
endif()

add_subdirectory("${JUCE_DIR}" JUCE)

find_package(PkgConfig REQUIRED)
find_package(Threads REQUIRED)

pkg_check_modules(JACK REQUIRED jack)

juce_add_plugin(PipeWireAudioOut
    COMPANY_NAME "GraffesMusic"
    BUNDLE_ID "org.musescore.pipewireaudioout"
    PLUGIN_MANUFACTURER_CODE GrMu
    PLUGIN_CODE PwAO
    PRODUCT_NAME "PipeWireAudioOut"
    DESCRIPTION "Sends the audio of a mixer channel to PipeWire/JACK"

    FORMATS VST3

    # An audio effect: MuseScore lists it under "Audio FX".
    IS_SYNTH FALSE
    NEEDS_MIDI_INPUT FALSE
    NEEDS_MIDI_OUTPUT FALSE
    IS_MIDI_EFFECT FALSE

    VST3_CATEGORIES Fx Tools

    COPY_PLUGIN_AFTER_BUILD FALSE
)

juce_generate_juce_header(PipeWireAudioOut)

target_sources(PipeWireAudioOut
    PRIVATE
        Source/JackApi.cpp
        Source/OutputEngine.cpp
        Source/PluginProcessor.cpp
        Source/PluginEditor.cpp
)

target_compile_definitions(PipeWireAudioOut
    PUBLIC
        JUCE_WEB_BROWSER=0
        JUCE_USE_CURL=0
        JUCE_VST3_CAN_REPLACE_VST2=0
)

# Only the JACK headers are needed: libjack itself is loaded with dlopen.
target_include_directories(PipeWireAudioOut
    PRIVATE
        ${JACK_INCLUDE_DIRS}
)

target_link_libraries(PipeWireAudioOut
    PRIVATE
        juce::juce_audio_utils
        juce::juce_audio_processors
        Threads::Threads
        ${CMAKE_DL_LIBS}

    PUBLIC
        juce::juce_recommended_config_flags
        juce::juce_recommended_lto_flags
        juce::juce_recommended_warning_flags
)

# Keep the code in memory until the process ends. MuseScore can unload the
# plugin very late, from exit handlers; see createPluginFilter().
target_link_options(PipeWireAudioOut_VST3 PRIVATE -Wl,-z,nodelete)

# Sample rates and "is this exactly unity" are compared on purpose.
set_source_files_properties(
    Source/OutputEngine.cpp
    Source/PluginProcessor.cpp
    Source/PluginEditor.cpp
    PROPERTIES COMPILE_OPTIONS -Wno-float-equal
)
