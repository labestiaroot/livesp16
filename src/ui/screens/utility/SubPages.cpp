// UTILITY sub-pages (07-ui-design/screens/utility.md "Layout — CHANNEL MAPPING and the other sub-pages", UID-880,
// UID-886): every page is the UTILITY list layout ("SettingsList": template full, PanelTitle
// with the page name, the two-column list, the same editing state, empty knob strip, breadcrumb HOME › UTILITY ›
// <PAGE>). Rows that are data (the 16 tracks of CHANNEL MAPPING, one group per MIDI port, one row per library
// location) are built by SettingsList.cpp; the fixed rows are registered here.
//   CHANNEL MAPPING (MIDI IN / OUT)  TRACK 1–16 with the track colour tick; OFF, CH 1…16 (MID-010/011; 17 values: a
//                                    ListPopup, UID-878); saved with the project, undoable
//   MIDI PORTS                       ALL PORTS (clock-loss / clock-while-stopped / output latency), then
//                                    per port IN, OUT MODE, CLOCK OFFSET (MID-002, SYN-022)
//   AUDIO DEVICE                     DEVICE, SAMPLE RATE, BUFFER SIZE, INPUT CHANNELS, PARITY MODE (settings.md Audio;
//                                    the unit's ALSA device is fixed: only BUFFER SIZE / PARITY MODE edit,
//                                    applied at the next start), + INPUT LATENCY and STRETCH ENGINE
//   OUTPUT CHANNEL MAP               MAIN, ASSIGN 3/4 … 7/8, HEADPHONES, AFS SEND, AFS RETURN (MIX-032)
//   LIBRARY LOCATIONS                LIBRARY ROOT, LOCATION 1…n, ADD LOCATION… (the spec's macOS folder chooser is the
//                                    app's own text dialog on the unit)
// CONTROLLERS and KEYBOARD MAP are separate screens (utility.controllers / utility.keyboardMap).
#include "ui/descriptors/ScreenSpec.h"
#include "ui/descriptors/SettingsSpec.h"
#include "ui/screens/utility/UtilityEnv.h"
#include "ui/shell/Layout.h"
#include "ui/shell/Popup.h"
#include "ui/shell/ShellApi.h"
#include "ui/shell/UiState.h"
#include "ui/theme/Draw.h"
#include "ui/theme/Glyphs.h"
#include "ui/widgets/Button.h"
#include "ui/widgets/Widget.h"

#include <array>
#include <cmath>
#include <cstdio>
#include <memory>
#include <string>

namespace
{
using ui::SettingsRowEntry;
using ui::SettingsRowSpec;
using ui::SettingsSectionSpec;
constexpr auto kValue = SettingsRowSpec::Kind::Value;
constexpr auto kInfo = SettingsRowSpec::Kind::Info;

constexpr ui::ScreenSpec page(std::string_view id, std::string_view title, std::string_view tab,
                              std::string_view bodyComponent = "SettingsList")
{
    return ui::ScreenSpec{.id = id,
                          .title = title,
                          .parent = "utility",
                          .body = ui::BodyTemplate::Full,
                          .contextBar = ui::ContextBarKind::Menu,
                          .rail = {},
                          .bodyComponent = bodyComponent,
                          .strip = {tab, {}}};
}
} // namespace

namespace ui::utility
{
namespace
{
namespace tk = ::theme::tokens;
namespace L = layout;
using Kind = io::ControlEvent::Kind;

struct CalCorner
{
    float cx, cy;     // canvas lpx (1280 x 768)
    float logX, logY; // logical 800 x 480
    const char* name;
};

constexpr std::array<CalCorner, 4> kCalCorners{{
    {128.0f, 256.0f, 80.0f, 160.0f, "TOP-LEFT"},
    {1152.0f, 256.0f, 720.0f, 160.0f, "TOP-RIGHT"},
    {1152.0f, 552.0f, 720.0f, 345.0f, "BOTTOM-RIGHT"},
    {128.0f, 552.0f, 80.0f, 345.0f, "BOTTOM-LEFT"},
}};

constexpr RectF kTitleBand{16.0f, 152.0f, 1248.0f, 48.0f};
constexpr RectF kWorkArea{16.0f, 200.0f, 1248.0f, 408.0f};
constexpr RectF kCard{368.0f, 268.0f, 544.0f, 168.0f};
constexpr RectF kCancelBtn{520.0f, 464.0f, 240.0f, 48.0f};
constexpr RectF kRetryBtn{384.0f, 464.0f, 240.0f, 48.0f};
constexpr RectF kSaveBtn{656.0f, 464.0f, 240.0f, 48.0f};

class TouchCalibrationView final : public Widget
{
public:
    explicit TouchCalibrationView(const WidgetArgs& a) : shell_(a.shell) {}

