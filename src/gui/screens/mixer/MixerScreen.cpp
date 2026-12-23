// MIXER (PR-D2 D-07 / D-18, ADR-TWL-06): Full-width BodyTemplate::Full console without Left Rail and without 32 touch
// MUTE/SOLO buttons. Real FolderTabs header ([ RACKS | TRACKS ]) fuses with the S1 fader deck; right-slot rigid
// controls provide [FX MODE], [AFS], [BUS FX] and [OUTPUTS]. Exact 4 lpx grid: 16 channels x 68 lpx pitch (64 lpx
// wide) + vertical divider + 3 widened bus return strips (SND A, SND B, MST; 48 lpx pitch / 44 lpx wide). All 19
// strips support direct-over-VU vertical fader drag (markerOver = true), numeric Peak dB hold readouts, passive M/S
// micro-badges, pure square footers (zero FX chips), and frame-only 2 lpx accent selection.
#include "gui/core/CommandIds.h"
#include "gui/core/Layout.h"
#include "gui/core/Owners.h"
#include "gui/core/Touch.h"
#include "gui/core/TouchGesture.h"
#include "gui/screens/Screens.h"
#include "gui/screens/TrackInfo.h"
#include "gui/screens/mixer/Afs.h"
#include "gui/screens/mixer/GainDb.h"
#include "gui/screens/mixer/MixerView.h"
#include "gui/theme/Draw.h"
#include "gui/widgets/Button.h"
#include "gui/widgets/ChannelStrip.h"
#include "gui/widgets/FolderTabs.h"
#include "gui/widgets/Meter.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <memory>

