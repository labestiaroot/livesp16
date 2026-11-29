// base/os: the only layer that calls the operating system for the platform-independent code (plan §13.3).
//
// Each service is one header in this folder with a fixed interface. The implementation is chosen at compile time by
// APP_OS (cmake/Platform.cmake): posix/ holds what every POSIX system shares, linux/ what is Linux-only (used by the
// unit and the desktop host alike). macos/, windows/, android/ are reserved (README only).
//
// Services: Thread · WaitWord · Event · Poller · Time · Memory · Fpu · Cpu · Process · DynLib · File · Socket ·
//           Signals · Paths · Mutex (PiMutex)
#pragma once

namespace base::os
{
enum class OsId
{
    Linux,
    MacOs,   // reserved
    Windows, // reserved
    Android, // reserved
};

#if APP_OS_linux
inline constexpr OsId kOs = OsId::Linux;
#else
 #error "base/os: no implementation for this operating system yet (plan §13.3)"
#endif

const char* osName() noexcept;
} // namespace base::os
