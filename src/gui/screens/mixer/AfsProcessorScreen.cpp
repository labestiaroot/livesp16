// ANALOG FILTER — the PROCESSOR sub-page of the ANALOG FILTER SETTING popup (07-ui-design/screens/mixer.md "Popups" row
// 4 PROCESSOR › EXTERNAL; AFS-005; v1 ui/screens/mixer/afs/AfsProcessorScreen.cpp without the digital model). Screen
// id `mixer.afs`, parent MIXER, template Full, context bar menu.
//
// Body, top to bottom (canvas lpx):
//   PROCESSOR   EXTERNAL             the analog filter (one button, always Primary: there is no digital model)
//   SEND/RETURN CONNECTED | NOT CONNECTED   whether the loop's ports are there (afs.loop)
//   LOOP        latency readout (afs.latency: "--" not measured, FAILED, or "<n> smp  <ms> ms") and MEASURE, which
//               bumps afs.ping (the engine measures the loop; disabled without the loop)
//   hint        where the send and the return are (the unit's DSF board; AFS SEND / AFS RETURN on a computer)
// Knob strip (tab ANALOG FILTER): DRIVE · HP CUTOFF (the panel's pots; LP CUTOFF and RESONANCE act on the analog board
// only). The afs.* keys are gui/screens/mixer/Afs.h's (no catalogue rows yet).
#include "gui/core/Layout.h"
#include "gui/core/Touch.h"
#include "gui/core/UiState.h"
#include "gui/screens/Screens.h"
#include "gui/screens/mixer/Afs.h"
#include "gui/theme/Draw.h"
#include "gui/widgets/Button.h"

#include <cmath>
#include <cstdio>

namespace gui::screens
{
namespace
{
constexpr RectF kExternal {240, 184, 240, 72}, kOwner {512, 184, 224, 72}, kMoveHere {752, 184, 240, 72},
    kLoopState {240, 288, 496, 72}, kMeasure {752, 392, 240, 72};
constexpr float kCaptionX = 48, kLatencyX = 240;

static_assert(layout::onGrid(kExternal) && layout::onGrid(kOwner) && layout::onGrid(kMoveHere) &&
              layout::onGrid(kLoopState) && layout::onGrid(kMeasure));

class AfsProcessorPage final : public Widget
{
public:
    explicit AfsProcessorPage(const BodyArgs& a) noexcept : host_(a.host), bounds_(a.bounds) {}
    RectF bounds() const noexcept override { return bounds_; }

    void build(DrawList& dl, const UiContext& ctx) const override
    {
        const auto& p = ctx.palette;
        const bool loop = afsValue(host_, "afs.loop") >= 0.5f;
        const bool showOwner = afsValue(host_, "afs.active") >= 0.5f || afsValue(host_, "afs.targetKind") >= 0.5f ||
                               afsValue(host_, "afs.insertTrack") >= 0.5f;
        dl.text(kCaptionX, kExternal.y + kExternal.h / 2, Align::Left, TextStyleId::Label, p.text2, "PROCESSOR");
        Button::draw(dl, ctx, kExternal, {"EXTERNAL", ButtonStyle::Primary});
        if (showOwner)
        {
            char ownerBuf[24];
            const auto owner = formatAfsOwner(host_, ownerBuf, sizeof ownerBuf);
            dl.fill(kOwner, p.surface2, ::gui::tokens::radiusS);
            dl.stroke(kOwner, p.border, 1.0f, ::gui::tokens::radiusS);
            dl.text(kOwner.x + 16, kOwner.y + 22, Align::Left, TextStyleId::Caption, p.text2, "OWNER");
            dl.text(kOwner.x + 16, kOwner.y + 48, Align::Left, TextStyleId::Value, p.accent, owner);
            if (host_ != nullptr &&
                afsOwnerDiffers(host_, 2, host_->state().activeScene(), host_->state().selectedTrack))
                Button::draw(dl, ctx, kMoveHere, {"MOVE HERE", ButtonStyle::Plain});
        }
        dl.text(kCaptionX, kLoopState.y + kLoopState.h / 2, Align::Left, TextStyleId::Label, p.text2, "SEND/RETURN");
        dl.text(kLatencyX, kLoopState.y + kLoopState.h / 2, Align::Left, TextStyleId::Value, loop ? p.text1 : p.warn,
                loop ? "CONNECTED" : "NOT CONNECTED");

        dl.text(kCaptionX, kMeasure.y + kMeasure.h / 2, Align::Left, TextStyleId::Label, p.text2, "LOOP");
        formatLatency();
        dl.text(kLatencyX, kMeasure.y + kMeasure.h / 2, Align::Left, TextStyleId::Value, loop ? p.text1 : p.text3,
                std::string_view(text_, static_cast<std::size_t>(textLen_)));
        Button::draw(dl, ctx, kMeasure, {"MEASURE", ButtonStyle::Plain, ! loop});
        dl.text(kCaptionX, 520, Align::Left, TextStyleId::Body, p.text3,
                loop ? "The send goes through the analog filter; its return replaces the signal."
                     : "No loop: set AFS SEND and AFS RETURN (UTILITY). Until then the signal passes.");
    }

