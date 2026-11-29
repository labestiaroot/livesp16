# Target platform → operating system. Reserved targets stop here: their folders hold only a README (plan §13.3).
set(_app_implemented imx6 linux headless)
set(_app_reserved macos windows android)

if(APP_PLATFORM IN_LIST _app_reserved)
    message(FATAL_ERROR "APP_PLATFORM=${APP_PLATFORM}: not implemented yet (reserved; see src/platform/${APP_PLATFORM}/README.md)")
elseif(NOT APP_PLATFORM IN_LIST _app_implemented)
    message(FATAL_ERROR "APP_PLATFORM=${APP_PLATFORM}: unknown platform (use one of: ${_app_implemented})")
endif()

# Every implemented platform runs on Linux today (the unit, the desktop host, the CI hosts).
set(APP_OS "linux")
if(NOT CMAKE_SYSTEM_NAME STREQUAL "Linux")
    message(FATAL_ERROR "APP_PLATFORM=${APP_PLATFORM} needs a Linux target system (got ${CMAKE_SYSTEM_NAME})")
endif()

# Target architecture, for base/simd and the flags.
if(CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64|amd64)$")
    set(APP_ARCH "x86_64")
elseif(CMAKE_SYSTEM_PROCESSOR MATCHES "^(aarch64|arm64)$")
    set(APP_ARCH "aarch64")
elseif(CMAKE_SYSTEM_PROCESSOR MATCHES "^arm")
    set(APP_ARCH "armv7")
else()
    set(APP_ARCH "other")
endif()

message(STATUS "livesp16: platform ${APP_PLATFORM}, os ${APP_OS}, arch ${APP_ARCH}")