namespace gui::screens
{
namespace
{
namespace tk = ::gui::tokens;
namespace L = layout;
using Kind = hal::ControlEvent::Kind;
constexpr int kTracks = base::kTracks;

constexpr std::string_view kFxModes[] = {"BOTH", "SEND", "MASTER"};

// PR-D2 D-07 / D-18 exact 4 lpx geometry inside BodyTemplate::Full ({16, 128, 1248, 528}).
constexpr RectF kTabsContainer{16.0f, L::contentTop, 1248.0f, L::contentH};
constexpr float kTabH = 44.0f;
constexpr float kTabW = 160.0f;
constexpr float kTabGap = 4.0f;
constexpr float kTabStripW = kTabW * 2.0f + kTabGap; // 324 lpx

constexpr float kRightBtnY = L::contentTop;
constexpr float kRightBtnH = 40.0f;
constexpr RectF kSendAPreBtn{352.0f, kRightBtnY, 132.0f, kRightBtnH};
constexpr RectF kSendBPreBtn{492.0f, kRightBtnY, 132.0f, kRightBtnH};
constexpr RectF kFxModeBtn{632.0f, kRightBtnY, 180.0f, kRightBtnH};
constexpr RectF kAfsBtn{820.0f, kRightBtnY, 172.0f, kRightBtnH};
constexpr RectF kBusFxBtn{1000.0f, kRightBtnY, 128.0f, kRightBtnH};
constexpr RectF kOutputsBtn{1136.0f, kRightBtnY, 128.0f, kRightBtnH};

constexpr float kStripTop = L::contentTop + kTabH + 8.0f;      // 180 lpx
constexpr float kStripH = L::contentBottom - 8.0f - kStripTop; // 468 lpx (ends y = 648, 8 lpx inside S1 body)
constexpr float kDividerLineX =
    ChannelStrip::kD2DividerX + 4.0f; // 1108 lpx (centred between ch 16 @ 1100 and bus 0 @ 1116)

constexpr std::array<FolderTabItem, 2> kLayerTabs{{{"RACKS"}, {"TRACKS"}}};
constexpr std::array<std::string_view, 3> kBusFooters{{"SND A", "SND B", "MST"}};

constexpr bool checkMixerD2Layout() noexcept
{
    const FolderTabsModel tabs{
        .container = kTabsContainer,
        .tabHeight = kTabH,
        .tabWidth = kTabW,
        .tabStripW = kTabStripW,
        .tabGap = kTabGap,
        .tabs = kLayerTabs,
    };
    const RectF body = FolderTabs::bodyRect(tabs);
    const RectF firstCh = ChannelStrip::d2Rect(1, kStripTop, kStripH);
    const RectF lastCh = ChannelStrip::d2Rect(base::kTracks, kStripTop, kStripH);
    const RectF firstBus = ChannelStrip::d2BusRect(0, kStripTop, kStripH);
    const RectF lastBus = ChannelStrip::d2BusRect(2, kStripTop, kStripH);
    return L::onGrid(kTabsContainer) && L::onGrid(body) && L::onGrid(kSendAPreBtn) && L::onGrid(kSendBPreBtn) &&
           L::onGrid(kFxModeBtn) && L::onGrid(kAfsBtn) && L::onGrid(kBusFxBtn) && L::onGrid(kOutputsBtn) &&
           L::onGrid(firstCh) && L::onGrid(lastCh) && L::onGrid(firstBus) && L::onGrid(lastBus) &&
           L::insideTemplate(BodyTemplate::Full, kTabsContainer) &&
           L::insideTemplate(BodyTemplate::Full, kSendAPreBtn) && L::insideTemplate(BodyTemplate::Full, kFxModeBtn) &&
           L::insideTemplate(BodyTemplate::Full, kOutputsBtn) && L::inside(body, firstCh) && L::inside(body, lastCh) &&
           L::inside(body, firstBus) && L::inside(body, lastBus) && (lastCh.x + lastCh.w) < kDividerLineX &&
           kDividerLineX < firstBus.x;
}
static_assert(checkMixerD2Layout(), "PR-D2 D-07 Mixer geometry must lie on 4 lpx grid inside BodyTemplate::Full");

constexpr StripSpec kTrackMixerStrip{
    "TRACK {track}",
    {"track.volume", "track.pan", "send.amount", "send.amountB", "project.sendVolume", "project.sendBVolume"},
    1u << 4};

int volumeIndexAtYInRange(float y, float top, float bottom) noexcept
{
    if (! std::isfinite(y) || ! std::isfinite(top) || ! std::isfinite(bottom) || bottom <= top)
        return 0;
    const float cy = std::clamp(y, top, bottom);
    int best = 0;
    float bestDist = 1e9f;
    for (int i = 0; i <= 127; ++i)
    {
        const float my = gui::meterY(volumeDb(static_cast<float>(i)), top, bottom, ChannelStrip::kMeterTopDb);
        const float d = std::fabs(my - cy);
        if (d < bestDist)
        {
            bestDist = d;
            best = i;
        }
    }
    return std::clamp(best, 0, 127);
}

float volToNorm(int vol, float top, float bottom) noexcept
{
    const float span = std::max(1.0f, bottom - top);
    const float my =
        gui::meterY(volumeDb(static_cast<float>(std::clamp(vol, 0, 127))), top, bottom, ChannelStrip::kMeterTopDb);
    return std::clamp((bottom - my) / span, 0.0f, 1.0f);
}

int normToVol(float norm01, float top, float bottom) noexcept
{
    const float y = bottom - std::clamp(norm01, 0.0f, 1.0f) * std::max(1.0f, bottom - top);
    return volumeIndexAtYInRange(y, top, bottom);
}

class MixerBody final : public Widget, public StripOwner
{
public:
    explicit MixerBody(const BodyArgs& a) noexcept : host_(a.host) {}
    ~MixerBody() override
    {
        if (host_ != nullptr && faderPickup_.active())
            host_->clearTouchOverlay();
    }
    RectF bounds() const noexcept override { return kTabsContainer; }

    bool isRackLayer() const noexcept { return host_ == nullptr || host_->state().mixerLayer == 0; }

    FolderTabsModel tabsModel() const noexcept
    {
        return FolderTabsModel{
            .container = kTabsContainer,
            .tabHeight = kTabH,
            .tabWidth = kTabW,
            .tabStripW = kTabStripW,
            .tabGap = kTabGap,
            .tabs = kLayerTabs,
            .active = isRackLayer() ? 0 : 1,
            .pressed = pressedTab_,
        };
    }

    ChannelStripModel strip(int t) const noexcept
    {
        ChannelStripModel m;
        m.track = t;
        m.variant = ChannelStripModel::Variant::Mixer;
        if (host_ == nullptr)
            return m;
        auto& h = *host_;
        const auto& s = h.state().tracks[static_cast<std::size_t>((t - 1) & (kTracks - 1))];
        const int colour = padColour(h, t);
        m.colour = theme::trackColour(colour);
        m.colourDim = theme::trackColour(colour, true);
        m.hasContent = s.hasContent;
        m.selected = t == h.state().selectedTrack;
        m.faderDb = volumeDb(trackParam(h, "track.volume", t, 100));
        m.pan = trackParam(h, "track.pan", t) / 64.0f;
        m.send01 = trackParam(h, "send.amount", t) / 127.0f;
        const bool hasMuteParam = h.values().spec("track.mute") != nullptr;
        const bool hasSoloParam = h.values().spec("track.solo") != nullptr;
        m.mute = hasMuteParam ? trackFlag(h, "track.mute", t) : s.muted;
        m.solo = hasSoloParam ? trackFlag(h, "track.solo", t) : s.soloed;
        m.otherSolo = anySolo_ && ! m.solo;
        const int mode = trackMode(h, t);
        m.midi = mode == 1 || mode == 3;
        const auto& feeds = h.feeds();
        const auto& lv = feeds.track(t);
        for (int ch = 0; ch < 2; ++ch)
        {
            m.levelDb[ch] = lv.db[ch];
            m.peakDb[ch] = lv.peakDb[ch];
        }
        m.peakHoldDb = feeds.trackPeakHoldDb(t);
        return m;
    }

