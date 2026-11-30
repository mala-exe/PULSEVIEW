cmake_minimum_required(VERSION 3.22)
project(Aura VERSION 0.1.0 LANGUAGES C CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

include(FetchContent)
FetchContent_Declare(JUCE GIT_REPOSITORY https://github.com/juce-framework/JUCE.git GIT_TAG 8.0.4 GIT_SHALLOW TRUE)
FetchContent_MakeAvailable(JUCE)

juce_add_plugin(Aura
    PRODUCT_NAME "AURA"
    COMPANY_NAME "Aura"
    PLUGIN_MANUFACTURER_CODE Aura
    PLUGIN_CODE Aur1
    FORMATS VST3
    VST3_CATEGORIES Fx Spatial)

target_sources(Aura PRIVATE Source/Plugin.cpp)
target_compile_definitions(Aura PUBLIC JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_VST3_CAN_REPLACE_VST2=0)
target_link_libraries(Aura
    PRIVATE juce::juce_audio_utils
    PUBLIC juce::juce_recommended_config_flags)
