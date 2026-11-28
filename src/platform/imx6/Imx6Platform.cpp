// The reference hardware: NXP i.MX6Q (Cortex-A9 ×4, NEON), AK4458 codec over ALSA, the subucom SPI panel,
// the CDC touch strip, the Vivante GC2000 via gldispatch, an X server without a window manager. Named after the SoC,
// never after the product. Runs on the hardware and in the sp16-emulator (whose hardware shim serves the
// device nodes and the codec PCM to this process).
#include "platform/Platform.h"

#include "platform/common/LogLamps.h"
#include "platform/common/audio/AlsaOutput.h"
#include "platform/common/midi/UsbMidiMode.h"
#include "platform/imx6/audio/AudioOut.h"
#include "platform/imx6/display/Imx6Display.h"
#include "platform/imx6/panel/AnalogBoard.h"
#include "platform/imx6/panel/PanelLamps.h"
#include "platform/imx6/panel/PanelLink.h"
#include "platform/imx6/strip/StripSource.h"

#include "ProjectIdentity.h"

#include <fcntl.h>
#include <limits.h>
#include <sys/mount.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>

namespace platform::imx6
{
namespace
{
constexpr const char* panelDevice = "/dev/subucom_spi0.1";

// The codec's logical outputs (MIX-032; hardware-verified on QRT1001 & Megasonda v4.0.0):
// 16 S16 channels in 8 two-channel DAC slots on hw:ak4458audio,0 (SSI1) where only the even channel carries audio:
// MAIN = 12/14, OUT3-4 = 8/10, OUT5-6 = 4/6, OUT7-8 = 0/2 (all verified on hardware; odd channels are 0).
// PHONES playback + LINE IN capture (IC5203 AK5386VT) live on hw:ak4452audio,0 (SSI2, S24_LE, unlinked);
// DSF Send/Return (IC6000/IC6001) live on hw:ak4452audio,1 (SSI3, S24_LE, unlinked slave of SSI2).
// The map is data: the setting audio_map (e.g. "out34:8/10,out56:4/6") corrects it without a rebuild.
constexpr common::AlsaPortMap kCodecMap{{{AudioPort::Main, 12, 14},
                                         {AudioPort::Out34, 8, 10},
                                         {AudioPort::Out56, 4, 6},
                                         {AudioPort::Out78, 0, 2},
                                         {AudioPort::Phones, -1, -1},
                                         {AudioPort::FilterSend, -1, -1}}};

class Imx6Platform final : public Platform
{
public:
    std::string_view id() const noexcept override { return "imx6"; }

    // `/dev/subucom_spi0.1` or the codec exists. In the emulator the device nodes are served by the
    // hardware shim (an LD_PRELOAD library) and do not exist on disk, so the board's backlight node, which the shim
    // serves without side effects, is probed by opening it.
    bool detect() const override { return ! detectReason().empty(); }

    std::string describe() const override
    {
        const auto why = detectReason();
        char gains[64];
        std::snprintf(gains, sizeof gains, "main gain %.2f, phones gain %.2f, filter send gain %.2f",
                      static_cast<double>(mainGain_), static_cast<double>(phonesGain_), static_cast<double>(loopGain_));
        return "i.MX6 board (" + (why.empty() ? std::string("not detected") : why) + "), audio " + audioDevice_ +
               " (MAIN = ch 12/14 of 16; OUT3-4 8/10, OUT5-6 4/6, OUT7-8 0/2" +
               (mapNote_.empty() ? "" : "; " + mapNote_) + "), " + gains + ", phones " +
               (phonesDevice_.empty() ? std::string("off") : phonesDevice_) + ", line in " +
               (inDevice_.empty() ? std::string("off") : inDevice_) + ", filter loop " +
               (loopDevice_.empty() ? std::string("off (digital model)") : loopDevice_ + loopNote_) +
               ", filter board " + (board_->enabled() ? "on" : "off") + ", panel " + panelDevice + " (+ lamps" +
               (lampLog_ ? ", logged" : "") + ", LCD touch), input trace " + (inputTrace_ ? "on" : "off") +
               ", strip /dev/cdc_spi2.0" + ", display X11 + Vivante GC2000 (gldispatch)";
    }