    ChannelStripModel rackStrip(int r1) const noexcept
    {
        ChannelStripModel m;
        m.track = r1;
        m.variant = ChannelStripModel::Variant::Mixer;
        if (host_ == nullptr)
            return m;
        auto& h = *host_;
        const int r0 = (r1 - 1) & (base::kRackBuses - 1);
        const auto& rack = h.state().racks[static_cast<std::size_t>(r0)];
        const int colIdx = rack.colour >= 0 ? (rack.colour & (base::kRackBuses - 1)) + 1 : r1;
        m.colour = theme::trackColour(colIdx);
        m.colourDim = theme::trackColour(colIdx, true);
        m.hasContent = rack.hasContent || rack.assignedTrackCount > 0 || rack.deviceCount > 0;
        const int activeRack = h.state().activeScene() + 1;
        m.selected = r1 == activeRack;
        m.faderDb = volumeDb(static_cast<float>(std::clamp(rack.volume, 0, 127)));
        m.pan = static_cast<float>(std::clamp(rack.pan, -64, 63)) / 64.0f;
        m.send01 = static_cast<float>(std::clamp(rack.sendA, 0, 127)) / 127.0f;
        m.mute = rack.mute;
        m.solo = rack.solo;
        m.otherSolo = anySolo_ && ! m.solo;
        const auto& feeds = h.feeds();
        if (feeds.live())
        {
            const auto& lv = feeds.rack(r1);
            for (int ch = 0; ch < 2; ++ch)
            {
                m.levelDb[ch] = rack.mute ? -120.0f : lv.db[ch];
                m.peakDb[ch] = rack.mute ? -120.0f : lv.peakDb[ch];
            }
            m.peakHoldDb = rack.mute ? -120.0f : feeds.rackPeakHoldDb(r1);
            const float rawGr = feeds.rackGrDb(r1);
            m.grDb = rack.mute ? 0.0f : -std::clamp(std::fabs(rawGr), 0.0f, 24.0f);
        }
        else
        {
            for (int ch = 0; ch < 2; ++ch)
            {
                m.levelDb[ch] = rack.mute ? -120.0f : rack.levelDb;
                m.peakDb[ch] = rack.mute ? -120.0f : rack.peakDb;
            }
            m.peakHoldDb = rack.mute ? -120.0f : rack.peakDb;
            m.grDb = rack.mute ? 0.0f : -std::clamp(std::fabs(rack.grDb), 0.0f, 24.0f);
        }
        return m;
    }

    void syncStripBinding() const
    {
        if (host_ == nullptr)
            return;
        const bool rack = isRackLayer();
        const int activeRack = rack ? host_->state().activeScene() : -1;
        if (boundValid_ && boundRackLayer_ == rack && boundRack_ == activeRack)
            return;
        boundValid_ = true;
        boundRackLayer_ = rack;
        boundRack_ = activeRack;
        if (! rack)
        {
            host_->bindStrip(&kTrackMixerStrip);
            return;
        }
        stripFlip_ ^= 1;
        rackTab_[static_cast<std::size_t>(stripFlip_)].format("RACK %d", activeRack + 1);
        auto& sp = rackStripSpecs_[static_cast<std::size_t>(stripFlip_)];
        sp = {rackTab_[static_cast<std::size_t>(stripFlip_)].view(),
              {"rack.volume", "rack.pan", "rack.sendA", "rack.sendB", "project.sendVolume", "project.sendBVolume"},
              1u << 4};
        host_->bindStrip(&sp);
    }

