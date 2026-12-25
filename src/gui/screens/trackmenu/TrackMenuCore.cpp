#include "gui/core/Feeds.h"
#include "gui/popups/PluginSelectView.h"
#include "gui/screens/Screens.h"
#include "gui/screens/TrackInfo.h"
#include "gui/screens/plugin/PluginView.h"
#include "gui/screens/sequence/SequenceView.h"
#include "gui/screens/trackmenu/TrackMenuInternal.h"
#include "gui/theme/Draw.h"
#include "gui/theme/Theme.h"
#include "gui/widgets/Button.h"
#include "params/Display.h"

#include <algorithm>
#include <cmath>
#include <memory>

namespace gui::screens
{
namespace trackmenu_detail
{
namespace
{
namespace env = ::params::display::ampenv;
} // namespace

TrackPanel::TrackPanel(const BodyArgs& a) noexcept : host_(a.host), knobs_(a.host)
{
    if (host_ != nullptr)
    {
        auto& st = host_->state();
        mode_ = trackMode(*host_, st.selectedTrack);
        const bool sameReturn = st.trackMenuReturnTrack == st.selectedTrack && st.trackMenuReturnMode == mode_;
        focus_ = sameReturn && st.trackMenuReturnFocus >= 0 && focusable(st.trackMenuReturnFocus)
                     ? st.trackMenuReturnFocus
                     : layout().defaultFocus;
        st.trackMenuReturnFocus = -1;
        st.trackMenuReturnTrack = -1;
        st.trackMenuReturnMode = -1;
        boundFocus_ = -2;
    }
}

void TrackPanel::build(DrawList& dl, const UiContext& ctx) const
{
    if (host_ == nullptr)
        return;
    hasScrollingText_ = false;
    auto& h = *host_;
    const auto& p = ctx.palette;
    const float rad = std::min(ctx.style.cornerRadius, 2.0f);
    const int t = h.state().selectedTrack;
    const int mode = trackMode(h, t);
    if (mode != mode_)
    {
        mode_ = mode;
        focus_ = layout().defaultFocus;
    }
    if (const auto* v = mode_ == kPluginMode ? h.viewAs<PluginPageView>("plugin.page") : nullptr)
        pluginChanges_ = v->changes;
    bindFocused();

    const auto colour = theme::trackColour(padColour(h, t));
    dl.fill(kOuter, p.surface1, rad);
    dl.stroke(kOuter, colour, tk::borderTrackFrame, rad);

    // Dividers separating the 3 calm Pioneer bands.
    draw::hline(dl, 32.0f, 1248.0f, kBand1DivY, p.border);
    draw::hline(dl, 32.0f, 1248.0f, kBand2DivY, p.border);

    drawBand1(dl, ctx, t, colour);
    drawBand2(dl, ctx, t, colour);
    drawBand3(dl, ctx, t, colour);

    if (h.state().shift)
    {
        dl.fill(kTrackShiftBar, p.surface1, rad);
        dl.stroke(kTrackShiftBar, p.accent, ctx.style.outlineWidth, rad);
        Button::draw(dl, ctx, trackShiftActionRect(0), {"COPY TO TRACK", ButtonStyle::Plain});
        Button::draw(dl, ctx, trackShiftActionRect(1), {"COPY TO RACK", ButtonStyle::Plain});
        Button::draw(dl, ctx, trackShiftActionRect(2), {"DELETE TRACK", ButtonStyle::Destructive});
    }
}

bool TrackPanel::dirty(double) const
{
    if (host_ == nullptr)
        return false;
    const auto& st = host_->state();
    if (hasScrollingText_ && st.scrollNames && ! st.reduceMotion)
        return true;
    if (host_->feeds().position(st.selectedTrack) >= 0 || st.selected().loading >= 0 || st.stepHeld > 0 || st.playing)
        return true;
    const auto& lvl = host_->feeds().track(st.selectedTrack);
    const float peakDb = std::max(lvl.db[0], lvl.db[1]);
    if (std::fabs(peakDb - paintedMeterDb_) > 0.25f)
        return true;
    if (const auto* dc = host_->viewAs<DeviceChainView>("device.chain");
        dc != nullptr && dc->changes != paintedChainChanges_)
        return true;
    const auto* v = mode_ == kPluginMode ? host_->viewAs<PluginPageView>("plugin.page") : nullptr;
    return v != nullptr && v->changes != pluginChanges_;
}

bool TrackPanel::stripTurn(int column0, const ColumnSpec&, int detents, bool fine)
{
    return PluginKnobs::isKey(boundKey(column0)) && knobs_.stripTurn(column0, detents, fine);
}

void TrackPanel::rememberReturnFocus(int item) const noexcept
{
    if (host_ == nullptr)
        return;
    auto& st = host_->state();
    st.trackMenuReturnFocus = item;
    st.trackMenuReturnTrack = st.selectedTrack;
    st.trackMenuReturnMode = mode_;
}

RectF TrackPanel::actionRect(int i) const noexcept
{
    return layout().actionCount == 4 ? action4Rect(i) : action3Rect(i);
}

RectF TrackPanel::cardRect(int i) const noexcept
{
    const auto& lay = layout();
    if (lay.cardCount == 4)
        return kMidiCards[std::clamp(i, 0, 3)];
    if (lay.cardCount == 2)
        return kDualCards[std::clamp(i, 0, 1)];
    return kSampleCards[std::clamp(i, 0, 2)];
}

bool TrackPanel::focusable(int i) const noexcept
{
    const auto& lay = layout();
    if (i < 0 || i >= kFocusCount)
        return false;
    if (i == kFocusMute)
        return true;
    if (i >= kFocusAct0 && i <= kFocusAct3)
        return (i - kFocusAct0) < lay.actionCount;
    if (i >= kFocusCard0 && i <= kFocusCard3)
        return (i - kFocusCard0) < lay.cardCount;
    if (i == kFocusChain)
        return lay.hasDeviceChain;
    if (i == kFocusSeq || i == kFocusMotion)
        return lay.hasSequence;
    return false;
}

std::string_view TrackPanel::boundKey(int column0) const noexcept
{
    return boundStrip_ != nullptr && column0 >= 0 && column0 < base::kKnobs
               ? boundStrip_->columns[static_cast<std::size_t>(column0)]
               : std::string_view{};
}

const StripSpec* TrackPanel::fxStrip() const
{
    fxStripIndex_ ^= 1;
    auto& strip = fxStrips_[static_cast<std::size_t>(fxStripIndex_)];
    strip = {"DEVICE CHAIN", {}, 0};
    const auto* fxs = host_->viewAs<FxSlotsView>("fx.slots");
    const auto hasAnyColumn = [](const std::array<std::string_view, base::kKnobs>& cols) noexcept
    {
        for (const auto k : cols)
            if (! k.empty())
                return true;
        return false;
    };
    if (const auto* dc = host_->viewAs<DeviceChainView>("device.chain"))
    {
        const auto& sc = dc->scopes[static_cast<std::size_t>(DeviceScope::Track)];
        const int count = std::min(sc.capacity, kMaxSlots);
        for (int u = 0; u < count; ++u)
        {
            const auto& sl = sc.slots[static_cast<std::size_t>(u)];
            if (fxIsNone(sl.effect))
                continue;
            if (hasAnyColumn(sl.page1))
            {
                strip.columns = sl.page1;
                return &strip;
            }
            if (u < 2 && fxs != nullptr)
            {
                const auto& fv = fxSlotOf(fxs, u == 0 ? FxSlot::Fx1 : FxSlot::Fx2);
                if (! fxIsNone(fv.effect))
                {
                    strip.columns = fv.columns;
                    return &strip;
                }
            }
            return &strip;
        }
    }
    for (const FxSlot s : {FxSlot::Fx1, FxSlot::Fx2})
    {
        const auto& v = fxSlotOf(fxs, s);
        if (! fxIsNone(v.effect))
        {
            strip.columns = v.columns;
            break;
        }
    }
    return &strip;
}

const StripSpec* TrackPanel::stripOf(int i) const
{
    const auto& lay = layout();
    if (i == kFocusMute)
        return &kMuteModeStrip;
    if (i >= kFocusAct0 && i <= kFocusAct3 && (i - kFocusAct0) < lay.actionCount)
    {
        const auto* s = lay.actions[static_cast<std::size_t>(i - kFocusAct0)].strip;
        return s == &kPluginStrip ? knobs_.strip() : s;
    }
    if (i >= kFocusCard0 && i <= kFocusCard3 && (i - kFocusCard0) < lay.cardCount)
    {
        const auto* s = lay.cards[static_cast<std::size_t>(i - kFocusCard0)].strip;
        return s == &kPluginStrip ? knobs_.strip() : s;
    }
    if (i == kFocusChain)
        return fxStrip();
    if (i == kFocusSeq)
        return &kSeqStrip;
    if (i == kFocusMotion)
        return &kMotionStrip;
    return nullptr;
}

bool TrackPanel::pluginFocused() const noexcept
{
    const auto& lay = layout();
    if (focus_ >= kFocusAct0 && focus_ <= kFocusAct3 && (focus_ - kFocusAct0) < lay.actionCount)
        return lay.actions[static_cast<std::size_t>(focus_ - kFocusAct0)].strip == &kPluginStrip;
    if (focus_ >= kFocusCard0 && focus_ <= kFocusCard3 && (focus_ - kFocusCard0) < lay.cardCount)
        return lay.cards[static_cast<std::size_t>(focus_ - kFocusCard0)].strip == &kPluginStrip;
    return false;
}

void TrackPanel::bindFocused() const
{
    const auto* dc = host_->viewAs<DeviceChainView>("device.chain");
    const auto* fxs = host_->viewAs<FxSlotsView>("fx.slots");
    const std::uint32_t ck = (focus_ == kFocusChain && dc != nullptr) ? (dc->changes + 1u) : 0u;
    const std::uint32_t fk = (focus_ == kFocusChain && fxs != nullptr) ? (fxs->changes + 1u) : 0u;
    const StripSpec* plugin = pluginFocused() ? knobs_.strip() : nullptr;
    if (focus_ == boundFocus_ && ck == boundChain_ && fk == boundFx_ && plugin == boundPlugin_)
        return;
    boundFocus_ = focus_;
    boundChain_ = ck;
    boundFx_ = fk;
    boundPlugin_ = plugin;
    boundStrip_ = plugin != nullptr ? plugin : stripOf(focus_);
    host_->bindStrip(boundStrip_);
}

std::string_view TrackPanel::bypassParamOfCard(int cardIdx) const noexcept
{
    if (cardIdx < 0 || cardIdx >= layout().cardCount)
        return {};
    const auto id = layout().cards[static_cast<std::size_t>(cardIdx)].id;
    if (id == "playback")
        return "playback.bypass";
    if (id == "ampEnvelope")
        return "env.bypass";
    if (id == "lfo")
        return "lfo.bypass";
    if (id == "cc1")
        return "midi.cc1Bypass";
    if (id == "cc2")
        return "midi.cc2Bypass";
    if (id == "plugin")
        return "plugin.bypass";
    return {};
}

bool TrackPanel::cardBypassed(int cardIdx) const
{
    const auto id = bypassParamOfCard(cardIdx);
    return ! id.empty() && trackFlag(*host_, id, state().selectedTrack);
}

bool TrackPanel::hasPluginLoaded() const noexcept
{
    const auto* v = host_->viewAs<popups::PluginSelectView>("plugin.select");
    return v != nullptr && ! v->currentName.empty();
}

TrackPanel::SlotInfo TrackPanel::readDeviceSlotFrom(int u, const DeviceChainView* dc, const DeviceMatrixView*& mv,
                                                    bool& mvResolved, const FxSlotsView*& fxs,
                                                    bool& fxsResolved) const noexcept
{
    SlotInfo out;
    const int track0 = (state().selectedTrack - 1) & (base::kTracks - 1);
    if (dc != nullptr)
    {
        const auto& sc = dc->scopes[static_cast<std::size_t>(DeviceScope::Track)];
        if (u >= 0 && u < sc.capacity && u < kMaxSlots)
        {
            const auto& sl = sc.slots[static_cast<std::size_t>(u)];
            out.available = sl.available;
            out.bypass = sl.bypass;
            out.sidechain = sl.sidechain;
            out.occupied = ! sl.effect.empty() && ! fxIsNone(sl.effect);
            out.effect = sl.effect;
            out.icon = sl.icon;
            out.name = sl.name.empty() ? sl.effect : sl.name;
            return out;
        }
    }
    if (! mvResolved)
    {
        mv = host_->viewAs<DeviceMatrixView>("device.matrix");
        mvResolved = true;
    }
    if (mv != nullptr)
    {
        if (u >= 0 && u < kMaxSlots)
        {
            const auto& sl = mv->tracks[static_cast<std::size_t>(track0)][static_cast<std::size_t>(u)];
            out.available = sl.available;
            out.bypass = sl.bypass;
            out.sidechain = sl.sidechain;
            out.occupied = sl.occupied;
            out.effect = sl.effect.view();
            out.name = sl.name.view().empty() ? sl.effect.view() : sl.name.view();
            return out;
        }
    }
    if (u == 0 || u == 1)
    {
        if (! fxsResolved)
        {
            fxs = host_->viewAs<FxSlotsView>("fx.slots");
            fxsResolved = true;
        }
        const auto& fv = fxSlotOf(fxs, u == 0 ? FxSlot::Fx1 : FxSlot::Fx2);
        out.occupied = ! fxIsNone(fv.effect);
        out.bypass = fv.bypass;
        out.effect = fv.effect;
        out.icon = fv.icon;
        out.name = fv.name.empty() ? fv.effect : fv.name;
    }
    return out;
}

TrackPanel::SlotInfo TrackPanel::readDeviceSlot(int u) const noexcept
{
    const auto* dc = host_->viewAs<DeviceChainView>("device.chain");
    const DeviceMatrixView* mv = nullptr;
    const FxSlotsView* fxs = nullptr;
    bool mvResolved = false;
    bool fxsResolved = false;
    return readDeviceSlotFrom(u, dc, mv, mvResolved, fxs, fxsResolved);
}

int TrackPanel::sequenceBarCount() const noexcept
{
    const auto* sv = host_->viewAs<SequenceView>("sequence");
    const int len = sv != nullptr ? std::clamp(sv->length, 1, base::kStepsPerPattern) : kStepsPerBar;
    return std::max(1, (len + kStepsPerBar - 1) / kStepsPerBar);
}

int TrackPanel::effectiveBar0() const noexcept
{
    const auto* sv = host_->viewAs<SequenceView>("sequence");
    const int bars = sequenceBarCount();
    if (state().sequenceFollow && state().playing && sv != nullptr && sv->playStep >= 1)
        return std::clamp((sv->playStep - 1) / kStepsPerBar, 0, bars - 1);
    return std::clamp(state().shownBar, 0, bars - 1);
}

std::uint8_t TrackPanel::lockedCards() const
{
    const auto& st = state();
    if (st.stepHeld <= 0)
        return 0;
    std::uint8_t mask = 0;
    const auto& lay = layout();
    for (int i = 0; i < lay.cardCount; ++i)
    {
        const auto* strip = lay.cards[static_cast<std::size_t>(i)].strip;
        if (strip == nullptr)
            continue;
        for (const auto key : strip->columns)
        {
            float v = 0;
            if (! key.empty() && host_->values().lockOf(key, st.trackScope(), st.heldPatternStep(), v))
            {
                mask |= static_cast<std::uint8_t>(1u << i);
                break;
            }
        }
    }
    return mask;
}

EnvelopeModel TrackPanel::envelopeModel(int t, std::uint32_t colour) const
{
    EnvelopeModel m;
    m.colour = colour;
    const bool sync = trackFlag(*host_, "env.sync", t);
    const double bpm = state().effectiveBpm();
    const auto ia = env::clampIndex(env::EnvStage::Attack, trackParam(*host_, "env.attack", t));
    const auto ih = env::clampIndex(env::EnvStage::Hold, trackParam(*host_, "env.hold", t, 128));
    const auto id = env::clampIndex(env::EnvStage::Attack, trackParam(*host_, "env.decay", t, 0));
    const auto is = env::clampIndex(env::EnvStage::Attack, trackParam(*host_, "env.sustain", t, 127));
    const auto ir = env::clampIndex(env::EnvStage::Release, trackParam(*host_, "env.release", t, 0));
    m.sync = sync;
    m.attackS = env::envSeconds(env::EnvStage::Attack, ia, sync, bpm);
    m.holdInf = env::isInfinite(env::EnvStage::Hold, ih);
    m.holdS = m.holdInf ? 0.35f : env::envSeconds(env::EnvStage::Hold, ih, sync, bpm);
    m.decayS = id == 0 ? 0.0 : env::envSecondsExact(env::EnvStage::Release, id, sync, bpm);
    m.sustain01 = static_cast<float>(is) / 127.0f;
    m.releaseInf = env::isInfinite(env::EnvStage::Release, ir);
    m.releaseS = m.releaseInf ? 0.25f : env::envSeconds(env::EnvStage::Release, ir, sync, bpm);
    m.a = trackFlag(*host_, "env.attackCurve", t) ? EnvCurve::Curve : EnvCurve::Linear;
    m.r = trackFlag(*host_, "env.releaseCurve", t) ? EnvCurve::Curve : EnvCurve::Linear;
    m.windowS = EnvelopeEditor::fitWindow(m);
    return m;
}
} // namespace trackmenu_detail

namespace
{
std::unique_ptr<Widget> makeTrackMenu(const ScreenSpec&, const BodyArgs& a)
{
    return std::make_unique<trackmenu_detail::TrackPanel>(a);
}
} // namespace

void registerTrackMenu(ScreenRegistry& screens, BodyRegistry& bodies)
{
    bodies.add("TrackPanel", &makeTrackMenu);
    screens.add(ScreenSpec{.id = "track.menu",
                           .title = "TRACK MENU",
                           .parent = "home",
                           .body = BodyTemplate::Full,
                           .contextBar = ContextBarKind::TrackTypeBypass,
                           .rail = {},
                           .bodyComponent = "TrackPanel",
                           .strip = {"BROWSE", {}}});
}
} // namespace gui::screens