    bool handle(const hal::ControlEvent& e, UiContext&) override
    {
        if (host_ == nullptr || ! touch::isTouch(e) || e.value != touch::kDown)
            return false;
        const float x = touch::x(e), y = touch::y(e);
        if (afsValue(host_, "afs.loop") >= 0.5f && contains(kMeasure, x, y)) // any new value is a measurement request
        {
            const auto* ping = afsColumn("afs.ping");
            const float next = afsValue(host_, "afs.ping") + 1.0f;
            return set("afs.ping", next > ping->maxValue ? 0.0f : next);
        }
        if (contains(kMoveHere, x, y) &&
            afsOwnerDiffers(host_, 2, host_->state().activeScene(), host_->state().selectedTrack))
        {
            confirmMoveAfsOwner(host_, 2, host_->state().activeScene(), host_->state().selectedTrack);
            return true;
        }
        return false;
    }

    bool dirty(double) const override
    {
        const float v = afsValue(host_, "afs.latency"), loop = afsValue(host_, "afs.loop"),
                    act = afsValue(host_, "afs.active"), kind = afsValue(host_, "afs.targetKind"),
                    rack = afsValue(host_, "afs.targetRack"), trk = afsValue(host_, "afs.insertTrack");
        const bool d = v != shown_ || loop != shownLoop_ || act != shownActive_ || kind != shownKind_ ||
                       rack != shownRack_ || trk != shownTrack_;
        shown_ = v;
        shownLoop_ = loop;
        shownActive_ = act;
        shownKind_ = kind;
        shownRack_ = rack;
        shownTrack_ = trk;
        return d;
    }

private:
    bool set(std::string_view key, float v)
    {
        if (host_->values().spec(key) == nullptr)
            return false;
        host_->values().set(key, 0, v);
        return true;
    }
    void formatLatency() const
    {
        const long n = std::lround(afsValue(host_, "afs.latency"));
        if (n < 0)
            textLen_ = std::snprintf(text_, sizeof text_, "FAILED");
        else if (n == 0)
            textLen_ = std::snprintf(text_, sizeof text_, "--");
        else
            textLen_ =
                std::snprintf(text_, sizeof text_, "%ld smp  %.1f ms", n, static_cast<double>(n) * 1000.0 / 44100.0);
        if (textLen_ < 0)
            textLen_ = 0;
    }

    ScreenHost* host_ = nullptr;
    RectF bounds_ {};
    mutable char text_[48] {};
    mutable int textLen_ = 0;
    mutable float shown_ = -2.0f, shownLoop_ = -1.0f;
    mutable float shownActive_ = -1.0f, shownKind_ = -1.0f, shownRack_ = -1.0f, shownTrack_ = -1.0f;
};

std::unique_ptr<Widget> makeAfsProcessorPage(const ScreenSpec&, const BodyArgs& a)
{
    return std::make_unique<AfsProcessorPage>(a);
}

constexpr StripSpec kAfsStrip {"ANALOG FILTER", {"afs.drive", "afs.hpCutoff"}};
} // namespace

void registerAfs(ScreenRegistry& screens, BodyRegistry& bodies)
{
    bodies.add("AfsProcessorPage", &makeAfsProcessorPage);
    screens.add(ScreenSpec {.id = "mixer.afs",
                            .title = "ANALOG FILTER",
                            .parent = "mixer",
                            .body = BodyTemplate::Full,
                            .contextBar = ContextBarKind::Menu,
                            .rail = {},
                            .bodyComponent = "AfsProcessorPage",
                            .strip = kAfsStrip});
}
} // namespace gui::screens