    MeterModel busMeter(const UiContext& ctx, int bus0) const noexcept
    {
        bus0 = std::clamp(bus0, 0, 2);
        MeterModel m;
        m.caption = kBusFooters[static_cast<std::size_t>(bus0)];
        m.markerOver = true;
        m.topDb = ChannelStrip::kMeterTopDb;
        if (host_ == nullptr)
            return m;
        const auto& f = host_->feeds();
        const auto busId = bus0 == 0   ? params::MeterBusId::Send
                           : bus0 == 1 ? params::MeterBusId::SendB
                                       : params::MeterBusId::Master;
        const auto& lvl = f.bus(busId);
        const float holdDb = f.busPeakHoldDb(busId);
        for (int ch = 0; ch < 2; ++ch)
        {
            m.db[ch] = lvl.db[ch];
            m.peakDb[ch] = std::max(lvl.peakDb[ch], holdDb);
            m.clip[ch] = ctx.nowMs - lvl.clipAtMs[ch] < EngineFeeds::kClipLatchMs;
        }
        const std::string_view key = bus0 == 0   ? std::string_view("project.sendVolume")
                                     : bus0 == 1 ? std::string_view("project.sendBVolume")
                                                 : std::string_view("project.masterVolume");
        m.faderDb = volumeDb(trackParam(*host_, key, 1, 100));
        return m;
    }

    bool currentSendPreFader(int sendIdx) const noexcept
    {
        if (host_ == nullptr)
            return false;
        const auto* mv = host_->viewAs<MixerView>("mixer");
        if (isRackLayer())
        {
            const int r0 = host_->state().activeScene() & (base::kRacks - 1);
            const std::string_view key =
                sendIdx == 0 ? std::string_view("rack.sendAPreFader") : std::string_view("rack.sendBPreFader");
            if (host_->values().spec(key) != nullptr)
                return host_->values().get(key, UiState::packTrackScope(r0, 0)) >= 0.5f;
            if (mv != nullptr)
                return sendIdx == 0 ? mv->rackSendAPre[static_cast<std::size_t>(r0)]
                                    : mv->rackSendBPre[static_cast<std::size_t>(r0)];
            return false;
        }
        const int t1 = std::clamp(host_->state().selectedTrack, 1, kTracks);
        const std::string_view key =
            sendIdx == 0 ? std::string_view("send.preFader") : std::string_view("send.preFaderB");
        if (host_->values().spec(key) != nullptr)
            return trackFlag(*host_, key, t1);
        if (mv != nullptr)
            return sendIdx == 0 ? mv->trackSendAPre[static_cast<std::size_t>(t1 - 1)]
                                : mv->trackSendBPre[static_cast<std::size_t>(t1 - 1)];
        return false;
    }

    void toggleCurrentSendPreFader(int sendIdx)
    {
        if (host_ == nullptr)
            return;
        const bool cur = currentSendPreFader(sendIdx);
        if (isRackLayer())
        {
            const int r0 = host_->state().activeScene() & (base::kRacks - 1);
            const auto cmdId = sendIdx == 0 ? cmd::kRackToggleSendAPreFader : cmd::kRackToggleSendBPreFader;
            if (! host_->command({cmdId, r0}))
            {
                const std::string_view key =
                    sendIdx == 0 ? std::string_view("rack.sendAPreFader") : std::string_view("rack.sendBPreFader");
                if (host_->values().spec(key) != nullptr)
                    host_->values().set(key, UiState::packTrackScope(r0, 0), cur ? 0.0f : 1.0f);
            }
            return;
        }
        const int t1 = std::clamp(host_->state().selectedTrack, 1, kTracks);
        const std::string_view key =
            sendIdx == 0 ? std::string_view("send.preFader") : std::string_view("send.preFaderB");
        setTrackParam(*host_, key, t1, cur ? 0.0f : 1.0f);
    }

    void drawHeaderControls(DrawList& dl, const UiContext& ctx) const
    {
        const bool sendAPre = currentSendPreFader(0);
        const bool sendBPre = currentSendPreFader(1);
        drawnSendAPre_ = sendAPre;
        drawnSendBPre_ = sendBPre;

        Button::draw(dl, ctx, kSendAPreBtn,
                     {sendAPre ? "SND A: PRE" : "SND A: POST", sendAPre ? ButtonStyle::Primary : ButtonStyle::Plain});
        Button::draw(dl, ctx, kSendBPreBtn,
                     {sendBPre ? "SND B: PRE" : "SND B: POST", sendBPre ? ButtonStyle::Primary : ButtonStyle::Plain});

        const int mode = fxMode();
        fxModeLabel_.format("FX MODE: %.*s", static_cast<int>(kFxModes[mode].size()), kFxModes[mode].data());
        Button::draw(dl, ctx, kFxModeBtn, {fxModeLabel_.view()});

        const bool afsOn = afsValue(host_, "afs.active") >= 0.5f;
        const auto owner = formatAfsOwner(host_, analogOwnerBuf_, sizeof analogOwnerBuf_);
        afsLabel_.format("AFS: %.*s", static_cast<int>(owner.size()), owner.data());
        Button::draw(dl, ctx, kAfsBtn, {afsLabel_.view(), afsOn ? ButtonStyle::Primary : ButtonStyle::Plain});

        const auto* mv = host_ != nullptr ? host_->viewAs<MixerView>("mixer") : nullptr;
        const int busDevs = mv != nullptr ? (mv->sendADevices + mv->sendBDevices + mv->masterDevices) : 0;
        if (busDevs > 0)
            busFxLabel_.format("BUS FX (%d)", busDevs);
        else
            busFxLabel_.set("BUS FX");
        Button::draw(dl, ctx, kBusFxBtn, {busFxLabel_.view(), busDevs > 0 ? ButtonStyle::Primary : ButtonStyle::Plain});
        Button::draw(dl, ctx, kOutputsBtn, {"OUTPUTS"});
    }

