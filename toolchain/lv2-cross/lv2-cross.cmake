# Reusable CMake toolchain for cross-building headless armel softfp LV2/CLAP plugins
# targeting the Pioneer DJ TORAIZ SP-16 (NXP i.MX6Q Quad Cortex-A9, glibc 2.13, GCC 4.6 libstdc++).
#
# Enforces:
#   - Pitfall #1: ARMv7-A Cortex-A9 + NEONv1 + softfp ONLY (forbids neon-vfpv4 / hardfp / x86 SIMD).
#   - Pitfall #2: Static libstdc++ & libgcc, hidden symbol visibility, and --exclude-libs,ALL so
#                 plugins never bind the firmware's ancient libstdc++.so.6.0.16 or export C++ runtime ABI.
#   - Headless policy: disables GUI toolkits (X11/GTK/Qt/Tk) and JACK/ALSA audio drivers.

set(CMAKE_SYSTEM_NAME Linux)
set(CMAKE_SYSTEM_PROCESSOR arm)

set(CMAKE_C_COMPILER   arm-linux-gnueabi-gcc)
set(CMAKE_CXX_COMPILER arm-linux-gnueabi-g++)
set(CMAKE_AR           arm-linux-gnueabi-ar CACHE FILEPATH "armel ar")
set(CMAKE_RANLIB       arm-linux-gnueabi-ranlib CACHE FILEPATH "armel ranlib")
set(CMAKE_STRIP        arm-linux-gnueabi-strip CACHE FILEPATH "armel strip")

set(CMAKE_SYSROOT /opt/sp16/sysroot)
set(CMAKE_FIND_ROOT_PATH /opt/sp16/sysroot)
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)

# Pitfall #1: Cortex-A9 has VFPv3-D32 + NEONv1 (NO VFPv4 vfma/vfms, NO hardfp).
set(SP16_LV2_ARCH_FLAGS "-march=armv7-a -mcpu=cortex-a9 -mfpu=neon -mfloat-abi=softfp")
set(SP16_LV2_VIS_C_FLAGS "-fvisibility=hidden -fPIC")
set(SP16_LV2_VIS_CXX_FLAGS "-fvisibility=hidden -fvisibility-inlines-hidden -fPIC")

# Guard against accidental x86 or VFPv4/hardfp flags injected via environment CFLAGS/CXXFLAGS.
foreach(_sp16_env_var IN ITEMS "$ENV{CFLAGS}" "$ENV{CXXFLAGS}")
    if(_sp16_env_var MATCHES "(-mfpu=neon-vfpv4|-mfloat-abi=hard|-msse|-mavx)")
        message(FATAL_ERROR "SP16 lv2-cross Pitfall #1 violation in environment flags: ${_sp16_env_var}")
    endif()
endforeach()

set(CMAKE_C_FLAGS_INIT   "${SP16_LV2_ARCH_FLAGS} ${SP16_LV2_VIS_C_FLAGS} -DAPP_SP16_ARMEL_PLUGIN=1")
set(CMAKE_CXX_FLAGS_INIT "${SP16_LV2_ARCH_FLAGS} ${SP16_LV2_VIS_CXX_FLAGS} -DAPP_SP16_ARMEL_PLUGIN=1")

# Pitfall #2: self-contained C++ runtime and zero exported stdlibc++ symbols.
set(SP16_LV2_RPATH_LINK "-Wl,-rpath-link=/opt/sp16/sysroot/lib/arm-linux-gnueabi:/opt/sp16/sysroot/usr/lib/arm-linux-gnueabi")
set(SP16_LV2_LINK_FLAGS "-static-libstdc++ -static-libgcc -Wl,--exclude-libs,ALL -Wl,--as-needed ${SP16_LV2_RPATH_LINK}")

set(CMAKE_EXE_LINKER_FLAGS_INIT    "${SP16_LV2_LINK_FLAGS}")
set(CMAKE_SHARED_LINKER_FLAGS_INIT "${SP16_LV2_LINK_FLAGS}")
set(CMAKE_MODULE_LINKER_FLAGS_INIT "${SP16_LV2_LINK_FLAGS}")

# Headless plugin build defaults (0 X11/GTK/Qt/Tk/JACK/ALSA).
set(BUILD_GUI OFF CACHE BOOL "Disable plugin GUI targets for SP-16 headless host")
set(ENABLE_GUI OFF CACHE BOOL "Disable plugin GUI targets for SP-16 headless host")
set(WITH_GUI OFF CACHE BOOL "Disable plugin GUI targets for SP-16 headless host")
set(LV2_GTK OFF CACHE BOOL "Disable GTK LV2 UI")
set(USE_JACK OFF CACHE BOOL "Disable JACK driver")
set(HAVE_JACK OFF CACHE BOOL "Disable JACK driver")
set(WITH_JACK OFF CACHE BOOL "Disable JACK driver")
set(ENABLE_JACK OFF CACHE BOOL "Disable JACK driver")
set(USE_ALSA OFF CACHE BOOL "Disable ALSA driver inside plugins")
set(BUILD_TESTING OFF CACHE BOOL "Disable upstream test suites during cross-build")

set(PKG_CONFIG_EXECUTABLE /usr/local/bin/sp16-pkg-config CACHE FILEPATH "pkg-config for the SP-16 sysroot")
