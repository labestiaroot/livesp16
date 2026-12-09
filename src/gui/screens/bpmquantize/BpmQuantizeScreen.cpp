// BPM/QUANTIZE (v1 ui/screens/bpmquantize; 07-ui-design/screens/bpm-quantize.md; UI-291, UID-625…634): a panel Modal
// (1104 × 640 at 88, 64) over the dimmed screen, opened by the BPM | QUANTIZE context item (the shell opens the popup
// id `bpmQuantize`). Three rows under hairline captions: TAP · BPM · SWING (BigValueFields); AUDIO INPUT BPM (drawn
// the tempo of AUDIO IN SOURCE, the input UTILITY › SYNC sets for the audio tempo and the AUDIO IN sync alike, "– – –"
// until it is known; SET takes it over) · NUDGE ◀ RESET ▶ · metronome toggle with its LED; QUANTIZE as one Segmented
// row of the record quantise list; the hint line.
//   - The BPM field has the focus on open (UID-626); the rotary edits the focused field (BPM ±1, SHIFT ±0.1; SWING;
//     QUANTIZE one segment per detent), push moves the focus BPM → SWING → QUANTIZE (UID-631); SHIFT + push toggles
//     the metronome. A tap focuses a field; a tap on its stepper's + / − half steps it; a tap on a QUANTIZE segment
//     selects it at once (UID-628).
//   - TAP flashes accent-weak for motion.fast per tap; from the second tap the BPM is the average of the last 4
//     intervals (UID-627, SYN-003; 2 s without a tap restarts).
//   - ◀ / ▶ act while held (nudge −1 / +1, 0 on release, SYN-005), both on internal clock and under external clock
//     sync; RESET resets the external clock nudge offset (`transport.nudgeReset`) and is enabled when synced
//     externally or when an offset is active. An external clock (UiState::syncBadge) disables BPM (with the source
//     badge) and TAP (unless AUDIO IN sync is active, UID-630).
//   - AUDIO IN sync (v2, BpmQuantizeView::audioSync): the AUDIO INPUT BPM box shows the followed grid's tempo
//     ("– – –" while searching, in the warning colour while holding) and TAP becomes BEAT 1: pressed (on screen or
//     the TAP key) on a downbeat it marks the beat heard as the bar's beat 1 (command sync.beatOne), and the box
//     shows BAR once one is marked.
// Values: project.tempo and project.swing (0–75 %, as the stock screen shows it); the record quantise grid and the metronome come from the view "bpmQuantize" and change by commands
// (BpmQuantizeView.h, Commands.md). The panel writes the context bar's BPM / QUANTIZE texts (UiState) until the
// transport feeds them.
#include "gui/core/Layout.h"
#include "gui/core/Popup.h"
#include "gui/core/ScreenHost.h"
#include "gui/core/UiState.h"
#include "gui/screens/Screens.h"
#include "gui/screens/bpmquantize/BpmQuantizeView.h"
#include "gui/screens/bpmquantize/TapTempo.h"
#include "gui/theme/Draw.h"
#include "gui/theme/Glyphs.h"
#include "gui/widgets/BigValueField.h"
#include "gui/widgets/Button.h"
#include "gui/widgets/Segmented.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>