    void build(DrawList& dl, const UiContext& ctx) const override
    {
        syncStripBinding();
        if (host_ != nullptr)
        {
            drawnActiveRack_ = host_->state().activeScene();
            drawnSelectedTrack_ = host_->state().selectedTrack;
            drawnMixerLayer_ = host_->state().mixerLayer;
        }
        FolderTabs::draw(dl, ctx, tabsModel());
        drawHeaderControls(dl, ctx);

        anySolo_ = false;
        if (isRackLayer())
        {
            if (host_ != nullptr)
                for (int r = 0; r < base::kRackBuses; ++r)
                    anySolo_ |= host_->state().racks[static_cast<std::size_t>(r)].solo;
            for (int r1 = 1; r1 <= base::kRackBuses; ++r1)
            {
                const RectF sr = ChannelStrip::d2Rect(r1, kStripTop, kStripH);
                ChannelStrip::drawInRect(dl, ctx, sr, rackStrip(r1));
            }
        }
        else
        {
            if (host_ != nullptr)
            {
                const bool hasSoloParam = host_->values().spec("track.solo") != nullptr;
                for (int t = 1; t <= kTracks; ++t)
                    anySolo_ |= hasSoloParam ? trackFlag(*host_, "track.solo", t)
                                             : host_->state().tracks[static_cast<std::size_t>(t - 1)].soloed;
            }
            for (int t = 1; t <= kTracks; ++t)
            {
                const RectF sr = ChannelStrip::d2Rect(t, kStripTop, kStripH);
                ChannelStrip::drawInRect(dl, ctx, sr, strip(t));
            }
        }

        // Rigid 2 lpx vertical separator between 16 channels and 3 widened global bus return strips.
        dl.fill({kDividerLineX, kStripTop, 2.0f, kStripH}, ctx.palette.borderStrong);

        for (int b = 0; b < 3; ++b)
        {
            const RectF br = ChannelStrip::d2BusRect(b, kStripTop, kStripH);
            Meter::drawBusStrip(dl, ctx, br, kBusFooters[static_cast<std::size_t>(b)], busMeter(ctx, b),
                                selectedBus_ == b);
        }
    }

    bool dirty(double nowMs) const override
    {
        if (host_ == nullptr)
            return false;
        // Selector-knob focus/selection must redraw immediately even when meters are silent,
        // otherwise turning across racks/scenes leaves stale tracks on screen.
        const int activeRack = host_->state().activeScene();
        const int selTrack = host_->state().selectedTrack;
        const int layer = host_->state().mixerLayer;
        if (activeRack != drawnActiveRack_ || selTrack != drawnSelectedTrack_ || layer != drawnMixerLayer_ ||
            currentSendPreFader(0) != drawnSendAPre_ || currentSendPreFader(1) != drawnSendBPre_)
            return true;
        const auto& f = host_->feeds();
        const auto busDirty = [nowMs](const EngineFeeds::Level& lv, float holdDb) noexcept
        {
            return lv.db[0] > -120.0f || lv.db[1] > -120.0f || lv.peakDb[0] > -120.0f || lv.peakDb[1] > -120.0f ||
                   holdDb > -120.0f || (nowMs - lv.clipAtMs[0] < EngineFeeds::kClipLatchMs + 20.0) ||
                   (nowMs - lv.clipAtMs[1] < EngineFeeds::kClipLatchMs + 20.0);
        };
        if (busDirty(f.master(), f.masterPeakHoldDb()) || busDirty(f.send(), f.sendPeakHoldDb()) ||
            busDirty(f.sendB(), f.sendBPeakHoldDb()))
            return true;
        const bool live = f.live();
        if (isRackLayer())
        {
            for (int r = 0; r < base::kRackBuses; ++r)
            {
                const auto& rack = host_->state().racks[static_cast<std::size_t>(r)];
                if (rack.mute)
                    continue;
                if (live)
                {
                    const auto& lv = f.rack(r + 1);
                    if (lv.db[0] > -120.0f || lv.db[1] > -120.0f || lv.peakDb[0] > -120.0f || lv.peakDb[1] > -120.0f ||
                        std::fabs(f.rackGrDb(r + 1)) > 0.05f)
                        return true;
                }
                else if (rack.levelDb > -120.0f || std::fabs(rack.grDb) > 0.05f)
                    return true;
            }
            return false;
        }
        const bool hasMuteParam = host_->values().spec("track.mute") != nullptr;
        for (int t = 1; t <= kTracks; ++t)
        {
            const auto& s = host_->state().tracks[static_cast<std::size_t>(t - 1)];
            if (hasMuteParam ? trackFlag(*host_, "track.mute", t) : s.muted)
                continue;
            const auto& lv = f.track(t);
            if (lv.db[0] > -120.0f || lv.db[1] > -120.0f || lv.peakDb[0] > -120.0f || lv.peakDb[1] > -120.0f)
                return true;
        }
        return false;
    }