    Paths paths() const override
    {
        // Settings: key=value lines in the dev-overlay share (the skeleton's rule, read-only inside the app's root);
        // Without that overlay (a real unit), <data dir>/<name>.conf — on the USB-stick launcher's
        // session the stick's <name>-data/<name>/<name>.conf, which the app re-reads on every start (the launcher's
        // own stick-root settings file reaches the app as <PREFIX>_<KEY> variables, read once per stick insertion).
        Paths p;
        p.dataDir = std::string("/root/data/") + identity::name; // data volume (our choice)
        p.cacheDir = p.dataDir + "/cache";
        const std::string overlay = std::string("/opt/sp16/dev-share/") + identity::name + ".conf";
        p.settingsFile = ::access(overlay.c_str(), F_OK) == 0 ? overlay : p.dataDir + "/" + identity::name + ".conf";
        p.usbMounts = detectUsbMounts();
        return p;
    }

    void configure(const Settings& settings) override
    {
        if (auto it = settings.find("audio_device"); it != settings.end() && ! it->second.empty())
            audioDevice_ = it->second;
        if (auto it = settings.find("input_trace"); it != settings.end()) // raw SPI INPUT lines, opt-in (default off)
            inputTrace_ = it->second == "1";
        // The POWER key's bit: low = 0 when pressed (the hardware, default), high = 1 when pressed (the emulator).
        if (auto it = settings.find("power_key"); it != settings.end())
            powerActiveLow_ = it->second != "high";
        // phones_device=<PCM> (default hw:ak4452audio,0; "none" = no headphone stream) and
        // audio_map=<port>:<L>/<R>,… over the codec map (MIX-032).
        if (auto it = settings.find("phones_device"); it != settings.end())
            phonesDevice_ = it->second == "none" ? std::string() : it->second;
        if (auto it = settings.find("in_device"); it != settings.end())
            inDevice_ = it->second == "none" ? std::string() : it->second;
        phonesS16_ =
            false; // phones_format=s16: the 16-bit stream of the first builds (default S24_LE, the reference's)
        if (auto it = settings.find("phones_format"); it != settings.end())
            phonesS16_ = it->second == "s16" || it->second == "S16_LE";
        if (auto it = settings.find("main_gain"); it != settings.end()) // linear, default 0.5 (−6 dB, F111)
            mainGain_ = std::clamp(static_cast<float>(std::strtod(it->second.c_str(), nullptr)), 0.0f, 1.0f);
        if (auto it = settings.find("phones_gain"); it != settings.end()) // linear, default 0.5 (−6 dB, F111)
            phonesGain_ = std::clamp(static_cast<float>(std::strtod(it->second.c_str(), nullptr)), 0.0f, 1.0f);
        // The unit's analog filter is an insert loop on the second AK4452 ("Send & Return", hw:ak4452audio,1), for
        // the MASTER route as for a track: its LP CUTOFF and RESONANCE pots are analog only (no microcontroller reads
        // them), so they act only on audio sent through that loop. ON by default (filter_loop=0 or none = the digital
        // model everywhere: HP CUTOFF on the model, LP CUTOFF dead; another PCM name = that device). The loop PCM takes
        // its clocks from hw:ak4452audio,0 (the PHONES PCM, opened first and started with the main stream); it is not
        // linked to the main PCM (an overrun of a linked capture stopped the whole group on the first unit run), and a
        // return that stays silent hands the slot back to the model (AlsaOutput::readLoop).
        // The board's controls (panel::AnalogBoard: the select line, the limiter line, the HP CUTOFF DAC) follow the
        // loop unless filter_board=0/1 says otherwise; filter_limit=0 leaves the limiter line as the kernel set it.
        loopDevice_ = "hw:ak4452audio,1";
        if (auto it = settings.find("filter_loop"); it != settings.end())
        {
            const std::string& v = it->second;
            if (v == "0" || v == "none" || v.empty())
                loopDevice_.clear();
            else if (v != "1")
                loopDevice_ = v;
        }
        if (phonesDevice_.empty() && loopDevice_ == "hw:ak4452audio,1")
            loopNote_ = " (no PHONES PCM: the loop may have no clock)";
        else
            loopNote_.clear();
        bool board = ! loopDevice_.empty();
        if (auto it = settings.find("filter_board"); it != settings.end())
            board = it->second != "0";
        board_->setEnabled(board);
        board_->setLoop(! loopDevice_.empty());
        if (auto it = settings.find("filter_limit"); it != settings.end())
            board_->setLimit(it->second != "0");
        if (auto it = settings.find("filter_send_gain"); it != settings.end()) // linear, default 0.5 (−6 dB, F111)
            loopGain_ = std::clamp(static_cast<float>(std::strtod(it->second.c_str(), nullptr)), 0.0f, 1.0f);
        if (auto it = settings.find("dac_curve"); it != settings.end())
        {
            board_->setDacCurveMode(it->second == "cubic" ? panel::AnalogBoard::DacCurveMode::Cubic
                                                          : panel::AnalogBoard::DacCurveMode::ExponentialLut);
        }
        if (auto it = settings.find("touch_debounce"); it != settings.end())
        {
            const int frames = std::atoi(it->second.c_str());
            touchDebounce_ = std::clamp(frames, 3, 4);
        }
        touchCal_ = PanelLink::loadDefaultTouchCalibration();
        if (auto it = settings.find("touch_calibration_file"); it != settings.end() && ! it->second.empty())
            (void)PanelLink::loadTouchCalibrationFile(it->second.c_str(), touchCal_);
        map_ = kCodecMap;
        mapNote_.clear();
        if (auto it = settings.find("audio_map"); it != settings.end() && ! it->second.empty())
            mapNote_ = common::parsePortMap(it->second, map_) ? "audio_map " + it->second
                                                              : "audio_map " + it->second + " IGNORED (bad syntax)";
        // audio_period / audio_periods from the settings file too (<PREFIX>_AUDIO_PERIOD still wins in
        // AlsaOutput), and lamp_log=1 logs the lamp frames beside the panel's lamps.
        auto number = [&](const char* key)
        {
            auto it = settings.find(key);
            return it == settings.end() ? 0u : static_cast<unsigned>(std::strtoul(it->second.c_str(), nullptr, 10));
        };
        period_ = number("audio_period");
        periods_ = number("audio_periods");
        if (auto it = settings.find("lamp_log"); it != settings.end())
            lampLog_ = it->second == "1";
    }

