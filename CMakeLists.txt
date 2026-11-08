cmake_minimum_required(VERSION 3.24)

project(HarmoShifter VERSION 0.0.1)


set(CMAKE_CXX_STANDARD 17)
set(CMAKE_XCODE_GENERATE_SCHEME OFF)
set_property(GLOBAL PROPERTY USE_FOLDERS ON)

# We're going to use CPM as our package manager to bring in JUCE
# Check to see if we have CPM installed already.  Bring it in if we don't.
set(CPM_DOWNLOAD_VERSION 0.34.0)
set(CPM_DOWNLOAD_LOCATION "${CMAKE_BINARY_DIR}/cmake/CPM_${CPM_DOWNLOAD_VERSION}.cmake")

if (NOT EXISTS ${CPM_DOWNLOAD_LOCATION})
    message(STATUS "Downloading CPM.cmake to ${CPM_DOWNLOAD_LOCATION}")
    file(DOWNLOAD https://github.com/cpm-cmake/CPM.cmake/releases/download/v${CPM_DOWNLOAD_VERSION}/CPM.cmake ${CPM_DOWNLOAD_LOCATION})
endif ()

include(${CPM_DOWNLOAD_LOCATION})

# Bring in JUCE locally
CPMAddPackage(
    NAME juce
    GIT_REPOSITORY https://github.com/juce-framework/JUCE.git
    GIT_TAG origin/master
)

# Make sure you include any new source files here
set(SourceFiles
        Source/PluginEditor.cpp
        Source/PluginEditor.h
        Source/PluginProcessor.cpp
        Source/PluginProcessor.h
        Source/ComplexOscillator.cpp
        Source/ComplexOscillator.h
        Source/ComplexFilter.cpp
        Source/ComplexFilter.h
	Source/Modulation.h
	Source/Modulation.cpp
	Source/Effects.h
	Source/Effects.cpp
	Source/Crepe.h
	Source/PitchTracker.h
)

# Change these to your own preferences
juce_add_plugin(${PROJECT_NAME}
        COMPANY_NAME AlexanderVassilev
        IS_SYNTH FALSE
        NEEDS_MIDI_INPUT FALSE
        NEEDS_MIDI_OUTPUT FALSE
        IS_MIDI_EFFECT FALSE
        EDITOR_WANTS_KEYBOARD_FOCUS FALSE
        JUCE_VST3_CAN_REPLACE_VST2 FALSE
        COPY_PLUGIN_AFTER_BUILD TRUE
        PLUGIN_MANUFACTURER_CODE Avsl
        PLUGIN_CODE Hshf
        FORMATS VST3 AU Standalone
        MICROPHONE_PERMISSION_ENABLED TRUE
        MICROPHONE_PERMISSION_TEXT "HarmoShifter needs audio input so the standalone build can process live or loopback audio."
        PRODUCT_NAME "HarmoShifter"
)

# How we want our SourceFiles to appear in our IDE
source_group(TREE ${CMAKE_CURRENT_SOURCE_DIR} FILES ${SourceFiles})

# Make the SourceFiles buildable
target_sources(${PROJECT_NAME} PRIVATE ${SourceFiles})

# These are some toggleable options from the JUCE CMake API
target_compile_definitions(${PROJECT_NAME}
    PUBLIC
        JUCE_WEB_BROWSER=0
        JUCE_USE_CURL=0
        JUCE_VST3_CAN_REPLACE_VST2=0
)

# JUCE libraries to bring into our project
target_link_libraries(${PROJECT_NAME}
        PUBLIC
        juce::juce_analytics
        juce::juce_audio_basics
        juce::juce_audio_devices
        juce::juce_core
        juce::juce_data_structures
        juce::juce_graphics
        juce::juce_gui_basics
        juce::juce_gui_extra
        juce::juce_audio_utils
        juce::juce_dsp
        juce::juce_recommended_config_flags
        juce::juce_recommended_lto_flags
        juce::juce_recommended_warning_flags
)

# ---- CREPE model as embedded binary data ------------------------------------
# Generates BinaryData::tiny_onnx / tiny_onnxSize, so there is no runtime path
# to resolve and the model ships inside the plugin.
juce_add_binary_data(HarmoShifterModels SOURCES models/tiny.onnx)
target_link_libraries(${PROJECT_NAME} PRIVATE HarmoShifterModels)

# ---- ONNX Runtime (vendored) ------------------------------------------------
set(ONNXRUNTIME_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/third_party/onnxruntime")

if (APPLE)
    set(ONNXRUNTIME_LINK "${ONNXRUNTIME_ROOT}/lib/libonnxruntime.dylib")
elseif (WIN32)
    set(ONNXRUNTIME_LINK "${ONNXRUNTIME_ROOT}/lib/onnxruntime.lib")   # .lib, not .dll
endif()

if (NOT EXISTS "${ONNXRUNTIME_LINK}")
    message(FATAL_ERROR
        "ONNX Runtime not found at ${ONNXRUNTIME_ROOT}\n"
        "Download the release for your platform from\n"
        "  https://github.com/microsoft/onnxruntime/releases\n"
        "and extract it so that ${ONNXRUNTIME_ROOT}/include and /lib exist.")
endif()

target_include_directories(${PROJECT_NAME} PRIVATE "${ONNXRUNTIME_ROOT}/include")
target_link_libraries(${PROJECT_NAME} PRIVATE "${ONNXRUNTIME_LINK}")

# BUILD_RPATH on ${PROJECT_NAME} is a no-op - juce_add_plugin makes it STATIC.
# The linked binaries are the per-format targets.
foreach (fmt Standalone VST3 AU)
    if (TARGET ${PROJECT_NAME}_${fmt})
        set_target_properties(${PROJECT_NAME}_${fmt} PROPERTIES
            BUILD_RPATH "${ONNXRUNTIME_ROOT}/lib")

        if (WIN32)   # Windows has no rpath; the DLL must sit beside the binary
            add_custom_command(TARGET ${PROJECT_NAME}_${fmt} POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                        "${ONNXRUNTIME_ROOT}/lib/onnxruntime.dll"
                        "$<TARGET_FILE_DIR:${PROJECT_NAME}_${fmt}>")
        endif()
    endif()
endforeach()