    bool handle(const hal::ControlEvent& e, UiContext&) override
    {
        if (host_ == nullptr)
            return false;
        if (e.control == hal::Control::Selector && e.kind == Kind::Turn)
        {
            selectedBus_ = -1;
            if (isRackLayer())
            {
                const int cur = host_->state().activeScene();
                const int next = std::clamp(cur + e.value, 0, base::kRackBuses - 1);
                // Optimistic focus for immediate TRACKS refresh; FrameArea sets the same value
                // idempotently and pushes FocusedRack, queuing only when stopped.
                host_->state().previewRack = -1;
                host_->command({cmd::kSceneFocus, next});
                syncStripBinding();
                return true;
            }
            const int t = std::clamp(host_->state().selectedTrack + e.value, 1, kTracks);
            host_->selectTrack(t);
            return true;
        }
        if (e.control == hal::Control::SelectorPush && e.kind == Kind::Press)
        {
            if (isRackLayer())
            {
                const int rack = host_->state().activeScene();
                host_->state().previewRack = -1;
                host_->command({cmd::kSceneFocus, rack});
                setLayer(1);
            }
            else
            {
                selectedBus_ = -1;
                const auto& st = host_->state();
                host_->open(st.shift && trackMode(*host_, st.selectedTrack) == 0 ? "track.browse" : "track.menu");
            }
            return true;
        }
        if (touch::isTouch(e))
            return touchAt(e);
        return false;
    }

private:
    int fxMode() const noexcept
    {
        if (host_ == nullptr || host_->values().spec("routing.fxMode") == nullptr)
            return 0;
        return std::clamp(
            static_cast<int>(std::lround(host_->values().get("routing.fxMode", host_->state().trackScope()))), 0, 2);
    }

    void setLayer(int newLayer)
    {
        const int clamped = newLayer == 0 ? 0 : 1;
        if (host_->state().mixerLayer != clamped)
        {
            host_->state().mixerLayer = clamped;
            host_->command({cmd::kMixerToggleLayer, clamped});
            syncStripBinding();
        }
    }

    void openFxModePopup()
    {
        ListRequest req;
        req.title = "FX MODE";
        for (int i = 0; i < 3; ++i)
            req.items.push_back({kFxModes[i], {}, {}, i});
        req.current = fxMode();
        req.onChoose = [this, alive = std::weak_ptr<bool>(alive_)](int, const ListItem& it)
        {
            if (alive.expired())
                return;
            if (host_ != nullptr && host_->values().spec("routing.fxMode") != nullptr)
                host_->values().set("routing.fxMode", host_->state().trackScope(), static_cast<float>(it.value));
        };
        host_->showList(std::move(req));
    }