    RectF bounds() const noexcept override { return {16.0f, L::contentTop, 1248.0f, L::contentH}; }

    void build(DrawList& dl, const UiContext& ctx) const override
    {
        const auto& p = ctx.palette;
        dl.fill(kTitleBand, p.surface2, tk::radiusM);
        dl.fill({kTitleBand.x, kTitleBand.y + kTitleBand.h - 8.0f, kTitleBand.w, 8.0f}, p.surface2);
        draw::hline(dl, kTitleBand.x, kTitleBand.x + kTitleBand.w, kTitleBand.y + kTitleBand.h, p.border);
        dl.text(kTitleBand.x + 24.0f, kTitleBand.y + 24.0f, Align::Left, TextStyleId::Title, p.text1,
                "TOUCH CALIBRATION");
        dl.text(kTitleBand.x + kTitleBand.w - 24.0f, kTitleBand.y + 24.0f, Align::Right, TextStyleId::Body, p.text2,
                "4-corner resistive calibration");

        dl.fill(kWorkArea, p.surface1);

        // Draw 4 corner targets (>= 64 x 64 lpx visual hit targets).
        for (int i = 0; i < 4; ++i)
        {
            const auto& c = kCalCorners[static_cast<std::size_t>(i)];
            const bool done = i < step_;
            const bool active = i == step_;
            const RectF box{c.cx - 32.0f, c.cy - 32.0f, 64.0f, 64.0f};
            const std::uint32_t col = active ? p.accent : (done ? p.accent : p.borderStrong);
            dl.fill(box, active ? p.accentWeak : p.surface2, tk::radiusS);
            dl.stroke(box, col, active ? 2.0f : 1.0f, tk::radiusS);
            draw::hline(dl, c.cx - 20.0f, c.cx + 20.0f, c.cy, col);
            draw::vline(dl, c.cx, c.cy - 20.0f, c.cy + 20.0f, col);
            if (done)
                glyph::draw(dl, glyph::Kind::Check, c.cx - 12.0f, c.cy - 12.0f, tk::sizeIcon, p.accent);
        }

        // Centre status card.
        dl.fill(kCard, p.surface2, tk::radiusM);
        dl.stroke(kCard, error_[0] != '\0' ? p.rec : p.border, 1.0f, tk::radiusM);
        if (step_ < 4)
        {
            const auto& c = kCalCorners[static_cast<std::size_t>(step_)];
            heading_.format("TAP TARGET %d OF 4: %s", step_ + 1, c.name);
            dl.text(kCard.x + kCard.w / 2.0f, kCard.y + 44.0f, Align::Centre, TextStyleId::Title, p.text1,
                    heading_.view());
            if (error_[0] != '\0')
                dl.text(kCard.x + kCard.w / 2.0f, kCard.y + 92.0f, Align::Centre, TextStyleId::Body, p.rec, error_);
            else
                dl.text(kCard.x + kCard.w / 2.0f, kCard.y + 92.0f, Align::Centre, TextStyleId::Body, p.text2,
                        "Touch the highlighted crosshair on the screen");
            dl.text(kCard.x + kCard.w / 2.0f, kCard.y + 132.0f, Align::Centre, TextStyleId::Caption, p.text3,
                    "BACK cancels without saving");
            Button::draw(dl, ctx, kCancelBtn, {"CANCEL", ButtonStyle::Plain, false, false, false});
        }
        else
        {
            dl.text(kCard.x + kCard.w / 2.0f, kCard.y + 40.0f, Align::Centre, TextStyleId::Title, p.text1,
                    "CALIBRATION CAPTURED");
            summary1_.format("TL (%d,%d)  TR (%d,%d)", static_cast<int>(std::lround(samples_[0].measuredX)),
                             static_cast<int>(std::lround(samples_[0].measuredY)),
                             static_cast<int>(std::lround(samples_[1].measuredX)),
                             static_cast<int>(std::lround(samples_[1].measuredY)));
            summary2_.format("BR (%d,%d)  BL (%d,%d)", static_cast<int>(std::lround(samples_[2].measuredX)),
                             static_cast<int>(std::lround(samples_[2].measuredY)),
                             static_cast<int>(std::lround(samples_[3].measuredX)),
                             static_cast<int>(std::lround(samples_[3].measuredY)));
            dl.text(kCard.x + kCard.w / 2.0f, kCard.y + 84.0f, Align::Centre, TextStyleId::Body, p.text2,
                    summary1_.view());
            dl.text(kCard.x + kCard.w / 2.0f, kCard.y + 116.0f, Align::Centre, TextStyleId::Body, p.text2,
                    summary2_.view());
            Button::draw(dl, ctx, kRetryBtn, {"RETRY", ButtonStyle::Plain, false, false, false});
            Button::draw(dl, ctx, kSaveBtn, {"SAVE", ButtonStyle::Primary, false, false, true});
        }
    }

