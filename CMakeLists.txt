cmake_minimum_required(VERSION 3.22)
project(PedalRack VERSION 0.1.0)
set(CMAKE_CXX_STANDARD 17)
include(FetchContent)
FetchContent_Declare(JUCE GIT_REPOSITORY https://github.com/juce-framework/JUCE.git GIT_TAG 8.0.4)
FetchContent_MakeAvailable(JUCE)
juce_add_plugin(PedalRack PRODUCT_NAME "Pedal Rack" FORMATS VST3 Standalone
  PLUGIN_MANUFACTURER_CODE Pdrk PLUGIN_CODE Prk1 MICROPHONE_PERMISSION_ENABLED TRUE)
target_sources(PedalRack PRIVATE Source/Plugin.cpp)
target_compile_definitions(PedalRack PUBLIC JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_VST3_CAN_REPLACE_VST2=0)
target_link_libraries(PedalRack PRIVATE juce::juce_audio_utils juce::juce_dsp
  PUBLIC juce::juce_recommended_config_flags juce::juce_recommended_lto_flags)
