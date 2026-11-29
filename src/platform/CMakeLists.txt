# platform: the one implementation of hal/ this build runs on (APP_PLATFORM), plus platform/shared (OS-neutral pieces
# several platforms use: software audio devices, loopback MIDI, memory surfaces, desktop tuning).
#
#   app::platform_shared        OS-neutral; may use base/os, never OS headers
#   app::platform_shared_linux  ALSA and X11 pieces shared by linux and imx6
#   app::platform_imx6_io  the unit's device-independent codecs and links (every Linux build: host-tested)
#   app::platform          the selected target (headless | linux | imx6); defines hal::createPlatform()
file(GLOB_RECURSE PLATFORM_SHARED_SOURCES CONFIGURE_DEPENDS shared/*.cpp)
list(FILTER PLATFORM_SHARED_SOURCES EXCLUDE REGEX "/shared/linux/")
app_module(platform_shared SOURCES ${PLATFORM_SHARED_SOURCES} DEPS app::hal)

if(APP_OS STREQUAL "linux" AND NOT APP_PLATFORM STREQUAL "headless")
    add_subdirectory(shared/linux)
endif()
if(APP_OS STREQUAL "linux")
    add_subdirectory(imx6/io ${CMAKE_CURRENT_BINARY_DIR}/imx6_io)
endif()
add_subdirectory(${APP_PLATFORM})