namespace gui::screens
{
namespace
{
namespace tk = ::gui::tokens;
namespace L = layout;
using Kind = hal::ControlEvent::Kind;

// PR-D2 D-17/D-18: Strict 4 lpx modal layout inside L::modalPanel {88,64,1104,640} (y=64..704),
// hero prominence for RECORD QUANTIZE (removed from ContextBar per D-03) and generous bottom margin (36 lpx).
constexpr RectF kTap {120, 148, 336, 148}, kBpm {472, 148, 336, 148}, kSwing {824, 148, 336, 148},
    kAudio {120, 328, 336, 88}, kSet {328, 344, 112, 56}, kSlower {472, 328, 184, 88}, kReset {664, 328, 184, 88},
    kFaster {856, 328, 184, 88}, kMetronome {1056, 328, 104, 88}, kQuantizeBox {120, 432, 1040, 136},
    kQuantize {136, 472, 1008, 80}, kSceneLaunch {320, 584, 840, 52};
static_assert(L::onGrid(kTap) && L::onGrid(kBpm) && L::onGrid(kSwing) && L::onGrid(kAudio) && L::onGrid(kSet) &&
              L::onGrid(kSlower) && L::onGrid(kReset) && L::onGrid(kFaster) && L::onGrid(kMetronome) &&
              L::onGrid(kQuantizeBox) && L::onGrid(kQuantize) && L::onGrid(kSceneLaunch));
static_assert(L::inside(L::modalPanel, kTap) && L::inside(L::modalPanel, kQuantizeBox) &&
              L::inside(L::modalPanel, kSceneLaunch));
constexpr std::string_view kQuantizeLabels[] = {"OFF", "1/32", "1/16T", "1/16", "1/8T", "1/8"};
constexpr std::string_view kSceneLaunchLabels[] = {"OFF", "STEP", "BEAT", "BAR", "PAT"};
constexpr int kQuantizeCount = 6; // lint-ok: record quantize option count
constexpr int kSceneLaunchCount = 5;
constexpr std::string_view kTempo = "project.tempo", kSwingKey = "project.swing";
constexpr double kAudioRefreshMs = 250.0;

class BpmQuantizePanel final : public Widget
{
public:
    explicit BpmQuantizePanel(const BodyArgs& a) noexcept : host_(a.host) {}
    ~BpmQuantizePanel() override { setNudge(0); }
    RectF bounds() const noexcept override { return layout::modalPanel; }

