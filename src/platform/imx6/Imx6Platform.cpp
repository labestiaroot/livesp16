#include "platform/imx6/Imx6Platform.h"

#include "base/Log.h"
#include "base/os/File.h"
#include "base/os/Process.h"
#include "base/os/Time.h"
#include "platform/imx6/boards/Sp16Board.h"
#include "platform/imx6/io/TouchCalibrationFile.h"
#include "platform/shared/Settings.h"

#include <fcntl.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <optional>
#include <span>

namespace platform::imx6
{
namespace
{
bool isValidScreenCal(const hal::TouchCalibration& c) noexcept
{
    if (! std::isfinite(c.a) || ! std::isfinite(c.b) || ! std::isfinite(c.c) || ! std::isfinite(c.d) ||
        ! std::isfinite(c.e) || ! std::isfinite(c.f))
        return false;
    if (std::fabs(c.a * c.e - c.b * c.d) < 1e-6f)
        return false;
    const io::TouchContact rect;
    const double rx = (rect.minX + rect.maxX) / 2.0, ry = (rect.minY + rect.maxY) / 2.0;
    const double x = static_cast<double>(c.a) * rx + static_cast<double>(c.b) * ry + static_cast<double>(c.c);
    const double y = static_cast<double>(c.d) * rx + static_cast<double>(c.e) * ry + static_cast<double>(c.f);
    return x >= 0.0 && x < 800.0 && y >= 0.0 && y < 480.0; // lint-ok: the unit's screen
}

std::optional<hal::TouchCalibration> parseStockCalibrationText(std::string_view text) noexcept
{
    if (const auto own = io::parseTouchCalibration(text))
        return own;
    if (text.empty() || text.size() >= 512)
        return std::nullopt;
    std::string buf(text);
    const char* p = buf.c_str();
    float vals[6] {};
    int count = 0;
    while (*p != '\0')
    {
        while (*p != '\0' && std::isspace(static_cast<unsigned char>(*p)))
            ++p;
        if (*p == '\0')
            break;
        if (count >= 6)
            return std::nullopt;
        char* end = nullptr;
        const float v = std::strtof(p, &end);
        if (end == p || ! std::isfinite(v))
            return std::nullopt;
        if (*end != '\0' && ! std::isspace(static_cast<unsigned char>(*end)))
            return std::nullopt;
        vals[count++] = v;
        p = end;
    }
    if (count == 6)
    {
        const hal::TouchCalibration c {vals[0], vals[1], vals[2], vals[3], vals[4], vals[5]};
        return isValidScreenCal(c) ? std::optional<hal::TouchCalibration>(c) : std::nullopt;
    }
    if (count == 4)
    {
        const float dx = vals[1] - vals[0];
        const float dy = vals[3] - vals[2];
        if (std::fabs(dx) < 1e-3f || std::fabs(dy) < 1e-3f)
            return std::nullopt;
        hal::TouchCalibration c;
        c.a = 720.0f / dx;
        c.b = 0.0f;
        c.c = 40.0f - c.a * vals[0];
        c.d = 0.0f;
        c.e = 405.0f / dy;
        c.f = 29.0f - c.e * vals[2];
        return isValidScreenCal(c) ? std::optional<hal::TouchCalibration>(c) : std::nullopt;
    }
    return std::nullopt;
}

std::optional<hal::TouchCalibration> readStockTouchCalibrationRO(const char* path, std::string& loadedFrom)
{
    const int fd = ::open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return std::nullopt;
    char buf[512];
    const ssize_t n = ::read(fd, buf, sizeof(buf) - 1);
    ::close(fd);
    if (n <= 0)
        return std::nullopt;
    buf[n] = '\0';
    const auto c = parseStockCalibrationText(std::string_view(buf, static_cast<std::size_t>(n)));
    if (c)
        loadedFrom = path;
    return c;
}

std::unique_ptr<io::PanelLink> makePanel(const hal::PlatformSettings& s, const base::threads::ThreadMap& map,
                                         Imx6Tuning& tuning)
{
    if (! shared::settingBool(s, "panel", true))
        return nullptr;
    io::PanelLinkOptions o;
    o.decoder.powerActiveLow = shared::setting(s, "power_key") != "high";
    if (const auto calPath = shared::setting(s, "pad_calibration_file", "/root/data/padcalibration");
        ! calPath.empty() && calPath != "0" && calPath != "off")
    {
        if (const auto cal = io::readPadCalibrationFile(calPath.c_str()))
        {
            o.decoder.padThresholds = *cal;
            APP_LOG_INFO("panel", "pad calibration loaded from %s", calPath.c_str());
        }
    }
    // The driver's transfer kthread exists once its timer runs: beside the panel thread.
    o.afterStart = [&tuning, &map] { (void) tuning.pinInputDriverThreads(map[base::threads::Role::Panel].cores); };
    auto panel = std::make_unique<io::PanelLink>(map, std::move(o));
    if (const auto b = shared::setting(s, "panel_brightness"); ! b.empty())
    {
        const long v = std::strtol(b.c_str(), nullptr, 10);
        panel->setBrightness(static_cast<std::uint8_t>(std::clamp<long>(v, 1, 4)));
    }
    return panel;
}

std::unique_ptr<io::CdcStrip> makeStrip(const hal::PlatformSettings& s, const base::threads::ThreadMap& map,
                                        Imx6Tuning& tuning)
{
    if (! shared::settingBool(s, "strip", true))
        return nullptr;
    return std::make_unique<io::CdcStrip>(map, io::kStripDevice, &io::systemIoctl, -1, [&tuning, &map]
                                          { (void) tuning.pinInputDriverThreads(map[base::threads::Role::Strip].cores); });
}

} // namespace

UnitTouch::UnitTouch(io::PanelLink* panel, Imx6Display& display, std::string configDir)
    : panel_(panel), display_(display), file_(std::move(configDir) + "/" + io::kTouchCalibrationFile),
      current_(io::factoryTouchCalibration())
{
    auto bytes = base::os::readFile(file_, 4096);
    if (bytes)
    {
        const std::string text(reinterpret_cast<const char*>(bytes.value().data()), bytes.value().size());
        if (const auto c = io::parseTouchCalibration(text))
        {
            if (panel_ != nullptr)
                panel_->touch().setCalibration(*c);
            current_ = *c;
            note_ = "touch: calibration from " + file_;
            return;
        }
    }
    std::string stockPath;
    for (const char* candidate : {"/root/data/userTouchCalibration", "/root/data/touchcalibration"})
    {
        if (const auto c = readStockTouchCalibrationRO(candidate, stockPath))
        {
            if (panel_ != nullptr)
                panel_->touch().setCalibration(*c);
            current_ = *c;
            note_ = "touch: stock calibration from " + stockPath + " (ro)";
            return;
        }
    }
    note_ = bytes ? ("touch: factory calibration (" + file_ + " ignored)") : "touch: factory calibration";
}

bool UnitTouch::pop(hal::TouchEvent& out) noexcept
{
    if (panel_ != nullptr && panel_->touch().pop(out))
        return true;
    if (! display_.nextPointer(out))
        return false;
    out.finger = 0;
    out.timeNs = base::os::monotonicNs();
    return true;
}

void UnitTouch::setCalibration(const hal::TouchCalibration& c)
{
    if (panel_ == nullptr)
        return;
    panel_->touch().setCalibration(c);
    current_ = c;
    // Written aside with a unique pid-hex temp suffix, synced, then renamed over the old file: a power cut leaves the
    // old calibration or the new one.
    static std::atomic<std::uint32_t> tempSeq {0};
    char suffix[48];
    std::snprintf(suffix, sizeof suffix, ".tmp-%lld-%08x", static_cast<long long>(base::os::processId()),
                  static_cast<unsigned>(tempSeq.fetch_add(1, std::memory_order_relaxed)));
    const auto text = io::formatTouchCalibration(c);
    const std::string temp = file_ + suffix;
    auto r = base::os::writeFileSynced(temp, std::as_bytes(std::span(text.data(), text.size())));
    if (r)
        r = base::os::replaceFile(temp, file_);
    if (r)
    {
        const auto slash = file_.rfind('/');
        if (slash != std::string::npos)
            r = base::os::syncDirectory(slash == 0 ? std::string("/") : file_.substr(0, slash));
    }
    if (! r)
    {
        (void) ::unlink(temp.c_str());
        APP_LOG_WARN("touch", "calibration not saved: %s (%s)", r.error().message.c_str(), r.error().detail.c_str());
    }
}

Imx6Platform::Imx6Platform(const hal::PlatformSettings& settings)
    : settings_(settings), map_(base::threads::unitThreadMap()), tuning_(settings), audio_(map_, settings),
      storage_(settings), display_(settings), panel_(makePanel(settings, map_, tuning_)),
      strip_(makeStrip(settings, map_, tuning_)), power_(panel_.get(), &display_),
      touch_(panel_.get(), display_, storage_.paths().config)
{
    // brightness=<0…1>: the backlight at start; without it the system's level stays.
    if (const auto b = shared::setting(settings, "brightness"); ! b.empty())
        display_.setBacklight(static_cast<float>(std::strtod(b.c_str(), nullptr)));
}

Imx6Platform::~Imx6Platform()
{
    if (strip_)
        strip_->stop();
    if (panel_)
        panel_->stop();
    display_.restore();
    tuning_.restore();
}

std::string Imx6Platform::describe() const
{
    return "imx6 (SP-16): " + audio_.describe() + "; display " + display_.describe() + "; panel " +
           (panel_ ? panel_->describe() : std::string("off")) + "; strip " + (strip_ ? io::kStripDevice : "off") +
           "; " + touch_.note() + "; data " + storage_.paths().data;
}

hal::Capabilities Imx6Platform::caps() const noexcept
{
    hal::Capabilities c;
    c.lamps = panel_ != nullptr;
    c.analogLoop = boards::kSp16.analogLoop;
    c.touchCalibration = panel_ != nullptr;
    c.massStorage = true;
    c.usbHost = true;
    c.hardwareMidiThru = true;
    c.multiDevice = true;
    c.standby = panel_ != nullptr;
    c.backlight = display_.hasBacklight();
    c.safeEject = true;
    c.network = true;
    return c;
}

const hal::BoardProfile& Imx6Platform::board() const noexcept { return boards::kSp16; }
} // namespace platform::imx6

namespace hal
{
base::Result<std::unique_ptr<Platform>> createPlatform(const PlatformSettings& settings)
{
    // The boot menu also runs on the DJS-1000 (BOOTMENU_UNIT=djs1000), whose panel reports its controls elsewhere in
    // the frame: this build drives the SP-16 only, so it ends before touching the panel and the menu comes back.
    if (const auto unit = base::os::environment("BOOTMENU_UNIT"); unit && ! unit->empty() && *unit != "sp16")
        return base::Result<std::unique_ptr<Platform>>::failure("This build runs on the SP-16 only",
                                                                 "BOOTMENU_UNIT=" + *unit);
    return std::unique_ptr<Platform>(std::make_unique<platform::imx6::Imx6Platform>(settings));
}
} // namespace hal