    bool touchAt(const hal::ControlEvent& e)
    {
        const float x = touch::x(e), y = touch::y(e);
        if (e.value == touch::kUp)
        {
            pressedTab_ = -1;
            if (dragTrack_ > 0 || dragBus_ > 0 || faderPickup_.active())
            {
                faderPickup_.end();
                host_->clearTouchOverlay();
            }
            dragTrack_ = 0;
            dragBus_ = 0;
            return true;
        }
        if (e.value == touch::kDrag)
        {
            if (dragBus_ <= 0 && dragTrack_ <= 0)
                return false;
            const auto res = faderPickup_.move(y, host_->state().shift);
            if (res.valueChanged)
            {
                const int vol = normToVol(res.value01, dragMeterRect_.y, dragMeterRect_.bottom());
                if (dragBus_ > 0)
                    applyBusVol(dragBus_, vol);
                else
                    applyChannelVol(dragTrack_, vol);
                publishOverlay(x, y, vol, res);
            }
            else if (res.phase == touch::GesturePhase::Catching)
                publishOverlay(x, y, dragBus_ > 0 ? currentBusVol(dragBus_) : currentChannelVol(dragTrack_), res);
            return true;
        }
        if (e.value != touch::kDown)
            return false;

        // 1. FolderTabs ([ RACKS | TRACKS ]).
        const int hitTab = FolderTabs::hitTest(tabsModel(), x, y);
        if (hitTab >= 0)
        {
            pressedTab_ = hitTab;
            setLayer(hitTab);
            return true;
        }

        // 2. Right-slot rigid header actions.
        if (contains(hitArea(kSendAPreBtn), x, y))
            return toggleCurrentSendPreFader(0), true;
        if (contains(hitArea(kSendBPreBtn), x, y))
            return toggleCurrentSendPreFader(1), true;
        if (contains(hitArea(kFxModeBtn), x, y))
            return openFxModePopup(), true;
        if (contains(hitArea(kAfsBtn), x, y))
            return openAnalogFilterPopup(host_), true;
        if (contains(hitArea(kBusFxBtn), x, y))
            return host_->state().deviceMatrixTab = 2, host_->open("device.matrix"), true;
        if (contains(hitArea(kOutputsBtn), x, y))
            return host_->open("mixer.output"), true;

        // 3. Widened global bus return strips (SND A, SND B, MST) — zero-jump TouchPickup1D over VU.
        for (int b = 0; b < 3; ++b)
        {
            const RectF br = ChannelStrip::d2BusRect(b, kStripTop, kStripH);
            if (! contains({br.x - 2.0f, br.y, ChannelStrip::kD2BusPitch, br.h}, x, y))
                continue;
            selectedBus_ = b;
            const RectF mr = Meter::busStripMeterRect(br);
            if (y >= mr.y && y <= mr.bottom())
                beginFader(0, b + 1, mr, x, y);
            return true;
        }

        // 4. 16 channel strips (Racks or Tracks) — zero-jump TouchPickup1D over VU (zero double-tap reset).
        for (int ch = 1; ch <= kTracks; ++ch)
        {
            const RectF sr = ChannelStrip::d2Rect(ch, kStripTop, kStripH);
            if (! contains({sr.x - 2.0f, sr.y, ChannelStrip::kD2Pitch, sr.h}, x, y))
                continue;
            selectedBus_ = -1;
            if (isRackLayer())
            {
                const int r0 = ch - 1;
                host_->state().previewRack = -1;
                host_->command({cmd::kSceneFocus, r0});
                syncStripBinding();
            }
            else
            {
                host_->selectTrack(ch);
            }
            const RectF mr = ChannelStrip::d2MeterRect(sr);
            if (y >= mr.y && y <= mr.bottom())
                beginFader(ch, 0, mr, x, y);
            return true;
        }
        return false;
    }

    static std::string_view busKey(int busId1Based) noexcept
    {
        return busId1Based == 1   ? std::string_view("project.sendVolume")
               : busId1Based == 2 ? std::string_view("project.sendBVolume")
                                  : std::string_view("project.masterVolume");
    }

    int currentChannelVol(int ch1Based) const noexcept
    {
        if (host_ == nullptr || ch1Based < 1 || ch1Based > kTracks)
            return 100;
        if (isRackLayer())
            return std::clamp(
                host_->state().racks[static_cast<std::size_t>((ch1Based - 1) & (base::kRackBuses - 1))].volume, 0, 127);
        return std::clamp(static_cast<int>(std::lround(trackParam(*host_, "track.volume", ch1Based, 100.0f))), 0, 127);
    }

    int currentBusVol(int busId1Based) const noexcept
    {
        if (host_ == nullptr || busId1Based < 1 || busId1Based > 3)
            return 100;
        return std::clamp(static_cast<int>(std::lround(trackParam(*host_, busKey(busId1Based), 1, 100.0f))), 0, 127);
    }