    std::vector<std::unique_ptr<AudioDevice>> audioDevices() override
    {
        std::vector<std::unique_ptr<AudioDevice>> devices;
        // Direct ALSA first; the codec's 16 channels (MAIN = 12/14, the assignable pairs) + PHONES + LINE IN (unlinked)
        devices.push_back(std::make_unique<common::AlsaOutput>(
            common::AlsaOutputConfig{audioDevice_, 16, period_, periods_, map_, phonesDevice_, 2, AudioPort::Phones,
                                     phonesGain_, phonesS16_, loopDevice_, loopGain_, mainGain_, inDevice_, false}));
        devices.push_back(std::make_unique<AudioOut>()); // JUCE ALSA fallback
        return devices;
    }

    std::vector<std::unique_ptr<io::ControlSource>> controlSources(const ControlEnv& env) override
    {
        std::vector<std::unique_ptr<io::ControlSource>> sources;
        auto panel = std::make_unique<PanelLink>(env.triggers, lampBus_, inputTrace_, powerActiveLow_, touchDebounce_);
        (void)panel->setTouchCalibration(touchCal_);
        panel->bindTouchTarget(touchTarget_);
        sources.push_back(std::move(panel));                                             // + LCD touch
        auto strip = std::make_unique<StripSource>(lampBus_, inputTrace_, env.triggers); // /dev/cdc_spi2.0
        strip->bindTarget(stripTarget_);
        sources.push_back(std::move(strip));
        return sources;
    }

