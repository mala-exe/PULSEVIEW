cmake_minimum_required(VERSION 3.22)
project(PulseView VERSION 0.1.0 LANGUAGES C CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

include(FetchContent)
FetchContent_Declare(JUCE GIT_REPOSITORY https://github.com/juce-framework/JUCE.git GIT_TAG 8.0.4 GIT_SHALLOW TRUE)
FetchContent_MakeAvailable(JUCE)

juce_add_plugin(PulseView
    PRODUCT_NAME "PulseView"
    COMPANY_NAME "PulseView"
    PLUGIN_MANUFACTURER_CODE Plsv
    PLUGIN_CODE Pvw1
    FORMATS VST3
    VST3_CATEGORIES Fx Analyzer)

target_sources(PulseView PRIVATE Source/Plugin.cpp)
target_compile_definitions(PulseView PUBLIC JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_VST3_CAN_REPLACE_VST2=0)
target_link_libraries(PulseView
    PRIVATE juce::juce_audio_utils
    PUBLIC juce::juce_recommended_config_flags)