    void build(DrawList& dl, const UiContext& ctx) const override
    {
        const auto& p = ctx.palette;
        const float rad = std::min(ctx.style.cornerRadius, 2.0f);
        const bool external = host_ != nullptr && ! host_->state().syncBadge.empty();
        publish();
        // Centred title (bpm-quantize.md "Title bar"): the Modal draws it at the left; repaint the band's text area.
        const auto panel = layout::modalPanel;
        dl.fill({panel.x + 12, panel.y + 8, 360, 40}, p.surface2);
        dl.text(panel.x + panel.w / 2, panel.y + 28, Align::Centre, TextStyleId::Title, p.text1, "BPM/QUANTIZE");

        caption(dl, ctx, 120, 136, 688, "BPM");
        caption(dl, ctx, 824, 136, 336, "SWING");
        const auto v = view();
        const bool flash = ctx.nowMs - tapAtMs_ < tk::motionFastMs;
        const std::string_view tapLabel = v.audioSync ? "BEAT 1" : "TAP";
        Button::draw(dl, ctx, kTap, {tapLabel, ButtonStyle::Plain, ! tapEnabled(v, external), flash});
        if (flash)
        {
            dl.fill(kTap, p.accentWeak, rad);
            dl.stroke(kTap, p.accent, ctx.style.focusOutlineWidth, rad);
            dl.text(kTap.x + kTap.w / 2, kTap.y + kTap.h / 2 + 1, Align::Centre, TextStyleId::Label, p.text1, tapLabel);
        }

        // Under an external clock the followed tempo (the context bar's text), not the project's stored one.
        const float bpm = external ? std::strtof(host_->state().bpm.text, nullptr) : value(kTempo, 120.0f);
        const long tenths = std::lround(static_cast<double>(bpm) * 10.0);
        whole_.format("%ld", tenths / 10);
        fraction_.format(".%ld", tenths % 10);
        BigValueModel b {whole_.view(), fraction_.view(),
                         ! external,    focus_ == 0,
                         external,      host_ != nullptr ? host_->state().syncBadge : std::string_view {}};
        BigValueField::draw(dl, ctx, kBpm, b);
        swingText_.format("%ld", std::lround(value(kSwingKey, 0.0f)));
        BigValueModel sw {swingText_.view(), "%", true, focus_ == 1, false, {}, 176, 8, 6};
        BigValueField::draw(dl, ctx, kSwing, sw);

        caption(dl, ctx, 120, 312, kAudio.w, "AUDIO INPUT BPM");
        caption(dl, ctx, 472, 312, 568, "NUDGE");
        dl.fill(kAudio, p.surface2, rad);
        dl.stroke(kAudio, p.borderStrong, ctx.style.outlineWidth, rad);
        builtAt_ = ctx.nowMs;
        if (v.audioSync && v.syncState != 0) // AUDIO IN sync: the followed grid's tempo (warning colour: holding)
        {
            audioText_.format("%.1f", static_cast<double>(v.syncBpm));
            dl.text(148, kAudio.y + 42, Align::Left, TextStyleId::ValueL, v.syncState == 2 ? p.warn : p.text1,
                    audioText_.view());
            if (v.barMarked)
                dl.text(148, kAudio.y + 72, Align::Left, TextStyleId::Caption, p.text2, "BAR");
        }
        else if (v.audioValid && ! v.audioSync) // the monitored input's tempo (manual A p.16); SET takes it over
        {
            audioText_.format("%.1f", static_cast<double>(v.audioBpm));
            dl.text(148, kAudio.y + 44, Align::Left, TextStyleId::ValueL, p.text1, audioText_.view());
        }
        else
            dl.text(148, kAudio.y + 44, Align::Left, TextStyleId::ValueL, p.text3, "\xE2\x80\x93 \xE2\x80\x93 \xE2\x80\x93");
        Button::draw(dl, ctx, kSet, {"SET", ButtonStyle::Plain, ! v.audioValid || external}); // UID-633
        const bool hasOffset = std::isfinite(v.nudgeOffsetMs) && std::fabs(v.nudgeOffsetMs) >= 0.05f;
        std::string_view nudgeLine2 {};
        if (hasOffset)
        {
            nudgeText_.format("%+.1f ms", static_cast<double>(v.nudgeOffsetMs));
            nudgeLine2 = nudgeText_.view();
        }
        drawnOffsetMs_ = v.nudgeOffsetMs;
        Button::draw(dl, ctx, kSlower, {"\xE2\x97\x80", ButtonStyle::Plain, false, held_ < 0});
        Button::draw(dl, ctx, kReset, {"RESET", ButtonStyle::Plain, ! external && ! hasOffset, false, false, nudgeLine2});
        Button::draw(dl, ctx, kFaster, {"\xE2\x96\xB6", ButtonStyle::Plain, false, held_ > 0});
        // Metronome: rigid LED toggle with metronome icon (UID-634, D-18).
        const bool on = view().metronome;
        dl.fill(kMetronome, p.surface2, rad);
        dl.stroke(kMetronome, on ? p.accent : p.borderStrong, ctx.style.outlineWidth, rad);
        dl.fill({kMetronome.x + 12, kMetronome.y + 8, kMetronome.w - 24, 4}, on ? p.accent : p.borderStrong, 1);
        const float mx = kMetronome.x + 40, my = kMetronome.y + 70;
        glyph::line(dl, mx, my, mx + 8, my - 36, 2, p.text1);
        glyph::line(dl, mx + 8, my - 36, mx + 16, my - 36, 2, p.text1);
        glyph::line(dl, mx + 16, my - 36, mx + 24, my, 2, p.text1);
        glyph::line(dl, mx + 24, my, mx, my, 2, p.text1);
        glyph::line(dl, mx + 12, my - 10, mx + 26, my - 28, 2, p.text1);

        // Hero QUANTIZE block (PR-D2 D-17: primary control since QUANTIZE left ContextBar).
        const int qIdx = quantize();
        dl.fill(kQuantizeBox, p.surface2, rad);
        dl.stroke(kQuantizeBox, focus_ == 2 ? p.accent : p.borderStrong,
                  focus_ == 2 ? ctx.style.focusOutlineWidth : ctx.style.outlineWidth, rad);
        dl.fill({kQuantizeBox.x, kQuantizeBox.y, 4.0f, kQuantizeBox.h}, p.accent, rad);
        dl.text(kQuantizeBox.x + 16, kQuantizeBox.y + 22, Align::Left, TextStyleId::Label, p.accent, "QUANTIZE");
        dl.text(kQuantizeBox.x + 124, kQuantizeBox.y + 22, Align::Left, TextStyleId::Caption, p.text2,
                "RECORD STEP GRID");
        const RectF activePill {kQuantizeBox.right() - 108, kQuantizeBox.y + 8, 92, 24};
        dl.fill(activePill, p.accentWeak, rad);
        dl.stroke(activePill, p.accent, 1.0f, rad);
        dl.text(activePill.x + activePill.w * 0.5f, activePill.y + 12, Align::Centre, TextStyleId::Label, p.accent,
                kQuantizeLabels[qIdx]);
        SegmentedModel q {kQuantizeLabels, qIdx, 0, {}, p.surface2, focus_ == 2};
        Segmented::draw(dl, ctx, kQuantize, q);

        dl.text(120, kSceneLaunch.y + kSceneLaunch.h / 2, Align::Left, TextStyleId::Label, p.text2, "SCENE LAUNCH");
        SegmentedModel sl {kSceneLaunchLabels, sceneLaunch(), 0, {}, p.surface1, focus_ == 3};
        Segmented::draw(dl, ctx, kSceneLaunch, sl);
        dl.text(640, 668, Align::Centre, TextStyleId::Caption, p.text3,
                "Turn selector to edit \xC2\xB7 SHIFT + turn for 0.1 BPM \xC2\xB7 BACK closes");
    }
    // The AUDIO INPUT BPM reading refreshes four times per second (domain/InputBpm polls as the view is read).
    bool dirty(double nowMs) const override
    {
        return nowMs - tapAtMs_ < tk::motionFastMs + 20 || held_ != 0 ||
               std::fabs(view().nudgeOffsetMs - drawnOffsetMs_) >= 0.01f || nowMs - builtAt_ >= kAudioRefreshMs;
    }

