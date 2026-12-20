# Compiler flags and the module helper.
#
# app_module(<name> [SOURCES ...] [DEPS ...] [OS_SOURCES ...])
#   A static library app_<name> (alias app::<name>) with src/ on the include path. DEPS are other app::<module>
#   targets; tools/lint/check-deps.py checks that #include lines respect the same layer rules (plan §3.2).

set(APP_WARNINGS -Wall -Wextra -Wpedantic -Wshadow -Wnon-virtual-dtor -Wcast-align -Wunused -Woverloaded-virtual
                 -Wnull-dereference -Wdouble-promotion -Wformat=2 -Wimplicit-fallthrough)
if(APP_WERROR)
    list(APPEND APP_WARNINGS -Werror)
endif()

# Same floating-point rules everywhere: no contraction into fused multiply-add, so the scalar and SIMD paths of a
# kernel give the same bits on every architecture (plan §6.1 "no-fuse").
set(APP_FP_FLAGS -ffp-contract=off -fno-math-errno)

set(APP_ARCH_FLAGS "")
if(APP_ARCH STREQUAL "x86_64")
    list(APPEND APP_ARCH_FLAGS -msse2)
elseif(APP_ARCH STREQUAL "armv7" AND APP_PLATFORM STREQUAL "imx6")
    list(APPEND APP_ARCH_FLAGS -march=armv7-a -mtune=cortex-a9 -mfpu=neon -mfloat-abi=softfp -mthumb)
elseif(APP_ARCH STREQUAL "armv7")
    list(APPEND APP_ARCH_FLAGS -mfpu=neon)
endif()

set(APP_LTO_FLAGS "")
string(TOUPPER "${CMAKE_BUILD_TYPE}" _app_build_type_upper)
if(APP_LTO AND APP_PLATFORM STREQUAL "imx6" AND _app_build_type_upper STREQUAL "RELEASE")
    if(CMAKE_C_COMPILER_ID STREQUAL "GNU" AND CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
        if(CMAKE_CXX_COMPILER_VERSION VERSION_GREATER_EQUAL "10.0")
            set(APP_LTO_FLAGS -flto=auto)
        else()
            set(APP_LTO_FLAGS -flto)
        endif()
    endif()
endif()

function(app_target_defaults target)
    target_compile_options(${target} PRIVATE ${APP_WARNINGS} ${APP_FP_FLAGS} ${APP_ARCH_FLAGS} ${APP_LTO_FLAGS}
                                             -ffunction-sections -fdata-sections)
    target_compile_definitions(${target} PRIVATE
        APP_PLATFORM_${APP_PLATFORM}=1
        APP_OS_${APP_OS}=1
        APP_RT_CHECKS=$<BOOL:${APP_RT_CHECKS}>)
    if(APP_SANITIZERS)
        target_compile_options(${target} PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer)
        target_link_options(${target} PRIVATE -fsanitize=address,undefined)
    endif()
    if(APP_TSAN)
        target_compile_options(${target} PRIVATE -fsanitize=thread -fno-omit-frame-pointer)
        if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
            target_compile_options(${target} PRIVATE -Wno-tsan)
        endif()
        target_link_options(${target} PRIVATE -fsanitize=thread)
    endif()
    if(APP_FUZZERS)
        target_compile_options(${target} PRIVATE -fsanitize=fuzzer-no-link,address,undefined -fno-omit-frame-pointer)
        target_link_options(${target} PRIVATE -fsanitize=address,undefined)
    endif()
endfunction()

function(app_rt_stack_limit target max_bytes)
    if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU" AND NOT APP_SANITIZERS AND NOT APP_TSAN AND NOT APP_FUZZERS)
        target_compile_options(${target} PRIVATE -Wstack-usage=${max_bytes})
    endif()
endfunction()

function(app_module name)
    cmake_parse_arguments(M "" "" "SOURCES;DEPS;LIBS" ${ARGN})
    add_library(app_${name} STATIC ${M_SOURCES})
    add_library(app::${name} ALIAS app_${name})
    target_include_directories(app_${name} PUBLIC ${PROJECT_SOURCE_DIR}/src)
    target_link_libraries(app_${name} PUBLIC ${M_DEPS} ${M_LIBS})
    app_target_defaults(app_${name})
endfunction()

if(_app_build_type_upper STREQUAL "RELEASE")
    add_link_options(-Wl,--gc-sections)
endif()
if(APP_LTO_FLAGS)
    # Upgrade stale CMake<Lang>Compiler.cmake normal + cache vars (loaded inside project()) from plain ar/ranlib to gcc-ar/gcc-ranlib.
    if(CMAKE_AR MATCHES "(^|/)arm-linux-gnueabi-ar$" AND EXISTS "${CMAKE_CXX_COMPILER_AR}")
        set(CMAKE_AR "${CMAKE_CXX_COMPILER_AR}" CACHE FILEPATH "Archiver" FORCE)
        set(CMAKE_AR "${CMAKE_CXX_COMPILER_AR}")
    endif()
    if(CMAKE_RANLIB MATCHES "(^|/)arm-linux-gnueabi-ranlib$" AND EXISTS "${CMAKE_CXX_COMPILER_RANLIB}")
        set(CMAKE_RANLIB "${CMAKE_CXX_COMPILER_RANLIB}" CACHE FILEPATH "Ranlib" FORCE)
        set(CMAKE_RANLIB "${CMAKE_CXX_COMPILER_RANLIB}")
    endif()
    add_link_options(${APP_LTO_FLAGS} ${APP_FP_FLAGS} ${APP_ARCH_FLAGS})
endif()
