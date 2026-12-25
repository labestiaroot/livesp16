// The USB-B gadget switch (see UsbGadget.h).
#include "platform/imx6/io/UsbGadget.h"

#include "base/os/Time.h"

#include <dirent.h>
#include <fcntl.h>
#include <signal.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <cstdlib>
#include <fstream>

extern char** environ;

namespace platform::imx6::io
{
namespace
{
// Every open descriptor above 2 close-on-exec (posix_spawn of glibc 2.13 cannot close a range).
void closeOnExecAll() noexcept
{
    DIR* d = ::opendir("/proc/self/fd");
    if (d == nullptr)
        return;
    const int own = ::dirfd(d);
    while (const dirent* e = ::readdir(d))
    {
        char* end = nullptr;
        const long fd = std::strtol(e->d_name, &end, 10);
        if (end == e->d_name || *end != '\0' || fd <= 2 || fd == own)
            continue;
        const int flags = ::fcntl(static_cast<int>(fd), F_GETFD);
        if (flags >= 0 && (flags & FD_CLOEXEC) == 0)
            ::fcntl(static_cast<int>(fd), F_SETFD, flags | FD_CLOEXEC);
    }
    ::closedir(d);
}
} // namespace

hal::UsbDeviceMode probeUsbGadget(const std::string& sysModules)
{
    if (::access((sysModules + "/g_midi2").c_str(), F_OK) == 0)
        return hal::UsbDeviceMode::Midi;
    if (::access((sysModules + "/g_mass_storage2").c_str(), F_OK) == 0)
        return hal::UsbDeviceMode::MassStorage;
    return hal::UsbDeviceMode::Unavailable;
}

bool usbHostConfigured(const std::string& udcClass)
{
    DIR* d = ::opendir(udcClass.c_str());
    if (d == nullptr)
        return false;
    bool configured = false;
    while (const dirent* e = ::readdir(d))
    {
        if (e->d_name[0] == '.')
            continue;
        std::ifstream f(udcClass + "/" + e->d_name + "/state");
        std::string state;
        if (std::getline(f, state) && state.rfind("configured", 0) == 0)
            configured = true;
    }
    ::closedir(d);
    return configured;
}

std::vector<std::string> usbGadgetCommand(hal::UsbDeviceMode want, hal::UsbDeviceMode now, bool scriptPresent)
{
    if (want == now || want == hal::UsbDeviceMode::Unavailable)
        return {};
    if (scriptPresent)
        return {kUsbGadgetScript, want == hal::UsbDeviceMode::Midi ? "midi" : "mass_storage", "probe"};
    // Without the script only the plain MIDI gadget can be loaded (the internal disk stays mounted).
    if (want == hal::UsbDeviceMode::Midi && now == hal::UsbDeviceMode::Unavailable)
        return {"modprobe", "g_midi2"};
    return {};
}

int runCommand(const std::vector<std::string>& argv, const char* cwd, int timeoutMs, const std::atomic<bool>* abandon)
{
    if (argv.empty())
        return -1;
    // posix_spawn has no working-directory attribute on glibc 2.13: through sh, which also does the PATH lookup.
    std::vector<std::string> shArgv {"/bin/sh", "-c", "cd \"$0\" && exec \"$@\"", cwd != nullptr ? cwd : "/"};
    shArgv.insert(shArgv.end(), argv.begin(), argv.end());
    std::vector<char*> sh;
    for (auto& a : shArgv)
        sh.push_back(a.data());
    sh.push_back(nullptr);
    closeOnExecAll();
    posix_spawnattr_t attr;
    posix_spawnattr_init(&attr);
    posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETPGROUP); // its own group: a timeout kills its children too
    posix_spawnattr_setpgroup(&attr, 0);
    pid_t pid = -1;
    const int r = posix_spawn(&pid, "/bin/sh", nullptr, &attr, sh.data(), environ);
    posix_spawnattr_destroy(&attr);
    if (r != 0 || pid <= 0)
        return -1;
    for (int waited = 0;; waited += 20)
    {
        int status = 0;
        pid_t w = -1;
        do
        {
            w = ::waitpid(pid, &status, WNOHANG);
        } while (w < 0 && errno == EINTR);
        if (w == pid)
            return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
        if (w < 0)
            return -1;
        if (abandon != nullptr && abandon->load())
        {
            ::kill(-pid, SIGKILL);
            do
            {
                w = ::waitpid(pid, &status, 0);
            } while (w < 0 && errno == EINTR);
            return kAbandoned;
        }
        if (waited >= timeoutMs)
        {
            ::kill(-pid, SIGKILL);
            do
            {
                w = ::waitpid(pid, &status, 0);
            } while (w < 0 && errno == EINTR);
            return -1;
        }
        base::os::sleepForNs(20'000'000);
    }
}
} // namespace platform::imx6::io
