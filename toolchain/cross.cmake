# CMake toolchain file for the SP-16 application platform (ARMv7-A Cortex-A9, armel/softfp, glibc 2.13).
set(CMAKE_SYSTEM_NAME Linux)
set(CMAKE_SYSTEM_PROCESSOR arm)
set(CMAKE_SYSROOT /opt/sp16/sysroot)
set(CMAKE_FIND_ROOT_PATH /opt/sp16/sysroot)
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)

set(_sp16_toolchain_bin /opt/sp16/toolchain/bin)
if(NOT CMAKE_C_COMPILER)
    find_program(_sp16_c_compiler NAMES arm-linux-gnueabi-gcc HINTS "${_sp16_toolchain_bin}")
    if(_sp16_c_compiler)
        set(CMAKE_C_COMPILER "${_sp16_c_compiler}")
    else()
        set(CMAKE_C_COMPILER arm-linux-gnueabi-gcc)
    endif()
endif()
if(NOT CMAKE_CXX_COMPILER)
    find_program(_sp16_cxx_compiler NAMES arm-linux-gnueabi-g++ HINTS "${_sp16_toolchain_bin}")
    if(_sp16_cxx_compiler)
        set(CMAKE_CXX_COMPILER "${_sp16_cxx_compiler}")
    else()
        set(CMAKE_CXX_COMPILER arm-linux-gnueabi-g++)
    endif()
endif()

get_filename_component(_sp16_compiler_dir "${CMAKE_C_COMPILER}" DIRECTORY)
set(_sp16_bin_hints "")
if(_sp16_compiler_dir)
    list(APPEND _sp16_bin_hints "${_sp16_compiler_dir}")
endif()
list(APPEND _sp16_bin_hints "${_sp16_toolchain_bin}")

# Use gcc-ar / gcc-ranlib so static archives containing LTO objects carry the GCC LTO plugin symbol index.
find_program(_sp16_gcc_ar NAMES arm-linux-gnueabi-gcc-ar HINTS ${_sp16_bin_hints})
if(_sp16_gcc_ar AND (NOT CMAKE_AR OR CMAKE_AR MATCHES "(^|/)arm-linux-gnueabi-ar$"))
    set(CMAKE_AR "${_sp16_gcc_ar}" CACHE FILEPATH "Archiver" FORCE)
endif()
if(NOT CMAKE_AR)
    find_program(CMAKE_AR NAMES arm-linux-gnueabi-ar HINTS ${_sp16_bin_hints})
endif()

find_program(_sp16_gcc_ranlib NAMES arm-linux-gnueabi-gcc-ranlib HINTS ${_sp16_bin_hints})
if(_sp16_gcc_ranlib AND (NOT CMAKE_RANLIB OR CMAKE_RANLIB MATCHES "(^|/)arm-linux-gnueabi-ranlib$"))
    set(CMAKE_RANLIB "${_sp16_gcc_ranlib}" CACHE FILEPATH "Ranlib" FORCE)
endif()
if(NOT CMAKE_RANLIB)
    find_program(CMAKE_RANLIB NAMES arm-linux-gnueabi-ranlib HINTS ${_sp16_bin_hints})
endif()

if(CMAKE_AR)
    set(CMAKE_C_COMPILER_AR "${CMAKE_AR}" CACHE FILEPATH "C compiler archiver" FORCE)
    set(CMAKE_CXX_COMPILER_AR "${CMAKE_AR}" CACHE FILEPATH "CXX compiler archiver" FORCE)
endif()
if(CMAKE_RANLIB)
    set(CMAKE_C_COMPILER_RANLIB "${CMAKE_RANLIB}" CACHE FILEPATH "C compiler ranlib" FORCE)
    set(CMAKE_CXX_COMPILER_RANLIB "${CMAKE_RANLIB}" CACHE FILEPATH "CXX compiler ranlib" FORCE)
endif()
mark_as_advanced(_sp16_c_compiler _sp16_cxx_compiler _sp16_gcc_ar _sp16_gcc_ranlib)

set(SP16_ARCH_FLAGS "-march=armv7-a -mtune=cortex-a9 -mfpu=neon -mfloat-abi=softfp")
set(CMAKE_C_FLAGS_INIT   "${SP16_ARCH_FLAGS}")
set(CMAKE_CXX_FLAGS_INIT "${SP16_ARCH_FLAGS}")
# Dynamic link against the firmware's own glibc (the emulator's hardware shim is an LD_PRELOAD library),
# but carry our own C++ runtime: the firmware's libstdc++ is from GCC 4.6.
# -rpath-link: the sysroot is Debian multiarch (lib/arm-linux-gnueabi); ld does not search it for a library's own
# dependencies (libX11 -> libxcb -> libXau, libdl) unless told to.
# --as-needed: link only what is referenced, so a library the firmware lacks never becomes DT_NEEDED.
set(SP16_RPATH_LINK "-Wl,-rpath-link=/opt/sp16/sysroot/lib/arm-linux-gnueabi:/opt/sp16/sysroot/usr/lib/arm-linux-gnueabi")
set(CMAKE_EXE_LINKER_FLAGS_INIT "-static-libstdc++ -static-libgcc -Wl,--as-needed ${SP16_RPATH_LINK}")
set(CMAKE_SHARED_LINKER_FLAGS_INIT "-static-libstdc++ -static-libgcc -Wl,--as-needed ${SP16_RPATH_LINK}")
# Plug-ins (.clap MODULE libraries) too: the unit's libstdc++ is older than the toolchain's (the SDK's rule).
set(CMAKE_MODULE_LINKER_FLAGS_INIT "-static-libstdc++ -static-libgcc -Wl,--as-needed ${SP16_RPATH_LINK}")

# pkg-config for the target sysroot (a wrapper, so native host tools keep the plain native pkg-config).
set(PKG_CONFIG_EXECUTABLE /usr/local/bin/sp16-pkg-config CACHE FILEPATH "pkg-config for the SP-16 sysroot")
