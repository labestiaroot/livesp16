#include "platform/imx6/Imx6Platform.h"

#include "base/Log.h"
#include "base/os/File.h"
#include "base/os/Process.h"
#include "base/os/Time.h"
#include "platform/imx6/boards/Sp16Board.h"
#include "platform/imx6/io/TouchCalibrationFile.h"
#include "platform/shared/Settings.h"

#include <algorithm>
#include <cstdlib>
#include <span>

namespace platform::imx6
{
namespace
{
std::unique_ptr<io::PanelLink> makePanel(const hal::PlatformSettings& s, const base::threads::ThreadMap& map,
                                         Imx6Tuning& tuning)
{
    if (! shared::settingBool(s, "panel", true))
        return nullptr;
    io::PanelLinkOptions o;
    o.decoder.powerActiveLow = shared::setting(s, "power_key") != "high";
    // The driver's transfer kthread exists once its timer runs: beside the panel thread.
    o.afterStart = [&tuning, &map] { (void) tuning.pinInputDriverThreads(map[base::threads::Role::Panel].cores); };
    return std::make_unique<io::PanelLink>(map, std::move(o));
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
    if (! bytes)
    {
        note_ = "touch: factory calibration";
        return;
    }
    const std::string text(reinterpret_cast<const char*>(bytes.value().data()), bytes.value().size());
    if (const auto c = io::parseTouchCalibration(text); c && panel_ != nullptr)
    {
        panel_->touch().setCalibration(*c);
        current_ = *c;
        note_ = "touch: calibration from " + file_;
    }
    else
        note_ = "touch: factory calibration (" + file_ + " ignored)";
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
    // Written aside, synced, then renamed over the old file: a power cut leaves the old calibration or the new one.
    const auto text = io::formatTouchCalibration(c);
    const std::string temp = file_ + ".new";
    auto r = base::os::writeFileSynced(temp, std::as_bytes(std::span(text.data(), text.size())));
    if (r)
        r = base::os::replaceFile(temp, file_);
    if (r)
        r = base::os::syncDirectory(file_.substr(0, file_.rfind('/')));
    if (! r)
        APP_LOG_WARN("touch", "calibration not saved: %s (%s)", r.error().message.c_str(), r.error().detail.c_str());
}

Imx6Platform::Imx6Platform(const hal::PlatformSettings& settings)
    : settings_(settings), map_(base::threads::unitThreadMap()), tuning_(settings), audio_(map_, settings),
      storage_(settings), display_(settings), panel_(makePanel(settings, map_, tuning_)),
      strip_(makeStrip(settings, map_, tuning_)), power_(panel_.get(), storage_, &display_),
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
