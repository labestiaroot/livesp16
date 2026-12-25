# SP16:LIVE CLAP SDK (plan §10.2): how a plug-in for PLUGIN tracks is built, and the example synth.
#
#   sp16_clap_plugin(<target> <sources...>)
#     a MODULE <target>.clap with the CLAP + sixteen/ headers, hidden visibility, the version script that exports only
#     clap_entry (clap-entry.map), -ffp-contract=off (the host's floating-point rules) and, for the unit
#     (SP16_CLAP_STATIC_RUNTIME, ON with toolchain-sp16.cmake), a static libstdc++/libgcc: the firmware's own C++
#     runtime is from GCC 4.6 and its glibc is 2.13.
#
# Standalone: cmake -S sdk/sp16-clap -B build-sdk [-DCMAKE_TOOLCHAIN_FILE=sdk/sp16-clap/toolchain-sp16.cmake]
# In the livesp16 tree the example is built as a test plug-in (tests/unit/plugin load it).
cmake_minimum_required(VERSION 3.25)
if(NOT DEFINED PROJECT_NAME)
    project(sp16_clap_sdk LANGUAGES CXX)
    set(CMAKE_CXX_STANDARD 20)
    set(CMAKE_CXX_STANDARD_REQUIRED ON)
endif()

set(SP16_CLAP_SDK_DIR ${CMAKE_CURRENT_LIST_DIR})
set(SP16_CLAP_HEADERS ${SP16_CLAP_SDK_DIR}/../../third_party/clap/include CACHE PATH "The CLAP C headers (include/)")
option(SP16_CLAP_STATIC_RUNTIME "Link libstdc++ and libgcc statically (the unit)" OFF)

function(sp16_clap_plugin target)
    add_library(${target} MODULE ${ARGN})
    target_include_directories(${target} SYSTEM PRIVATE ${SP16_CLAP_HEADERS} ${SP16_CLAP_SDK_DIR}/include)
    target_compile_options(${target} PRIVATE -Wall -Wextra -ffp-contract=off -fno-math-errno)
    target_link_options(${target} PRIVATE -Wl,--version-script=${SP16_CLAP_SDK_DIR}/clap-entry.map -Wl,--no-undefined)
    if(SP16_CLAP_STATIC_RUNTIME)
        target_link_options(${target} PRIVATE -static-libstdc++ -static-libgcc)
    endif()
    set_target_properties(${target} PROPERTIES PREFIX "" SUFFIX ".clap" CXX_VISIBILITY_PRESET hidden
                                               VISIBILITY_INLINES_HIDDEN ON)
endfunction()

sp16_clap_plugin(sp16_example_synth example/ExampleSynth.cpp example/ExampleScreen.cpp)