    // The panel's TX lamp frames; the panel link sends them (on change + 4 Hz heartbeat, local echo until a flush).
    std::unique_ptr<io::LampSink> lamps() override
    {
        auto panel = std::make_unique<panel::PanelLamps>(lampBus_, board_);
        if (! lampLog_)
            return panel;
        return std::make_unique<common::TeeLamps>(std::move(panel), std::make_unique<common::LogLamps>());
    }

    std::unique_ptr<DisplayDevice> display(std::string& error) override { return makeDisplay(error); }

    // The four Cortex-A9 cores, split so the display never takes time from audio and MIDI. Before the app starts the
    // system sends every interrupt to core 0 and the audio DMA's to core 1 (/proc/irq/*/smp_affinity, the app's
    // `DIAG irq` lines), and pins its running processes to core 0 — so without this map every thread of the app,
    // started from one of them, would share core 0 with the interrupts (the `DIAG thread` lines show the result):
    //   core 0  the UI / message thread, X, the GL driver, every other interrupt, the workers (with core 3, nice 10)
    //   core 1  the audio thread alone, beside the audio DMA's interrupt
    //   core 2  the small, urgent threads: MIDI clock, MIDI input, the panel link (pads), MIDI out, the touch strip
    //   core 3  the recorder and the workers' second core (room for an engine helper later)
    // The code is locked in RAM (the program runs from a USB stick), the governor held at performance (the engine's
    // budgets assume the full clock), and the real-time limit back at the kernel's default: the system turns it off
    // (−1) before the app starts, so a real-time thread that never sleeps would freeze its core's other threads.
    Tuning tuning() const override
    {
        return {"audio:1,clock:2,midi_in:2,panel:2,midi_out:2,strip:2,recorder:3,ui:0,worker:0+3", true, "performance",
                "950000"};
    }

    void muteForStandby() override { lampBus_->hardMute(); } // TX 0x66 bit 0

    // The stock app's standby: the panel frame's standby flag (TX 0x67 bit 0) with HardMute, every lamp dark; M1 cuts
    // the power.
    bool enterStandby(std::string& info) override
    {
        if (! lampBus_->enterStandby())
        {
            info = "panel link not running: no standby flag";
            return false;
        }
        info = "panel standby flag set (TX 0x67 bit 0, HardMute 0x66), lamps dark";
        return true;
    }

    bool unmountUsb(std::string& info) override
    {
        const auto mounts = detectUsbMounts();
        if (mounts.empty())
        {
            info = "no USB media mounted";
            return true;
        }
        ::sync();
        bool allOk = true;
        std::string summary;
        for (const auto& mp : mounts)
        {
            if (::umount(mp.c_str()) == 0)
            {
                summary += (summary.empty() ? "" : ", ") + mp + " unmounted";
            }
            else
            {
                allOk = false;
                const int err = errno;
                summary += (summary.empty() ? "" : ", ") + mp + " busy/failed (" + std::strerror(err) + ")";
            }
        }
        info = summary;
        return allOk;
    }

    bool setTouchCalibration(int rawLeft, int rawRight, int rawTop, int rawBottom) override
    {
        panel::TouchCalibration cal = touchCal_;
        cal.rawLeft = rawLeft;
        cal.rawRight = rawRight;
        cal.rawTop = rawTop;
        cal.rawBottom = rawBottom;
        if (! panel::isValidTouchCalibration(cal))
            return false;
        touchCal_ = cal;
        if (touchTarget_)
        {
            std::lock_guard<core::PiMutex> lock(touchTarget_->mutex);
            if (touchTarget_->link != nullptr)
                return touchTarget_->link->setTouchCalibration(cal);
        }
        return true;
    }

    void setTouchDebounceFrames(int frames) override
    {
        touchDebounce_ = std::clamp(frames, 3, 4);
        if (touchTarget_)
        {
            std::lock_guard<core::PiMutex> lock(touchTarget_->mutex);
            if (touchTarget_->link != nullptr)
                touchTarget_->link->setTouchDebounceFrames(touchDebounce_);
        }
    }

