# livesp16 (SP16:LIVE) — standalone multi-rack live performance OS, DSP & CLAP host (C++20, 0% JUCE).
#
# One target platform per build tree, chosen at configure time (plan §13, §15):
#   APP_PLATFORM = imx6      the TORAIZ SP-16 (armel, glibc 2.13; toolchain/cross.cmake)
#                  linux     the Linux desktop host (x86-64, aarch64, armv7hf)
#                  headless  tests and CI: virtual clock, offline audio, offscreen display
#   reserved (not implemented yet): macos, windows, android
# The platform implies the operating system (APP_OS) whose base/os implementation is compiled.
cmake_minimum_required(VERSION 3.25)

project(livesp16 VERSION 1.0.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF) # plain ISO C++ (plan rule 10); also keeps the GNU `linux` macro undefined
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

set(APP_PLATFORM "linux" CACHE STRING "Target platform: imx6 | linux | headless (reserved: macos | windows | android)")
set_property(CACHE APP_PLATFORM PROPERTY STRINGS imx6 linux headless)
option(APP_BUILD_TESTS "Build the tests" ON)
option(APP_RT_CHECKS "Abort on allocation from a real-time thread (debug allocator hook)" OFF)
option(APP_SANITIZERS "Build with ASan + UBSan (host only)" OFF)
option(APP_TSAN "Build with ThreadSanitizer (host only)" OFF)
option(APP_FUZZERS "Build libFuzzer targets (Clang host only)" OFF)
option(APP_WERROR "Treat warnings as errors" ON)
option(APP_LINUX_JACK "Linux desktop: JACK audio/MIDI backend (libjack is loaded at run time)" ON)
option(APP_LTO "Enable Link-Time Optimization for imx6 Release builds" ON)

include(cmake/Platform.cmake) # validates APP_PLATFORM, sets APP_OS

if(APP_TSAN AND APP_SANITIZERS)
    message(FATAL_ERROR "APP_TSAN=ON and APP_SANITIZERS=ON are mutually exclusive (libtsan vs libasan/libubsan shadow-memory conflict)")
endif()
if(APP_TSAN AND APP_RT_CHECKS)
    message(FATAL_ERROR "APP_TSAN=ON and APP_RT_CHECKS=ON are mutually exclusive (RealtimeContract allocation hook conflicts with libtsan)")
endif()
if(APP_TSAN AND APP_PLATFORM STREQUAL "imx6")
    message(FATAL_ERROR "APP_TSAN=ON is not supported for APP_PLATFORM=imx6 (armel softfp <= GLIBC_2.13 has no TSan runtime)")
endif()
if(APP_SANITIZERS AND APP_PLATFORM STREQUAL "imx6")
    message(FATAL_ERROR "APP_SANITIZERS=ON is not supported for APP_PLATFORM=imx6 (armel softfp <= GLIBC_2.13 has no libasan/libubsan runtime)")
endif()
if(APP_FUZZERS AND APP_SANITIZERS)
    message(FATAL_ERROR "APP_FUZZERS=ON already enables ASan+UBSan via -fsanitize=fuzzer-no-link,address,undefined; leave APP_SANITIZERS=OFF")
endif()
if(APP_FUZZERS AND APP_TSAN)
    message(FATAL_ERROR "APP_FUZZERS=ON cannot be combined with APP_TSAN=ON")
endif()
if(APP_FUZZERS AND APP_RT_CHECKS)
    message(FATAL_ERROR "APP_FUZZERS=ON cannot be combined with APP_RT_CHECKS=ON")
endif()
if(APP_FUZZERS AND APP_PLATFORM STREQUAL "imx6")
    message(FATAL_ERROR "APP_FUZZERS=ON is supported on Clang host builds only (not imx6)")
endif()
if(APP_FUZZERS AND NOT CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    message(FATAL_ERROR "APP_FUZZERS=ON requires Clang (-fsanitize=fuzzer)")
endif()
if(APP_FUZZERS AND NOT APP_BUILD_TESTS)
    message(FATAL_ERROR "APP_FUZZERS=ON requires APP_BUILD_TESTS=ON")
endif()

include(cmake/Flags.cmake)    # app_target_defaults(), app_module()
include(cmake/Deliverables.cmake) # app_deliverable(): the programs copied to deliverables/<build>/

# H-4a: Release builds targeting SP-16 (imx6) must optimize with -O2 or -O3.
string(TOUPPER "${CMAKE_BUILD_TYPE}" _app_build_type_upper)
if(APP_PLATFORM STREQUAL "imx6" AND _app_build_type_upper STREQUAL "RELEASE")
    foreach(_lang IN ITEMS C CXX)
        set(_eff_flags "${CMAKE_${_lang}_FLAGS} ${CMAKE_${_lang}_FLAGS_RELEASE}")
        string(REGEX MATCHALL "(^|[ \t])-O[^ \t]*" _opt_flags "${_eff_flags}")
        set(_last_opt "")
        if(_opt_flags)
            list(GET _opt_flags -1 _last_opt)
            string(STRIP "${_last_opt}" _last_opt)
        endif()
        if(NOT _last_opt MATCHES "^-O[23]$")
            message(FATAL_ERROR
                "H-4a: APP_PLATFORM=imx6 in Release requires -O2 or -O3 in effective ${_lang} compiler flags "
                "(last optimization flag='${_last_opt}', CMAKE_${_lang}_FLAGS='${CMAKE_${_lang}_FLAGS}', "
                "CMAKE_${_lang}_FLAGS_RELEASE='${CMAKE_${_lang}_FLAGS_RELEASE}')")
        endif()
    endforeach()
endif()

add_subdirectory(third_party/zlib) # stock project import/export
add_subdirectory(third_party/clap) # PLUGIN tracks (header-only)
add_subdirectory(src)
add_subdirectory(tools)

if(APP_BUILD_TESTS)
    enable_testing()
    add_subdirectory(third_party/catch2)
    add_subdirectory(tests)
endif()
