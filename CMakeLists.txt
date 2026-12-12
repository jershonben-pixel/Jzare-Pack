cmake_minimum_required(VERSION 3.22)
project(JzarePack VERSION 1.4.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

include(FetchContent)
FetchContent_Declare(
    JUCE
    GIT_REPOSITORY https://github.com/juce-framework/JUCE.git
    GIT_TAG 8.0.6
)
FetchContent_MakeAvailable(JUCE)

# Integrated Jzare logo (turquoise on white), embedded in every plug-in and
# tinted at runtime to the accent colour the user chooses.
juce_add_binary_data(JzarePackBinaryData
    HEADER_NAME JzarePackBinaryData.h
    NAMESPACE JzarePackBinaryData
    SOURCES assets/jzare-logo-turquoise.png
)

function(jzare_add_pack_plugin target product_name plugin_code source_file is_synth needs_midi)
    juce_add_plugin(${target}
        COMPANY_NAME "Jzare"
        PLUGIN_MANUFACTURER_CODE Jzre
        PLUGIN_CODE ${plugin_code}
        FORMATS VST3
        PRODUCT_NAME "${product_name}"
        VERSION 1.4.0
        IS_SYNTH ${is_synth}
        NEEDS_MIDI_INPUT ${needs_midi}
        NEEDS_MIDI_OUTPUT FALSE
        IS_MIDI_EFFECT FALSE
        EDITOR_WANTS_KEYBOARD_FOCUS FALSE
        COPY_PLUGIN_AFTER_BUILD FALSE
    )
    target_sources(${target} PRIVATE
        ${source_file}
        Source/Common.h
    )
    target_compile_definitions(${target} PRIVATE
        JUCE_WEB_BROWSER=0
        JUCE_USE_CURL=0
        JUCE_VST3_CAN_REPLACE_VST2=0
    )
    target_link_libraries(${target} PRIVATE
        JzarePackBinaryData
        juce::juce_audio_utils
        juce::juce_dsp
    )
endfunction()

jzare_add_pack_plugin(JzareEQ    "Jzare EQ"    JzEq Source/Eq.cpp    FALSE FALSE)
jzare_add_pack_plugin(JzareComp  "Jzare Comp"  JzCp Source/Comp.cpp  FALSE FALSE)
jzare_add_pack_plugin(JzareFX    "Jzare FX"    JzFx Source/Fx.cpp    FALSE FALSE)
jzare_add_pack_plugin(JzareDrums "Jzare Drums" JzDr Source/Drums.cpp TRUE  TRUE)
jzare_add_pack_plugin(JzareSpectrum "Jzare Spectrum" JzSp Source/Spectrum.cpp FALSE FALSE)
jzare_add_pack_plugin(JzareDimension "Jzare Dimension" JzDm Source/Dimension.cpp FALSE FALSE)
jzare_add_pack_plugin(JzareHarmony "Jzare Harmony" JzHm Source/Harmony.cpp FALSE FALSE)