    bool handle(const hal::ControlEvent& e, UiContext& ctx) override
    {
        if (host_ == nullptr)
            return false;
        auto& state = host_->state();
        const bool external = ! state.syncBadge.empty();
        if (e.control == hal::Control::Selector && e.kind == Kind::Turn)
        {
            turn(e.value, external);
            return true;
        }
        if (e.control == hal::Control::SelectorPush && e.kind == Kind::Press)
        {
            if (state.shift) // SHIFT + push toggles the metronome (its LED toggle is touch-only)
                toggleMetronome();
            else
                focus_ = (focus_ + 1) % 4; // BPM → SWING → QUANTIZE → SCENE LAUNCH → BPM
            return true;
        }
        if (e.control == hal::Control::ExtTap && e.kind == Kind::Press && tapEnabled(view(), external))
        {
            tap(ctx.nowMs);
            return true;
        }
        if (e.control == hal::Control::ExtNudgeDown || e.control == hal::Control::ExtNudgeUp)
        {
            const int dir = e.control == hal::Control::ExtNudgeUp ? 1 : -1;
            setNudge(e.kind == Kind::Press ? dir : 0);
            return true;
        }
        if (! touch::isTouch(e))
            return false;
        const float x = touch::x(e), y = touch::y(e);
        if (e.value == touch::kDrag && dragField_ >= 0) // a vertical drag on BPM / SWING turns it, 8 px per detent
        {
            const int detents = static_cast<int>((dragY_ - y) / (8 * touch::kToCanvas));
            if (detents != 0)
            {
                focus_ = dragField_;
                turn(detents, external);
                dragY_ -= static_cast<float>(detents) * 8 * touch::kToCanvas;
            }
            return true;
        }
        if (e.value == touch::kUp)
        {
            setNudge(0);
            dragField_ = -1;
            return false; // the Modal's own handling (✕) still sees the release
        }
        if (e.value != touch::kDown)
            return false;
        if (contains(kTap, x, y))
        {
            if (tapEnabled(view(), external))
                tap(ctx.nowMs);
            return true;
        }
        if (contains(kBpm, x, y) || contains(kSwing, x, y))
        {
            const int field = contains(kBpm, x, y) ? 0 : 1;
            const BigValueModel m = field == 0 ? BigValueModel {whole_.view(), fraction_.view(), ! external,
                                                                focus_ == 0, external}
                                               : BigValueModel {swingText_.view(), "%", true, focus_ == 1, false};
            if (const int d = BigValueField::stepAt(field == 0 ? kBpm : kSwing, m, x, y); d != 0)
            {
                focus_ = field;
                turn(d, external);
            }
            focus_ = field;
            dragField_ = field;
            dragY_ = y;
            return true;
        }
        if (contains(kSet, x, y))
        {
            if (const auto v = view(); v.audioValid && ! external)
                if (const auto* s = host_->values().spec(kTempo))
                    set(kTempo, std::round(s->clamp(v.audioBpm) * 10.0f) / 10.0f);
            return true;
        }
        if (contains(kQuantize, x, y))
        {
            const int seg = std::clamp(static_cast<int>((x - kQuantize.x) / (kQuantize.w / kQuantizeCount)), 0,
                                       kQuantizeCount - 1);
            host_->command({"seq.recordQuantize", seg});
            focus_ = 2;
            return true;
        }
        if (contains(kSceneLaunch, x, y))
        {
            const int seg = std::clamp(static_cast<int>((x - kSceneLaunch.x) / (kSceneLaunch.w / kSceneLaunchCount)), 0,
                                       kSceneLaunchCount - 1);
            host_->state().sceneLaunchQuantize = seg;
            host_->command({"scene.launchQuantize", seg});
            focus_ = 3;
            return true;
        }
        if (contains(kReset, x, y))
        {
            if (external || std::fabs(view().nudgeOffsetMs) >= 0.05f)
            {
                setNudge(0);
                host_->command({"transport.nudgeReset", 0});
            }
            return true;
        }
        if (contains(kSlower, x, y) || contains(kFaster, x, y))
        {
            setNudge(contains(kFaster, x, y) ? 1 : -1);
            return true;
        }
        if (contains(kMetronome, x, y))
        {
            toggleMetronome();
            return true;
        }
        return false;
    }

private:
    BpmQuantizeView view() const
    {
        const auto* v = host_ != nullptr ? host_->viewAs<BpmQuantizeView>("bpmQuantize") : nullptr;
        return v != nullptr ? *v : BpmQuantizeView {};
    }
    int quantize() const { return std::clamp(view().recordQuantize, 0, kQuantizeCount - 1); }
    int sceneLaunch() const
    {
        return host_ != nullptr ? std::clamp(host_->state().sceneLaunchQuantize, 0, kSceneLaunchCount - 1) : 4;
    }
    float value(std::string_view key, float fallback) const
    {
        return host_ != nullptr && host_->values().spec(key) != nullptr ? host_->values().get(key, 0) : fallback;
    }
    void caption(DrawList& dl, const UiContext& ctx, float x, float y, float w, std::string_view text) const
    {
        const float cw = ctx.measure ? ctx.measure(TextStyleId::Caption, text) : 8.0f * static_cast<float>(text.size());
        draw::captionLine(dl, ctx.palette, x, y, w, text, cw, ctx.palette.surface1);
    }
    // The context bar's BPM | QUANTIZE readout follows the values at once (UID-628). Under an external clock the BPM
    // text is the followed tempo, never the project's.
    void publish() const
    {
        if (host_ == nullptr)
            return;
        auto& state = host_->state();
        if (host_->values().spec(kTempo) != nullptr && state.syncBadge.empty())
            state.bpm.format("%.1f", static_cast<double>(value(kTempo, 120)));
        state.quantize.set(kQuantizeLabels[quantize()]);
    }
    void set(std::string_view key, float v)
    {
        if (const auto* s = host_->values().spec(key))
            host_->values().set(key, 0, s->clamp(v));
    }
    void turn(int detents, bool external)
    {
        switch (focus_)
        {
        case 0:
            if (const auto* s = host_->values().spec(kTempo); s != nullptr && ! external) // 1 BPM, SHIFT 0.1 (SYN-002)
            {
                const float v = s->step(value(kTempo, 120), detents, host_->state().shift);
                set(kTempo, std::round(v * 10.0f) / 10.0f);
            }
            break;
        case 1:
            if (const auto* s = host_->values().spec(kSwingKey))
                set(kSwingKey, s->step(value(kSwingKey, 0), detents, false));
            break;
        case 2:
            host_->command({"seq.recordQuantize", std::clamp(quantize() + detents, 0, kQuantizeCount - 1)});
            break;
        default:
        {
            const int next = std::clamp(sceneLaunch() + detents, 0, kSceneLaunchCount - 1);
            host_->state().sceneLaunchQuantize = next;
            host_->command({"scene.launchQuantize", next});
            break;
        }
        }
        publish();
    }
    void toggleMetronome() { host_->command({"transport.metronome", view().metronome ? 0 : 1}); }
    // TAP sets the tempo (not under an external clock); under AUDIO IN sync it is BEAT 1, once the grid is found.
    static bool tapEnabled(const BpmQuantizeView& v, bool external)
    {
        return v.audioSync ? v.syncState != 0 : ! external;
    }
    void tap(double nowMs)
    {
        tapAtMs_ = nowMs;
        if (view().audioSync)
        {
            host_->command({"sync.beatOne", 0});
            return;
        }
        if (const auto bpm = tapTempo_.tap(nowMs); bpm && host_->values().spec(kTempo) != nullptr)
            set(kTempo, static_cast<float>(std::round(*bpm * 10.0) / 10.0));
        publish();
    }
    void setNudge(int dir)
    {
        if (held_ == dir)
            return;
        held_ = dir;
        if (host_ != nullptr)
            host_->command({"transport.nudge", dir});
    }

    ScreenHost* host_;
    int focus_ = 0; // the BPM field has the focus on open (UID-626)
    int held_ = 0;
    int dragField_ = -1; // the field a running touch drag turns
    float dragY_ = 0;
    double tapAtMs_ = -1e9;
    TapTempo tapTempo_;
    mutable FixedText<8> whole_, fraction_, swingText_, audioText_;
    mutable FixedText<20> nudgeText_;
    mutable float drawnOffsetMs_ = 0.0f;
    mutable double builtAt_ = -1e9; // the last build (the AUDIO INPUT BPM refresh)
};

std::unique_ptr<Widget> makeBpmQuantize(const ScreenSpec&, const BodyArgs& a)
{
    return std::make_unique<BpmQuantizePanel>(a);
}
} // namespace

void registerBpmQuantize(ScreenRegistry&, BodyRegistry& bodies)
{
    bodies.add("BpmQuantizePanel", &makeBpmQuantize);
}

void registerBpmQuantizePopup(PopupRegistry& popups)
{
    popups.add({.kind = PopupSpec::Kind::Modal,
                .id = "bpmQuantize",
                .title = "BPM/QUANTIZE",
                .bodyComponent = "BpmQuantizePanel"});
}
} // namespace gui::screens