    bool applyTouchCalibrationPoints(const float targetX[4], const float targetY[4], const float measuredX[4],
                                     const float measuredY[4], std::string& message) override
    {
        const panel::TouchCalibration cur = touchCal_;
        if (cur.spanX <= 0 || cur.spanY <= 0)
        {
            message = "Invalid calibration span";
            return false;
        }
        auto toRawX = [&](float sx) noexcept
        {
            return static_cast<double>(cur.rawLeft) - (static_cast<double>(sx) - cur.offsetX) *
                                                          static_cast<double>(cur.rawLeft - cur.rawRight) /
                                                          static_cast<double>(cur.spanX);
        };
        auto toRawY = [&](float sy) noexcept
        {
            return static_cast<double>(cur.rawTop) + (static_cast<double>(sy) - cur.offsetY) *
                                                         static_cast<double>(cur.rawBottom - cur.rawTop) /
                                                         static_cast<double>(cur.spanY);
        };
        const double rawXLeft = 0.5 * (toRawX(measuredX[0]) + toRawX(measuredX[3]));
        const double rawXRight = 0.5 * (toRawX(measuredX[1]) + toRawX(measuredX[2]));
        const double rawYTop = 0.5 * (toRawY(measuredY[0]) + toRawY(measuredY[1]));
        const double rawYBottom = 0.5 * (toRawY(measuredY[2]) + toRawY(measuredY[3]));

        const double uLeft = (0.5 * (targetX[0] + targetX[3]) - cur.offsetX) / static_cast<double>(cur.spanX);
        const double uRight = (0.5 * (targetX[1] + targetX[2]) - cur.offsetX) / static_cast<double>(cur.spanX);
        const double vTop = (0.5 * (targetY[0] + targetY[1]) - cur.offsetY) / static_cast<double>(cur.spanY);
        const double vBottom = (0.5 * (targetY[2] + targetY[3]) - cur.offsetY) / static_cast<double>(cur.spanY);
        const double du = uRight - uLeft;
        const double dv = vBottom - vTop;
        if (std::abs(du) < 0.05 || std::abs(dv) < 0.05)
        {
            message = "Calibration targets degenerate";
            return false;
        }
        const double slopeX = (rawXRight - rawXLeft) / du;
        const double slopeY = (rawYBottom - rawYTop) / dv;
        const int newLeft = static_cast<int>(std::lround(rawXLeft - uLeft * slopeX));
        const int newRight = static_cast<int>(std::lround(newLeft + slopeX));
        const int newTop = static_cast<int>(std::lround(rawYTop - vTop * slopeY));
        const int newBottom = static_cast<int>(std::lround(newTop + slopeY));
        if (! setTouchCalibration(newLeft, newRight, newTop, newBottom))
        {
            message = "Calibration bounds rejected";
            return false;
        }
        message = "Touch calibration applied";
        return true;
    }

    bool usbMassStorageActive() const noexcept override
    {
        return unitmidi::usbGadget() == unitmidi::UsbGadget::Storage;
    }

    bool setUsbMassStorageMode(bool enabled, std::string& message) override
    {
        unitmidi::UsbMidiMode mode(unitmidi::UsbMidiMode::unitEnv());
        const bool ok = enabled ? mode.switchToMassStorage(message) : mode.switchToMidi(message);
        if (ok && message.empty())
            message = enabled ? "USB Mass Storage active" : "USB MIDI mode active";
        return ok;
    }

    PlatformDiagnostics diagnosticsSnapshot() const override
    {
        PlatformDiagnostics d;
        fillOsDiagnostics(d);
        d.available = true;
        // H-05: read RAM shadow only, NEVER read() /dev/gpiodrv pins {5, 93, 126, 133, 134}.
        d.gpio134LmtShadow = board_->shadowPin(panel::AnalogBoard::kLimitLine);
        d.gpio133SelShadow = board_->shadowPin(panel::AnalogBoard::kSelectLine);
        if (touchTarget_)
        {
            std::lock_guard<core::PiMutex> lock(touchTarget_->mutex);
            if (touchTarget_->link != nullptr)
            {
                const auto st = touchTarget_->link->stats();
                d.panelFrames = st.frames;
                d.panelBadCrc = st.badCrc;
                d.panelDropped = st.dropped;
                d.panelRunning = st.running;
                const auto live = touchTarget_->link->liveTelemetry();
                d.padAdcRaw = live.padAdcRaw;
                d.touchRawX = live.touchRawX;
                d.touchRawY = live.touchRawY;
                d.touchPressed = live.touchPressed;
                d.potMaster = live.potMaster;
                d.potDrive = live.potDrive;
                d.potHpf = live.potHpf;
            }
        }
        if (stripTarget_)
        {
            std::lock_guard<core::PiMutex> lock(stripTarget_->mutex);
            if (stripTarget_->source != nullptr)
            {
                const int pos = stripTarget_->source->lastPosition();
                d.stripPos = pos >= 0 ? static_cast<float>(pos) / 127.0f : -1.0f;
                d.stripTouched = stripTarget_->source->lastContact();
            }
        }
        return d;
    }

