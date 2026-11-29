# platform/shared/linux: Linux pieces shared by platform/linux and platform/imx6 (ALSA, X11, netlink). OS headers allowed.
find_package(PkgConfig REQUIRED)
pkg_check_modules(ALSA REQUIRED IMPORTED_TARGET alsa)
find_package(X11 REQUIRED)

app_module(platform_shared_linux
    SOURCES
        audio/AlsaCards.cpp
        audio/AlsaPcmDevice.cpp
        display/EglSurface.cpp
        display/X11Window.cpp
        midi/RawMidi.cpp
        midi/SeqMidi.cpp
        system/LinuxStorage.cpp
        system/SysfsSensors.cpp
        system/Uevent.cpp
    DEPS app::platform_shared
    LIBS PkgConfig::ALSA X11::X11 X11::Xext)