    void applyChannelVol(int ch1Based, int vol)
    {
        if (host_ == nullptr || ch1Based < 1 || ch1Based > kTracks)
            return;
        const int clamped = std::clamp(vol, 0, 127);
        if (isRackLayer())
        {
            const int r0 = (ch1Based - 1) & (base::kRackBuses - 1);
            host_->state().racks[static_cast<std::size_t>(r0)].volume = clamped;
            host_->command({cmd::kRackSetVolume, r0, clamped});
            return;
        }
        setTrackParam(*host_, "track.volume", ch1Based, static_cast<float>(clamped));
    }

    void applyBusVol(int busId1Based, int vol)
    {
        if (host_ != nullptr && busId1Based >= 1 && busId1Based <= 3)
            setTrackParam(*host_, busKey(busId1Based), 1, static_cast<float>(std::clamp(vol, 0, 127)));
    }

    void beginFader(int ch1Based, int busId1Based, RectF mr, float x, float y)
    {
        dragTrack_ = ch1Based;
        dragBus_ = busId1Based;
        const float top = mr.y + 4.0f, bot = mr.bottom() - 4.0f;
        dragMeterRect_ = {mr.x, top, mr.w, std::max(1.0f, bot - top)};
        const int cur = busId1Based > 0 ? currentBusVol(busId1Based) : currentChannelVol(ch1Based);
        const auto res = faderPickup_.begin(y, volToNorm(cur, top, bot), top, bot, true, host_->touchPickupMode(),
                                            host_->state().shift);
        if (res.valueChanged)
        {
            const int nv = normToVol(res.value01, top, bot);
            if (busId1Based > 0)
                applyBusVol(busId1Based, nv);
            else
                applyChannelVol(ch1Based, nv);
            publishOverlay(x, y, nv, res);
        }
    }

    void publishOverlay(float x, float y, int vol, const touch::PickupResult& res)
    {
        touch::TouchOverlayState ov{};
        ov.active = true;
        ov.fingerX = x;
        ov.fingerY = y;
        ov.phase = res.phase;
        ov.ghostValue01 = faderPickup_.startValue01();
        ov.catchDir = faderPickup_.catchDirection();
        ov.targetRect = dragMeterRect_;
        char lbl[24]{}, val[24]{};
        if (dragBus_ > 0)
        {
            const auto bf = kBusFooters[static_cast<std::size_t>(dragBus_ - 1)];
            std::snprintf(lbl, sizeof lbl, "%.*s", static_cast<int>(bf.size()), bf.data());
        }
        else
            std::snprintf(lbl, sizeof lbl, isRackLayer() ? "RACK %d" : "TRK %d", dragTrack_);
        const float db = volumeDb(static_cast<float>(std::clamp(vol, 0, 127)));
        if (vol <= 0 || db <= -119.0f)
            std::snprintf(val, sizeof val, "-INF dB");
        else
            std::snprintf(val, sizeof val, "%+.1f dB", static_cast<double>(db));
        ov.setText(lbl, val);
        host_->setTouchOverlay(ov);
    }

    ScreenHost* host_;
    std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
    touch::TouchPickup1D faderPickup_{};
    RectF dragMeterRect_{};
    int dragTrack_ = 0;
    int dragBus_ = 0;
    int selectedBus_ = -1;
    int pressedTab_ = -1;
    mutable bool anySolo_ = false;
    mutable bool boundValid_ = false;
    mutable bool boundRackLayer_ = true;
    mutable int boundRack_ = -1;
    mutable int drawnActiveRack_ = -999;
    mutable int drawnSelectedTrack_ = -1;
    mutable int drawnMixerLayer_ = -1;
    mutable bool drawnSendAPre_ = false;
    mutable bool drawnSendBPre_ = false;
    mutable int stripFlip_ = 0;
    mutable std::array<FixedText<24>, 2> rackTab_{};
    mutable std::array<StripSpec, 2> rackStripSpecs_{};
    mutable char analogOwnerBuf_[24]{};
    mutable FixedText<28> fxModeLabel_{};
    mutable FixedText<28> afsLabel_{};
    mutable FixedText<20> busFxLabel_{};
};

std::unique_ptr<Widget> makeMixer(const ScreenSpec&, const BodyArgs& a)
{
    return std::make_unique<MixerBody>(a);
}
} // namespace

void registerMixer(ScreenRegistry& screens, BodyRegistry& bodies)
{
    bodies.add("ChannelStrip", &makeMixer);
    screens.add(ScreenSpec{.id = "mixer",
                           .title = "MIXER",
                           .parent = "home",
                           .body = BodyTemplate::Full,
                           .contextBar = ContextBarKind::Menu,
                           .rail = {},
                           .bodyComponent = "ChannelStrip",
                           .strip = kTrackMixerStrip});
}
} // namespace gui::screens