    bool handle(const io::ControlEvent& e, UiContext&) override
    {
        if (shell_ == nullptr)
            return false;
        if (e.control == io::Control::Back && e.kind == Kind::Press)
        {
            shell_->back();
            return true;
        }
        if (e.control == io::Control::SelectorPush && e.kind == Kind::Press)
        {
            if (step_ == 4)
                commit();
            return true;
        }
        if (! touch::isTouch(e) || e.value != touch::kDown)
            return false;
        const float cx = touch::x(e), cy = touch::y(e);
        if (step_ < 4)
        {
            if (contains(kCancelBtn, cx, cy))
            {
                shell_->back();
                return true;
            }
            if (! contains(kWorkArea, cx, cy))
                return false;
            const auto& c = kCalCorners[static_cast<std::size_t>(step_)];
            samples_[static_cast<std::size_t>(step_)] = {c.logX, c.logY, static_cast<float>(e.x),
                                                         static_cast<float>(e.y)};
            error_[0] = '\0';
            ++step_;
            return true;
        }
        if (contains(kRetryBtn, cx, cy))
        {
            step_ = 0;
            error_[0] = '\0';
            return true;
        }
        if (contains(kSaveBtn, cx, cy))
        {
            commit();
            return true;
        }
        return contains(bounds(), cx, cy);
    }

private:
    void commit()
    {
        const float avgLeft = 0.5f * (samples_[0].measuredX + samples_[3].measuredX);
        const float avgRight = 0.5f * (samples_[1].measuredX + samples_[2].measuredX);
        const float avgTop = 0.5f * (samples_[0].measuredY + samples_[1].measuredY);
        const float avgBottom = 0.5f * (samples_[2].measuredY + samples_[3].measuredY);
        if (std::abs(avgRight - avgLeft) < 100.0f || std::abs(avgBottom - avgTop) < 80.0f)
        {
            std::snprintf(error_, sizeof error_, "Spread too narrow — tap each corner target");
            step_ = 0;
            return;
        }
        bool ok = true;
        std::string message;
        if (const auto& fn = utilityEnv().applyTouchCalibration)
            ok = fn(samples_, message);
        else
            message = "Touch calibration recorded";

        ToastRequest toast;
        toast.text = message.empty() ? (ok ? "Touch calibration applied" : "Touch calibration rejected") : message;
        toast.hasGlyph = true;
        toast.glyph = ok ? glyph::Kind::Check : glyph::Kind::Caution;
        shell_->showToast(std::move(toast));
        if (ok)
            shell_->back();
        else
        {
            std::snprintf(error_, sizeof error_, "%s", toast.text.c_str());
            step_ = 0;
        }
    }

    ShellApi* shell_;
    int step_ = 0;
    std::array<TouchCalPoint, 4> samples_{};
    char error_[96]{};
    mutable FixedText<64> heading_, summary1_, summary2_;
};

std::unique_ptr<Widget> makeTouchCalibrationView(const ScreenSpec&, const WidgetArgs& a)
{
    return std::make_unique<TouchCalibrationView>(a);
}
} // namespace
} // namespace ui::utility

APP_REGISTER_WIDGET("TouchCalibrationView", &ui::utility::makeTouchCalibrationView)

