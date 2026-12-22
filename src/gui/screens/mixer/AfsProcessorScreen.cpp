// ANALOG FILTER (Prophet-6 AFS Two-Layer Direct Selector, PR-B3B / WF-MR-09):
// Screen id `mixer.afs`, parent MIXER, template Full, context bar menu.
//
// Body, top to bottom (canvas lpx, strict 4 lpx grid):
//   Row 1 (y 184): PROCESSOR [EXTERNAL], crisp current-owner card [OWNER: MASTER | R01..R16 | R01>T01],
//                  [MOVE HERE] (arbitrates moving from another owner), and quick bypass toggle [ACTIVE | BYPASSED].
//   Row 2 (y 276): TARGET layer selector [MASTER] [RACK] [RACK > TRACK] + [PRE FX | POST FX] insert order.
//   Row 3 (y 336): Direct RACK 01..16 selector pills (R01..R16).
//   Row 4 (y 392): Direct TRACK 01..16 selector pills (T01..T16).
//   Row 5 (y 460): SEND/RETURN [CONNECTED | NOT CONNECTED], LOOP latency readout + [MEASURE].
// Knob strip (tab ANALOG FILTER): DRIVE · HP CUTOFF (LP CUTOFF & RESONANCE are hardware analog pots).
#include "base/Limits.h"
#include "gui/core/Layout.h"
#include "gui/core/Touch.h"
#include "gui/core/UiState.h"
#include "gui/screens/Screens.h"
#include "gui/screens/mixer/Afs.h"
#include "gui/theme/Draw.h"
#include "gui/widgets/Button.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace gui::screens
{
namespace
{
constexpr RectF kExternal{240, 184, 240, 72};
constexpr RectF kOwner{512, 184, 224, 72};
constexpr RectF kMoveHere{752, 184, 240, 72};
constexpr RectF kBypassBtn{1008, 184, 224, 72};

constexpr RectF kLayerMaster{240, 276, 160, 48};
constexpr RectF kLayerRack{412, 276, 160, 48};
constexpr RectF kLayerTrack{584, 276, 200, 48};
constexpr RectF kOrderBtn{800, 276, 192, 48};

constexpr float kPillX0 = 240.0f;
constexpr float kPillW = 56.0f;
constexpr float kPillPitch = 60.0f;
constexpr float kRackRowY = 336.0f;
constexpr float kTrackRowY = 392.0f;
constexpr float kPillH = 44.0f;

constexpr RectF kLoopRow{240, 460, 496, 56};
constexpr RectF kMeasure{752, 460, 240, 56};
constexpr float kCaptionX = 48.0f;
constexpr float kLatencyLabelX = 496.0f;
constexpr float kLatencyValX = 576.0f;

constexpr RectF rackPillRect(int r0) noexcept
{
    return {kPillX0 + kPillPitch * static_cast<float>(r0), kRackRowY, kPillW, kPillH};
}

constexpr RectF trackPillRect(int t0) noexcept
{
    return {kPillX0 + kPillPitch * static_cast<float>(t0), kTrackRowY, kPillW, kPillH};
}

constexpr bool checkAfsLayout() noexcept
{
    const RectF lastRack = rackPillRect(base::kRacks - 1);
    const RectF lastTrack = trackPillRect(base::kTracks - 1);
    return layout::onGrid(kExternal) && layout::onGrid(kOwner) && layout::onGrid(kMoveHere) &&
           layout::onGrid(kBypassBtn) && layout::onGrid(kLayerMaster) && layout::onGrid(kLayerRack) &&
           layout::onGrid(kLayerTrack) && layout::onGrid(kOrderBtn) && layout::onGrid(lastRack) &&
           layout::onGrid(lastTrack) && layout::onGrid(kLoopRow) && layout::onGrid(kMeasure) &&
           layout::insideTemplate(BodyTemplate::Full, kBypassBtn) &&
           layout::insideTemplate(BodyTemplate::Full, lastRack) &&
           layout::insideTemplate(BodyTemplate::Full, lastTrack);
}
static_assert(checkAfsLayout(), "AfsProcessorPage geometry must lie on 4 lpx grid inside BodyTemplate::Full");

class AfsProcessorPage final : public Widget
{
public:
    explicit AfsProcessorPage(const BodyArgs& a) noexcept : host_(a.host), bounds_(a.bounds) {}
    RectF bounds() const noexcept override { return bounds_; }

    void build(DrawList& dl, const UiContext& ctx) const override
    {
        const auto& p = ctx.palette;
        const float rad = std::clamp(ctx.style.cornerRadius, 0.0f, static_cast<float>(::gui::tokens::radiusS));
        const bool loop = afsValue(host_, "afs.loop") >= 0.5f;
        const bool active = afsValue(host_, "afs.active") >= 0.5f;
        const int kind = currentKind();
        const int rack = currentRack();
        const int track1 = currentTrack1();
        const bool postFx = afsValue(host_, "afs.insertOrder") >= 0.5f;

        // Row 1: PROCESSOR, current owner display, MOVE HERE, and quick bypass toggle.
        dl.text(kCaptionX, kExternal.y + kExternal.h * 0.5f, Align::Left, TextStyleId::Label, p.text2, "PROCESSOR");
        Button::draw(dl, ctx, kExternal, {"EXTERNAL", ButtonStyle::Primary});

        char ownerBuf[24];
        const auto rawOwner = formatAfsOwner(host_, ownerBuf, sizeof ownerBuf);
        const auto owner = rawOwner == "Master" ? std::string_view("MASTER") : rawOwner;
        dl.fill(kOwner, p.surface2, rad);
        dl.stroke(kOwner, active ? p.accent : p.borderStrong, active ? ctx.style.focusOutlineWidth : 1.0f, rad);
        dl.text(kOwner.x + 16.0f, kOwner.y + 22.0f, Align::Left, TextStyleId::Caption, p.text2, "OWNER");
        dl.text(kOwner.x + 16.0f, kOwner.y + 48.0f, Align::Left, TextStyleId::Value, active ? p.accent : p.text3,
                owner);

        if (host_ != nullptr && afsOwnerDiffers(host_, 2, host_->state().activeScene(), host_->state().selectedTrack))
            Button::draw(dl, ctx, kMoveHere, {"MOVE HERE", ButtonStyle::Plain});

        ButtonModel bypassBtn;
        bypassBtn.label = active ? "ACTIVE" : "BYPASSED";
        bypassBtn.style = active ? ButtonStyle::Primary : ButtonStyle::Plain;
        Button::draw(dl, ctx, kBypassBtn, bypassBtn);

        // Row 2: Direct layer selector (MASTER | RACK | RACK > TRACK) + PRE/POST FX.
        dl.text(kCaptionX, kLayerMaster.y + kLayerMaster.h * 0.5f, Align::Left, TextStyleId::Label, p.text2, "TARGET");
        Button::draw(dl, ctx, kLayerMaster, {"MASTER", kind == 0 ? ButtonStyle::Primary : ButtonStyle::Plain});
        Button::draw(dl, ctx, kLayerRack, {"RACK", kind == 1 ? ButtonStyle::Primary : ButtonStyle::Plain});
        Button::draw(dl, ctx, kLayerTrack, {"RACK > TRACK", kind == 2 ? ButtonStyle::Primary : ButtonStyle::Plain});
        Button::draw(dl, ctx, kOrderBtn, {postFx ? "POST FX" : "PRE FX", ButtonStyle::Plain, kind == 0});

        // Row 3: RACK 01..16 direct pills.
        dl.text(kCaptionX, kRackRowY + kPillH * 0.5f, Align::Left, TextStyleId::Label, p.text2, "RACK 01-16");
        for (int r = 0; r < base::kRacks; ++r)
        {
            const RectF cell = rackPillRect(r);
            const bool selected = kind != 0 && rack == r;
            dl.fill(cell, selected ? p.accent : p.surface2, rad);
            dl.stroke(cell, selected ? p.accent : p.border, 1.0f, rad);
            char lbl[8];
            std::snprintf(lbl, sizeof lbl, "R%02d", r + 1);
            dl.text(cell.x + cell.w * 0.5f, cell.y + cell.h * 0.5f + 1.0f, Align::Centre, TextStyleId::Caption,
                    selected ? p.onAccent : (kind == 0 ? p.text3 : p.text1), lbl);
        }

        // Row 4: TRACK 01..16 direct pills (assigns RACK XX -> TRACK YY).
        dl.text(kCaptionX, kTrackRowY + kPillH * 0.5f, Align::Left, TextStyleId::Label, p.text2, "TRACK 01-16");
        for (int t = 0; t < base::kTracks; ++t)
        {
            const RectF cell = trackPillRect(t);
            const bool selected = kind == 2 && track1 == (t + 1);
            dl.fill(cell, selected ? p.accent : p.surface2, rad);
            dl.stroke(cell, selected ? p.accent : p.border, 1.0f, rad);
            char lbl[8];
            std::snprintf(lbl, sizeof lbl, "T%02d", t + 1);
            dl.text(cell.x + cell.w * 0.5f, cell.y + cell.h * 0.5f + 1.0f, Align::Centre, TextStyleId::Caption,
                    selected ? p.onAccent : (kind == 2 ? p.text1 : p.text3), lbl);
        }

        // Row 5: Hardware SEND/RETURN status, LOOP latency, and MEASURE.
        const float row5Cy = kLoopRow.y + kLoopRow.h * 0.5f;
        dl.text(kCaptionX, row5Cy, Align::Left, TextStyleId::Label, p.text2, "SEND/RETURN");
        dl.text(kLoopRow.x, row5Cy, Align::Left, TextStyleId::Value, loop ? p.text1 : p.warn,
                loop ? "CONNECTED" : "NOT CONNECTED");
        dl.text(kLatencyLabelX, row5Cy, Align::Left, TextStyleId::Label, p.text2, "LOOP");
        formatLatency();
        dl.text(kLatencyValX, row5Cy, Align::Left, TextStyleId::Value, loop ? p.text1 : p.text3,
                std::string_view(text_, static_cast<std::size_t>(textLen_)));
        Button::draw(dl, ctx, kMeasure, {"MEASURE", ButtonStyle::Plain, ! loop});

        dl.text(kCaptionX, 548.0f, Align::Left, TextStyleId::Body, p.text3,
                loop ? "Single-owner Prophet-6 analog filter loop: select MASTER, RACK, or RACK > TRACK."
                     : "No loop: set AFS SEND and AFS RETURN (UTILITY). Until then the signal passes.");
    }

    bool handle(const hal::ControlEvent& e, UiContext&) override
    {
        if (host_ == nullptr || ! touch::isTouch(e) || e.value != touch::kDown)
            return false;
        const float x = touch::x(e), y = touch::y(e);

        if (contains(kBypassBtn, x, y))
        {
            const bool active = afsValue(host_, "afs.active") >= 0.5f;
            return set("afs.active", active ? 0.0f : 1.0f);
        }
        if (contains(kMoveHere, x, y) &&
            afsOwnerDiffers(host_, 2, host_->state().activeScene(), host_->state().selectedTrack))
        {
            confirmMoveAfsOwner(host_, 2, host_->state().activeScene(), host_->state().selectedTrack);
            return true;
        }
        if (contains(kLayerMaster, x, y))
        {
            applyAfsOwner(host_, 0, 0, 0);
            return true;
        }
        if (contains(kLayerRack, x, y))
        {
            const int rack = currentKind() == 0 ? host_->state().activeScene() : currentRack();
            applyAfsOwner(host_, 1, rack, 0);
            return true;
        }
        if (contains(kLayerTrack, x, y))
        {
            const int rack = currentKind() == 0 ? host_->state().activeScene() : currentRack();
            const int trk =
                currentTrack1() >= 1 ? currentTrack1() : std::clamp(host_->state().selectedTrack, 1, base::kTracks);
            applyAfsOwner(host_, 2, rack, trk);
            return true;
        }
        if (contains(kOrderBtn, x, y) && currentKind() != 0)
        {
            const bool postFx = afsValue(host_, "afs.insertOrder") >= 0.5f;
            return set("afs.insertOrder", postFx ? 0.0f : 1.0f);
        }
        for (int r = 0; r < base::kRacks; ++r)
        {
            if (! contains(rackPillRect(r), x, y))
                continue;
            if (currentKind() == 2)
            {
                const int trk =
                    currentTrack1() >= 1 ? currentTrack1() : std::clamp(host_->state().selectedTrack, 1, base::kTracks);
                applyAfsOwner(host_, 2, r, trk);
            }
            else
            {
                applyAfsOwner(host_, 1, r, 0);
            }
            return true;
        }
        for (int t = 0; t < base::kTracks; ++t)
        {
            if (! contains(trackPillRect(t), x, y))
                continue;
            const int rack = currentKind() == 0 ? host_->state().activeScene() : currentRack();
            applyAfsOwner(host_, 2, rack, t + 1);
            return true;
        }
        if (afsValue(host_, "afs.loop") >= 0.5f && contains(kMeasure, x, y))
        {
            const auto* ping = afsColumn("afs.ping");
            if (ping == nullptr)
                return false;
            const float next = afsValue(host_, "afs.ping") + 1.0f;
            return set("afs.ping", next > ping->maxValue ? 0.0f : next);
        }
        return false;
    }

    bool dirty(double) const override
    {
        const float v = afsValue(host_, "afs.latency"), loop = afsValue(host_, "afs.loop"),
                    act = afsValue(host_, "afs.active"), kind = afsValue(host_, "afs.targetKind"),
                    rack = afsValue(host_, "afs.targetRack"), trk = afsValue(host_, "afs.insertTrack"),
                    ord = afsValue(host_, "afs.insertOrder");
        const bool d = v != shown_ || loop != shownLoop_ || act != shownActive_ || kind != shownKind_ ||
                       rack != shownRack_ || trk != shownTrack_ || ord != shownOrder_;
        shown_ = v;
        shownLoop_ = loop;
        shownActive_ = act;
        shownKind_ = kind;
        shownRack_ = rack;
        shownTrack_ = trk;
        shownOrder_ = ord;
        return d;
    }

private:
    int currentKind() const noexcept
    {
        const int k = std::clamp(static_cast<int>(std::lround(afsValue(host_, "afs.targetKind"))), 0, 2);
        if (host_ != nullptr && host_->values().spec("afs.targetKind") == nullptr && currentTrack1() > 0)
            return 2;
        return k;
    }
    int currentRack() const noexcept
    {
        return std::clamp(static_cast<int>(std::lround(afsValue(host_, "afs.targetRack"))), 0, base::kRacks - 1);
    }
    int currentTrack1() const noexcept
    {
        return std::clamp(static_cast<int>(std::lround(afsValue(host_, "afs.insertTrack"))), 0, base::kTracks);
    }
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
    RectF bounds_{};
    mutable char text_[48]{};
    mutable int textLen_ = 0;
    mutable float shown_ = -2.0f, shownLoop_ = -1.0f;
    mutable float shownActive_ = -1.0f, shownKind_ = -1.0f, shownRack_ = -1.0f, shownTrack_ = -1.0f,
                  shownOrder_ = -1.0f;
};

std::unique_ptr<Widget> makeAfsProcessorPage(const ScreenSpec&, const BodyArgs& a)
{
    return std::make_unique<AfsProcessorPage>(a);
}

constexpr StripSpec kAfsStrip{"ANALOG FILTER", {"afs.drive", "afs.hpCutoff"}};
} // namespace

void registerAfs(ScreenRegistry& screens, BodyRegistry& bodies)
{
    bodies.add("AfsProcessorPage", &makeAfsProcessorPage);
    screens.add(ScreenSpec{.id = "mixer.afs",
                           .title = "ANALOG FILTER",
                           .parent = "mixer",
                           .body = BodyTemplate::Full,
                           .contextBar = ContextBarKind::Menu,
                           .rail = {},
                           .bodyComponent = "AfsProcessorPage",
                           .strip = kAfsStrip});
}
} // namespace gui::screens