    bool setLedSweepDiagnostic(bool enabled, std::string& info) override
    {
        if (! lampBus_)
        {
            info = "LampBus unavailable";
            return false;
        }
        if (! lampBus_->setDiagnosticSweep(enabled))
        {
            info = "LED sweep refused (standby active)";
            return false;
        }
        info = enabled ? "LED sweep active (RGB 0..74 via LampBus)" : "LED sweep stopped";
        return true;
    }

private:
    static std::vector<std::string> detectUsbMounts()
    {
        std::vector<std::string> mounts;
        std::ifstream f("/proc/mounts");
        std::string dev, mp;
        while (f >> dev >> mp)
        {
            std::string rest;
            std::getline(f, rest);
            if (mp.rfind("/media/usb", 0) == 0 || mp.rfind("/mnt/usb", 0) == 0)
            {
                char resolved[PATH_MAX];
                if (::realpath(mp.c_str(), resolved) != nullptr)
                    mounts.emplace_back(resolved);
                else
                    mounts.push_back(mp);
            }
        }
        return mounts;
    }

    static std::string detectReason()
    {
        for (const char* path : {panelDevice, "/proc/asound/ak4458audio", "/dev/cdc_spi2.0"})
            if (::access(path, F_OK) == 0)
                return std::string(path) + " present";
        const int fd = ::open("/dev/backlight", O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (fd >= 0)
        {
            ::close(fd);
            return "/dev/backlight opens";
        }
        return {};
    }

    std::string audioDevice_ = "hw:ak4458audio,0";
    std::string phonesDevice_ = "hw:ak4452audio,0";
    std::string inDevice_ = "hw:ak4452audio,0"; // IC5203 AK5386VT LINE IN capture (RED-03 v1.0.1)
    float mainGain_ = 0.5f;                     // F111's fixed −6 dB on the main and assignable DAC pairs
    float phonesGain_ = 0.5f;                   // F111's fixed −6 dB on the headphone DAC
    bool phonesS16_ = false;
    std::string loopDevice_; // the analog filter's send/return (default hw:ak4452audio,1)
    std::string loopNote_;
    float loopGain_ = 0.5f; // F111's fixed −6 dB on the filter send DAC
    std::shared_ptr<panel::AnalogBoard> board_ = std::make_shared<panel::AnalogBoard>();
    common::AlsaPortMap map_ = kCodecMap;
    std::string mapNote_;
    bool inputTrace_ = false;
    bool powerActiveLow_ = true; // power_key=low|high
    bool lampLog_ = false;
    unsigned period_ = 0, periods_ = 0; // 0 = AudioConfig's (256 × 3)
    panel::TouchCalibration touchCal_ = PanelLink::loadDefaultTouchCalibration();
    int touchDebounce_ = 3;
    std::shared_ptr<PanelLink::TouchTarget> touchTarget_ = std::make_shared<PanelLink::TouchTarget>();
    std::shared_ptr<StripSource::StripTarget> stripTarget_ = std::make_shared<StripSource::StripTarget>();
    std::shared_ptr<panel::LampBus> lampBus_ = std::make_shared<panel::LampBus>(); // panel link + lamps + strip echo
};

std::unique_ptr<Platform> makePlatform()
{
    return std::make_unique<Imx6Platform>();
}
} // namespace
} // namespace platform::imx6

APP_REGISTER_PLATFORM("imx6", &platform::imx6::makePlatform)
