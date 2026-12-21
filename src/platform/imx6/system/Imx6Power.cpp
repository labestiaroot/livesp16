// The unit's power (see Imx6Power.h).
#include "platform/imx6/system/Imx6Power.h"

#include "base/Log.h"
#include "base/os/Process.h"
#include "platform/imx6/display/Imx6Display.h"
#include "platform/imx6/io/PanelLink.h"
#include "platform/shared/linux/system/LinuxStorage.h"

#include <sys/mount.h>
#include <time.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>

namespace platform::imx6
{
namespace
{
bool isFatLike(const std::string& fs) noexcept
{
    return fs == "vfat" || fs == "msdos" || fs == "exfat" || fs == "fuseblk";
}

bool isReadOnlyMount(const std::string& opts) noexcept
{
    return (',' + opts + ',').find(",ro,") != std::string::npos;
}

std::string normalizeMount(const std::string& path)
{
    std::size_t end = path.size();
    while (end > 1 && path[end - 1] == '/')
        --end;
    return path.substr(0, end);
}

void remountFatReadOnly(const std::string& stickRoot) noexcept
{
    std::string targetStick = stickRoot;
    if (targetStick.empty())
        if (const auto env = base::os::environment("BOOTMENU_STICK"); env && ! env->empty())
            targetStick = *env;
    targetStick = normalizeMount(targetStick);

    std::ifstream in("/proc/self/mountinfo");
    if (! in)
        return;
    std::ostringstream ss;
    ss << in.rdbuf();
    const auto mounts = shared::linux_sys::parseMountInfo(ss.str());
    for (const auto& m : mounts)
    {
        if (isReadOnlyMount(m.options))
            continue;
        const bool isStick = ! targetStick.empty() && normalizeMount(m.mountPoint) == targetStick;
        const bool isRemovableFat = m.mountPoint.starts_with("/media/") && isFatLike(m.fileSystem);
        if (! isStick && ! isRemovableFat)
            continue;
        if (::mount(nullptr, m.mountPoint.c_str(), nullptr, MS_REMOUNT | MS_RDONLY, nullptr) != 0)
            APP_LOG_WARN("power", "standby remount ro failed on %s: %s", m.mountPoint.c_str(), std::strerror(errno));
        else
            APP_LOG_INFO("power", "standby remounted read-only: %s", m.mountPoint.c_str());
    }
}
void sleepNs(std::int64_t ns) noexcept
{
    if (ns <= 0)
        return;
    struct timespec req {};
    req.tv_sec = static_cast<time_t>(ns / 1'000'000'000LL);
    req.tv_nsec = static_cast<long>(ns % 1'000'000'000LL);
    struct timespec rem {};
    while (::nanosleep(&req, &rem) != 0 && errno == EINTR)
        req = rem;
}
} // namespace

void Imx6Power::muteOutputs(bool on) noexcept
{
    if (panel_ != nullptr)
        panel_->hardMute(on);
}

void Imx6Power::setScreenDimmed(bool on)
{
    if (display_ != nullptr)
        display_->setDimmed(on);
}

base::Result<void> Imx6Power::enterStandbyStandalone(const std::string& stickRoot, int resendCycles) noexcept
{
    muteOutputs(true);
    if (drainAudio_)
        drainAudio_();
    if (display_ != nullptr)
        display_->restore(); // FBIOPAN_DISPLAY(0, 0) + VSYNC
    ::sync();
    remountFatReadOnly(stickRoot);
    ::sync();
    if (panel_ == nullptr || ! panel_->enterStandby())
        return base::Result<void>::failure("The panel is not running", "no frame carries the standby flag");
    // Trap C: >= 12 ms hold with TX[103]=1, TX[119]=0xAA before closing SPI, then 4 Hz resend.
    static_assert(kTrapCHoldNs >= 12'000'000LL);
    sleepNs(kTrapCHoldNs);
    const int cycles = resendCycles < 0 ? 0 : resendCycles;
    for (int i = 0; i < cycles; ++i)
    {
        sleepNs(kTrapCResendIntervalNs);
        (void) panel_->enterStandby();
    }
    APP_LOG_INFO("power",
                 "standby (standalone): outputs muted, ALSA drained, fb0 panned (0,0), FAT32 remounted ro, Trap C (>= 12 ms + 4 Hz resend) sent");
    return {};
}
} // namespace platform::imx6