APP_REGISTER_SCREEN((page("utility.channelMapIn", "CHANNEL MAPPING (MIDI IN)", "CHANNEL MAPPING")))
APP_REGISTER_SCREEN((page("utility.channelMapOut", "CHANNEL MAPPING (MIDI OUT)", "CHANNEL MAPPING")))
APP_REGISTER_SCREEN((page("utility.midiPorts", "MIDI PORTS", "MIDI PORTS")))
APP_REGISTER_SCREEN((page("utility.audioDevice", "AUDIO DEVICE", "AUDIO DEVICE")))
APP_REGISTER_SCREEN((page("utility.outputMap", "OUTPUT CHANNEL MAP", "OUTPUT CHANNEL MAP")))
APP_REGISTER_SCREEN((page("utility.library", "LIBRARY LOCATIONS", "LIBRARY LOCATIONS")))
APP_REGISTER_SCREEN((page("utility.touchCalibration", "TOUCH CALIBRATION", "TOUCH CALIBRATION",
                          "TouchCalibrationView")))
APP_REGISTER_SCREEN((page("utility.proDjLink", "PRO DJ LINK / ABLETON LINK", "PRO DJ LINK")))

// ---- MIDI PORTS: the settings of every port first (MIDI preferences) ----
APP_REGISTER_SETTINGS((SettingsSectionSpec{"utility.midiPorts", "general", "ALL PORTS", 10}))
APP_REGISTER_SETTINGS((SettingsRowEntry{"utility.midiPorts", "general", 10, {kValue, "CLOCK LOSS", "midi.clockLoss"}}))
APP_REGISTER_SETTINGS((SettingsRowEntry{
    "utility.midiPorts", "general", 20, {kValue, "CLOCK WHILE STOPPED", "midi.clockWhileStopped"}}))
APP_REGISTER_SETTINGS((SettingsRowEntry{
    "utility.midiPorts", "general", 30, {kValue, "OUTPUT LATENCY", "midi.outLatency"}}))

// ---- AUDIO DEVICE ----
APP_REGISTER_SETTINGS((SettingsSectionSpec{"utility.audioDevice", "device", {}, 10}))
APP_REGISTER_SETTINGS((SettingsRowEntry{
    "utility.audioDevice", "device", 10, {kInfo, "DEVICE", {}, {}, "audio.device"}}))
APP_REGISTER_SETTINGS((SettingsRowEntry{
    "utility.audioDevice", "device", 20, {kInfo, "SAMPLE RATE", {}, {}, "audio.format"}}))
APP_REGISTER_SETTINGS((SettingsRowEntry{
    "utility.audioDevice", "device", 30, {kValue, "BUFFER SIZE", "audio.bufferSize"}}))
APP_REGISTER_SETTINGS((SettingsRowEntry{
    "utility.audioDevice", "device", 40, {kInfo, "INPUT CHANNELS", {}, {}, "audio.inputs"}}))
APP_REGISTER_SETTINGS((SettingsRowEntry{
    "utility.audioDevice", "device", 50, {kValue, "PARITY MODE", "audio.parityMode"}}))
APP_REGISTER_SETTINGS((SettingsRowEntry{
    "utility.audioDevice", "device", 60, {kValue, "INPUT LATENCY", "live.inputLatency"}}))
APP_REGISTER_SETTINGS((SettingsRowEntry{
    "utility.audioDevice", "device", 70, {kValue, "STRETCH ENGINE", "audio.stretchBackend"}}))

// ---- OUTPUT CHANNEL MAP ----
APP_REGISTER_SETTINGS((SettingsSectionSpec{"utility.outputMap", "ports", {}, 10}))
APP_REGISTER_SETTINGS((SettingsRowEntry{"utility.outputMap", "ports", 10, {kValue, "MAIN", "audio.out.main"}}))
APP_REGISTER_SETTINGS((SettingsRowEntry{
    "utility.outputMap", "ports", 20, {kValue, "ASSIGN 3/4", "audio.out.assign34"}}))
APP_REGISTER_SETTINGS((SettingsRowEntry{
    "utility.outputMap", "ports", 30, {kValue, "ASSIGN 5/6", "audio.out.assign56"}}))
APP_REGISTER_SETTINGS((SettingsRowEntry{
    "utility.outputMap", "ports", 40, {kValue, "ASSIGN 7/8", "audio.out.assign78"}}))
APP_REGISTER_SETTINGS((SettingsRowEntry{"utility.outputMap", "ports", 50, {kValue, "HEADPHONES", "audio.out.phones"}}))
APP_REGISTER_SETTINGS((SettingsRowEntry{"utility.outputMap", "ports", 60, {kValue, "AFS SEND", "audio.out.afsSend"}}))
APP_REGISTER_SETTINGS((SettingsRowEntry{
    "utility.outputMap", "ports", 70, {kValue, "AFS RETURN", "audio.in.afsReturn"}}))
