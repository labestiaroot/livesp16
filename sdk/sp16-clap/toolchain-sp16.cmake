# Toolchain file for plug-ins that run on the TORAIZ SP-16 (ARMv7-A Cortex-A9, armel softfp + NEON, glibc 2.13):
# the application's own cross toolchain (toolchain/cross.cmake, the sp16-toolchain image), plus the SDK's static C++
# runtime. Check the result with sdk/sp16-clap/check-plugin.sh before copying it to the unit's plug-in folder.
include(${CMAKE_CURRENT_LIST_DIR}/../../toolchain/cross.cmake)
set(SP16_CLAP_STATIC_RUNTIME ON CACHE BOOL "" FORCE)
