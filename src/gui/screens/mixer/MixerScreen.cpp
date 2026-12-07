// MIXER (07-ui-design/screens/mixer.md; UI-270…274, UID-550…563; v1 ui/screens/mixer/MixerScreen.cpp). Template
// rail+content+meters2, context bar menu (MIXER selected): 16 ChannelStrips at 168 + 62·(n−1), the compact SEND /
// MASTER pair at x 1168 (Meter::drawBusPair: bars only) and the 144-wide rail ANALOG FILTER SETTING (OptionSelector
// look) · FX SETTING (a card over rail slots 2–3: MODE and TYPE zones) · OUTPUT SETTING. The rail is the shell's
// (RailOwner): the FX SETTING card is two rail items with their own rects, drawn by this body as one card; the
// selectors run this screen's popups. The rotary walks the rail, then past its end the strips (railFocusEnter);
// turning back from strip 1 returns to the rail's last item. Strip columns 1–3 (VOLUME, PAN, SEND AMOUNT) follow
// the selected track, 4–6 (HEADPHONES, SEND, MASTER) are global (separator before column 4). MUTE/SOLO toggle per
// strip; a drag on a strip's meter moves its fader (UID-561, UI-209).
// ANALOG FILTER SETTING (UID-556/557): a SettingPopup over the afs.* values (gui/screens/mixer/Afs.h) — INSERT
// TRACK, INSERT ORDER (disabled while INSERT TRACK = MASTER), ACTIVE, PROCESSOR (EXTERNAL, the analog filter: opens
// `mixer.afs`), DRIVE, HP CUTOFF (LP CUTOFF and RESONANCE are the analog board's own pots). FX MODE is
// routing.fxMode; the bus effects' names come from the "mixer" view.
#include "gui/core/Layout.h"
#include "gui/core/Owners.h"
#include "gui/core/Touch.h"
#include "gui/screens/Screens.h"
#include "gui/screens/TrackInfo.h"
#include "gui/screens/mixer/Afs.h"
#include "gui/screens/mixer/GainDb.h"
#include "gui/screens/mixer/MixerView.h"
#include "gui/theme/Draw.h"
#include "gui/theme/Glyphs.h"
#include "gui/widgets/Button.h"
#include "gui/widgets/ChannelStrip.h"
#include "gui/widgets/Meter.h"
#include "gui/widgets/TrackTile.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace gui::screens
{
namespace
{
namespace tk = ::gui::tokens;
namespace L = layout;
using Kind = hal::ControlEvent::Kind;
constexpr int kTracks = base::kTracks;

constexpr float kRailW = L::railNarrowW;
constexpr std::size_t kRailCount = L::railCompactMax;
constexpr std::string_view kFxModes[] = {"BOTH", "SEND", "MASTER"};
constexpr std::string_view kAnalogValues[] = {"MASTER",   "TRACK 1",  "TRACK 2",  "TRACK 3",  "TRACK 4",  "TRACK 5",
                                              "TRACK 6",  "TRACK 7",  "TRACK 8",  "TRACK 9",  "TRACK 10", "TRACK 11",
                                              "TRACK 12", "TRACK 13", "TRACK 14", "TRACK 15", "TRACK 16"};
enum Zone : int
{
    AnalogFilter = 0,
    FxMode,
    FxType,
    OutputSetting,
    Layer,
    Strips
};
constexpr int kRailAnalog = 0, kRailMode = 1, kRailType = 2, kRailOutput = 3, kRailLayer = 4;
constexpr int kBusSend = 0, kBusMaster = 1, kBusSendB = 2; // the "mixer.busPage" command's slot

constexpr float kRetTop = 184.0f, kRetBottom = 536.0f;
constexpr RectF kRetMetersZone {1168.0f, kRetTop, 96.0f, kRetBottom - kRetTop};
constexpr RectF kSendAChip {1168.0f, 544.0f, 44.0f, 44.0f};
constexpr RectF kSendBChip {1220.0f, 544.0f, 44.0f, 44.0f};
constexpr RectF kMasterChip {1168.0f, 592.0f, 96.0f, 40.0f};

static_assert(L::onGrid(kRetMetersZone) && L::onGrid(kSendAChip) && L::onGrid(kSendBChip) && L::onGrid(kMasterChip),
              "Mixer return meters and Device Chain chips must lie on 4 lpx grid");

constexpr StripSpec kTrackMixerStrip {"TRACK {track}",
                                      {"track.volume", "track.pan", "send.amount", "send.amountB",
                                       "project.sendVolume", "project.sendBVolume"},
                                      1u << 4};

int busVolumeIndexAtY(float y) noexcept
{
    int best = 0;
    float bestDist = 1e9f;
    for (int i = 0; i <= 127; ++i)
    {
        const float my = gui::meterY(volumeDb(static_cast<float>(i)), kRetTop, kRetBottom);
        const float d = std::fabs(my - y);
        if (d < bestDist)
        {
            bestDist = d;
            best = i;
        }
    }
    return best;
}

class MixerBody final : public Widget, public RailOwner, public StripOwner
{
public:
    explicit MixerBody(const BodyArgs& a) noexcept : host_(a.host) {}
    RectF bounds() const noexcept override { return {16, L::contentTop, 1248, L::contentH}; }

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
        m.mute = trackFlag(h, "track.mute", t) || s.muted;
        m.solo = trackFlag(h, "track.solo", t) || s.soloed;
        m.otherSolo = anySolo_ && ! m.solo;
        const int mode = trackMode(h, t);
        m.midi = mode == 1 || mode == 3;
        if (s.rackBus >= 0 && s.rackBus < base::kRackBuses)
            outText_[static_cast<std::size_t>((t - 1) & (kTracks - 1))].format("R%02d", s.rackBus + 1);
        else
        {
            char buf[24];
            auto out = trackLabel(h, "track.output", t, buf, sizeof buf); // the short form (`3-4`) on the strip
            if (out.substr(0, 3) == "OUT")
                out.remove_prefix(3);
            outText_[static_cast<std::size_t>((t - 1) & (kTracks - 1))].set(out);
        }
        const auto shown = outText_[static_cast<std::size_t>((t - 1) & (kTracks - 1))].view();
        m.outAssign = shown.empty() ? std::string_view("--") : shown;
        const auto& lv = h.feeds().track(t);
        for (int ch = 0; ch < 2; ++ch)
        {
            m.levelDb[ch] = lv.db[ch];
            m.peakDb[ch] = lv.peakDb[ch];
        }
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
        const int activeRack = h.state().focusedScene >= 0 ? h.state().focusedScene + 1 : h.state().scene;
        m.selected = r1 == activeRack;
        m.faderDb = volumeDb(static_cast<float>(std::clamp(rack.volume, 0, 127)));
        m.pan = static_cast<float>(std::clamp(rack.pan, -64, 63)) / 64.0f;
        m.send01 = static_cast<float>(std::clamp(rack.sendA, 0, 127)) / 127.0f;
        m.mute = rack.mute;
        m.solo = rack.solo;
        m.otherSolo = anySolo_ && ! m.solo;
        outText_[static_cast<std::size_t>(r0)].format("R%02d", r1);
        m.outAssign = outText_[static_cast<std::size_t>(r0)].view();
        const auto& feeds = h.feeds();
        if (feeds.live())
        {
            const auto& lv = feeds.rack(r1);
            for (int ch = 0; ch < 2; ++ch)
            {
                m.levelDb[ch] = rack.mute ? -120.0f : lv.db[ch];
                m.peakDb[ch] = rack.mute ? -120.0f : lv.peakDb[ch];
            }
        }
        else
        {
            for (int ch = 0; ch < 2; ++ch)
            {
                m.levelDb[ch] = rack.mute ? -120.0f : rack.levelDb;
                m.peakDb[ch] = rack.mute ? -120.0f : rack.peakDb;
            }
        }
        return m;
    }

    bool isRackLayer() const noexcept { return host_ == nullptr || host_->state().mixerLayer == 0; }

    void syncStripBinding() const
    {
        if (host_ == nullptr)
            return;
        const bool rack = isRackLayer();
        const int activeRack = rack ? ((host_->state().focusedScene >= 0 ? host_->state().focusedScene
                                                                         : (host_->state().scene - 1)) &
                                       (base::kRackBuses - 1))
                                    : -1;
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

    void drawSendBMicroBar(DrawList& dl, const UiContext& ctx, int strip1Based, float sendB01, std::uint32_t colour,
                           bool dim) const
    {
        const auto sr = ChannelStrip::rect(strip1Based);
        const RectF bar {sr.x + 44.0f, 180.0f, 8.0f, 24.0f};
        dl.fill(bar, ctx.palette.surface3, 2.0f);
        const float clamped = std::clamp(sendB01, 0.0f, 1.0f);
        if (clamped > 0.01f)
        {
            const float h = std::max(2.0f, bar.h * clamped);
            dl.fill({bar.x, bar.bottom() - h, bar.w, h}, dim ? theme::withOpacity(colour, 0.4f) : colour, 2.0f);
        }
        dl.text(bar.x + 4.0f, bar.y + 12.0f, Align::Centre, TextStyleId::Caption,
                dim ? ctx.palette.text3 : ctx.palette.text2, "B");
    }

    MeterModel sendBMeter(const UiContext& ctx) const
    {
        MeterModel m;
        m.caption = "SND B";
        if (host_ != nullptr)
        {
            const auto& l = host_->feeds().sendB();
            for (int ch = 0; ch < 2; ++ch)
            {
                m.db[ch] = l.db[ch];
                m.peakDb[ch] = l.peakDb[ch];
                m.clip[ch] = ctx.nowMs - l.clipAtMs[ch] < EngineFeeds::kClipLatchMs;
            }
            m.faderDb = volumeDb(trackParam(*host_, "project.sendBVolume", 1, 100));
        }
        return m;
    }

    void drawReturnPairAndChips(DrawList& dl, const UiContext& ctx) const
    {
        const auto& p = ctx.palette;
        const auto sendA = bus(ctx, "send", "project.sendVolume");
        const auto sendB = sendBMeter(ctx);
        const auto master = bus(ctx, "master", "project.masterVolume");
        const struct
        {
            std::string_view caption;
            float captionY;
            MeterModel m;
        } cols[] = {{"SEND", 156.0f, sendA}, {"SND B", 172.0f, sendB}, {"MASTER", 156.0f, master}};
        for (int i = 0; i < 3; ++i)
        {
            const float colX = 1168.0f + 32.0f * static_cast<float>(i);
            const float cx = colX + 16.0f;
            dl.text(cx, cols[i].captionY, Align::Centre, TextStyleId::Caption, p.text2, cols[i].caption);
            auto m = cols[i].m;
            m.markerOver = true;
            Meter::drawBars(dl, ctx, colX + 8.0f, kRetTop, kRetBottom, 10.0f, m);
        }

        const auto* mv = host_ != nullptr ? host_->viewAs<MixerView>("mixer") : nullptr;
        const int sendADevs = mv != nullptr ? mv->sendADevices : 0;
        const int sendBDevs = mv != nullptr ? mv->sendBDevices : 0;
        const int masterDevs = mv != nullptr ? mv->masterDevices : 0;
        const auto drawChip = [&](const RectF& r, std::string_view label, int devs) {
            dl.fill(r, devs > 0 ? p.accentWeak : p.surface2, tk::radiusS);
            dl.stroke(r, devs > 0 ? p.accent : p.borderStrong, 1.0f, tk::radiusS);
            dl.text(r.x + r.w / 2.0f, r.y + r.h / 2.0f + 1.0f, Align::Centre, TextStyleId::Caption,
                    devs > 0 ? p.accent : p.text1, label);
        };
        drawChip(kSendAChip, "FX A", sendADevs);
        drawChip(kSendBChip, "FX B", sendBDevs);
        drawChip(kMasterChip, "MST FX", masterDevs);
    }

    void build(DrawList& dl, const UiContext& ctx) const override
    {
        syncStripBinding();
        anySolo_ = false;
        if (isRackLayer())
        {
            if (host_ != nullptr)
                for (int r = 0; r < base::kRackBuses; ++r)
                    anySolo_ |= host_->state().racks[static_cast<std::size_t>(r)].solo;
            for (int r = 1; r <= base::kRackBuses; ++r)
            {
                const auto stripModel = rackStrip(r);
                ChannelStrip::draw(dl, ctx, stripModel);
                if (host_ != nullptr)
                {
                    const auto& rack = host_->state().racks[static_cast<std::size_t>(r - 1)];
                    drawSendBMicroBar(dl, ctx, r, static_cast<float>(std::clamp(rack.sendB, 0, 127)) / 127.0f,
                                      stripModel.colour, rack.mute);
                    const auto sr = ChannelStrip::rect(r);
                    const float grX = sr.x + ChannelStrip::kW - 10.0f;
                    const float grH = ChannelStrip::kMeterBottom - ChannelStrip::kMeterTop;
                    dl.fill({grX, ChannelStrip::kMeterTop, 4.0f, grH}, ctx.palette.surface3, 1.0f);
                    const auto& feeds = host_->feeds();
                    const float rawGr = feeds.live() ? feeds.rackGrDb(r) : rack.grDb;
                    const float grMag = rack.mute ? 0.0f : std::clamp(std::fabs(rawGr), 0.0f, 24.0f);
                    if (grMag > 0.05f)
                        dl.fill({grX, ChannelStrip::kMeterTop, 4.0f, grH * (grMag / 24.0f)}, ctx.palette.warn, 1.0f);
                }
            }
        }
        else
        {
            if (host_ != nullptr)
                for (int t = 1; t <= kTracks; ++t)
                    anySolo_ |= trackFlag(*host_, "track.solo", t) ||
                                host_->state().tracks[static_cast<std::size_t>(t - 1)].soloed;
            for (int t = 1; t <= kTracks; ++t)
            {
                const auto stripModel = strip(t);
                ChannelStrip::draw(dl, ctx, stripModel);
                if (host_ != nullptr && ! stripModel.midi)
                    drawSendBMicroBar(dl, ctx, t, trackParam(*host_, "send.amountB", t) / 127.0f,
                                      stripModel.colour, stripModel.mute);
            }
        }
        drawReturnPairAndChips(dl, ctx);
    }

    bool dirty(double) const override
    {
        if (host_ == nullptr)
            return false;
        const auto& f = host_->feeds();
        if (f.master().db[0] > -120.0f || f.master().db[1] > -120.0f || f.send().db[0] > -120.0f ||
            f.send().db[1] > -120.0f || f.sendB().db[0] > -120.0f || f.sendB().db[1] > -120.0f)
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
                    if (lv.db[0] > -120.0f || lv.db[1] > -120.0f || lv.peakDb[0] > -120.0f ||
                        lv.peakDb[1] > -120.0f || std::fabs(f.rackGrDb(r + 1)) > 0.05f)
                        return true;
                }
                else if (rack.levelDb > -120.0f || std::fabs(rack.grDb) > 0.05f)
                    return true;
            }
            return false;
        }
        for (int t = 1; t <= kTracks; ++t)
        {
            const auto& s = host_->state().tracks[static_cast<std::size_t>(t - 1)];
            if (s.muted || trackFlag(*host_, "track.mute", t))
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
        // The body holds the focus on the strips: the rotary walks them, turning back from strip 1 hands the focus to
        // the rail's last item (the shell, on false).
        if (e.control == hal::Control::Selector && e.kind == Kind::Turn)
        {
            if (isRackLayer())
            {
                const int cur = host_->state().focusedScene >= 0 ? host_->state().focusedScene : (host_->state().scene - 1);
                const int next = cur + e.value;
                if (next < 0)
                    return false;
                const int clamped = std::min(next, base::kRackBuses - 1);
                host_->state().focusedScene = clamped;
                host_->command({"scene.focus", clamped});
                return true;
            }
            const int t = host_->state().selectedTrack + e.value;
            if (t < 1)
                return false;
            host_->selectTrack(std::min(t, kTracks));
            return true;
        }
        if (e.control == hal::Control::SelectorPush && e.kind == Kind::Press)
            return true;
        if (touch::isTouch(e))
            return touchAt(e);
        return false;
    }

    // --- RailOwner ---------------------------------------------------------------------------------------------------
    bool railActivate(int index, const RailItemSpec&, float, float y) override
    {
        if (host_ == nullptr)
            return false;
        if (zoneOf(index) == FxType && y >= 0) // a tap on a TYPE row opens the bus page on that row's slot
        {
            openBusPage(busRowAt(y));
            return true;
        }
        activate(zoneOf(index));
        return true;
    }
    void railState(int index, const RailItemSpec&, RailItemState& st) const override
    {
        if (zoneOf(index) != AnalogFilter)
            return;
        const int k = insertTrack();
        const int kind = std::clamp(static_cast<int>(std::lround(afsValue(host_, "afs.targetKind"))), 0, 2);
        const bool active = afsValue(host_, "afs.active") >= 0.5f;
        if (kind == 0 && k == 0)
            st.value = kAnalogValues[0];
        else
        {
            analogOwnerText_.set(formatAfsOwner(host_, analogOwnerBuf_, sizeof analogOwnerBuf_));
            st.value = analogOwnerText_.view();
        }
        st.on = active;
    }
    bool railRect(int, const RailItemSpec&, RectF&) const override { return false; }
    bool railDraw(int index, const RailItemSpec&, const RailItemState& st, DrawList& dl,
                  const UiContext& ctx) const override
    {
        if (index == kRailAnalog)
        {
            drawAnalog(dl, ctx, st);
            return true;
        }
        if (index == kRailMode)
        {
            drawFxMode(dl, ctx, st);
            return true;
        }
        if (index == kRailType)
        {
            drawFxType(dl, ctx, st);
            return true;
        }
        if (index == kRailLayer)
        {
            drawLayer(dl, ctx, st);
            return true;
        }
        return false;
    }
    bool railFocusEnter(int detents) override
    {
        if (host_ == nullptr)
            return false;
        if (isRackLayer())
        {
            const int r0 = std::clamp(detents - 1, 0, base::kRackBuses - 1);
            host_->state().focusedScene = r0;
            host_->command({"scene.focus", r0});
            return true;
        }
        host_->selectTrack(std::clamp(detents, 1, kTracks)); // past the rail's end: strip 1, then on
        return true;
    }

private:
    int insertTrack() const noexcept
    {
        return std::clamp(static_cast<int>(std::lround(afsValue(host_, "afs.insertTrack"))), 0, kTracks);
    }
    static int zoneOf(int railIndex) noexcept
    {
        switch (railIndex)
        {
        case kRailAnalog:
            return AnalogFilter;
        case kRailMode:
            return FxMode;
        case kRailType:
            return FxType;
        case kRailOutput:
            return OutputSetting;
        case kRailLayer:
            return Layer;
        default:
            return Strips;
        }
    }
    // FX SETTING (FX-008, UI-267): the scene's FX mode (routing.fxMode) and the bus slots' effects (the view).
    int fxMode() const noexcept
    {
        if (host_ == nullptr || host_->values().spec("routing.fxMode") == nullptr)
            return 0;
        return std::clamp(static_cast<int>(std::lround(host_->values().get("routing.fxMode", host_->state().trackScope()))),
                          0, 2);
    }
    std::string_view busEffectName(int bus) const noexcept
    {
        const auto* v = host_ != nullptr ? host_->viewAs<MixerView>("mixer") : nullptr;
        const auto name = v == nullptr           ? std::string_view {}
                          : bus == kBusSend      ? v->sendFx
                          : bus == kBusSendB     ? v->sendBFx
                                                 : v->masterFx;
        return name.empty() ? std::string_view("NONE") : name;
    }
    // The bus a TYPE row stands for: SNA / SNB / MST in mode BOTH, Send A/B in SEND, MST in MASTER.
    int busRowAt(float y) const noexcept
    {
        const int mode = fxMode();
        const auto r = L::railItemOf(kRailType, kRailCount, kRailW);
        if (mode == 1)
            return y < r.y + 44.0f ? kBusSend : kBusSendB;
        if (mode == 2)
            return kBusMaster;
        if (y < r.y + 44.0f)
            return kBusSend;
        if (y < r.y + 64.0f)
            return kBusSendB;
        return kBusMaster;
    }
    void openBusPage(int bus)
    {
        const int mode = fxMode(); // a parity mode shows its running bus (the page's segment switches both)
        const int resolved = (mode == 1 && bus == kBusMaster) ? kBusSend : (mode == 2 ? kBusMaster : bus);
        host_->command({"mixer.busPage", resolved});
        host_->open("mixer.busFx");
    }

    // ANALOG FILTER SETTING on the narrow 5-item compact rail.
    void drawAnalog(DrawList& dl, const UiContext& ctx, const RailItemState& st) const
    {
        const auto& p = ctx.palette;
        const auto r = L::railItemOf(kRailAnalog, kRailCount, kRailW);
        dl.fill(r, st.pressed ? p.surface3 : p.surface2, tk::radiusM);
        dl.text(r.x + 12, r.y + 16, Align::Left, TextStyleId::Caption, p.text2, "ANALOG FILTER");
        const RectF box {r.x + 12, r.y + 36, r.w - 24, 36};
        dl.fill(box, p.surface1, tk::radiusS);
        const int k = insertTrack();
        const int kind = std::clamp(static_cast<int>(std::lround(afsValue(host_, "afs.targetKind"))), 0, 2);
        const auto value = (kind == 0 && k == 0) ? kAnalogValues[0]
                                                 : formatAfsOwner(host_, analogOwnerBuf_, sizeof analogOwnerBuf_);
        const float offW = ctx.measure ? ctx.measure(TextStyleId::Caption, "OFF") : 24;
        const float valueW = r.w - 24 - 12 - (st.on ? 32 : offW + 14);
        dl.text(r.x + 20, box.y + 18, Align::Left,
                fitStyle(ctx.measure, {TextStyleId::BodyStrong, TextStyleId::Caption}, value, valueW),
                st.on ? p.text1 : p.text2, value);
        if (st.on)
            glyph::draw(dl, glyph::Kind::ChevronDown, r.x + r.w - 36, box.y + 8, 20, p.text3);
        else
            dl.text(r.x + r.w - 20, box.y + 18, Align::Right, TextStyleId::Caption, p.text3, "OFF");
        if (st.focused)
            draw::focusRing(dl, p, r, tk::radiusM);
    }

    void drawFxMode(DrawList& dl, const UiContext& ctx, const RailItemState& st) const
    {
        const auto& p = ctx.palette;
        const auto r = L::railItemOf(kRailMode, kRailCount, kRailW);
        dl.fill(r, st.pressed ? p.surface3 : p.surface2, tk::radiusM);
        dl.text(r.x + 12, r.y + 16, Align::Left, TextStyleId::Caption, p.text2, "FX MODE");
        const RectF box {r.x + 12, r.y + 36, r.w - 24, 36};
        dl.fill(box, p.surface1, tk::radiusS);
        const int mode = fxMode();
        dl.text(r.x + 20, box.y + 18, Align::Left, TextStyleId::BodyStrong, p.text1, kFxModes[mode]);
        glyph::draw(dl, glyph::Kind::ChevronDown, r.x + r.w - 36, box.y + 8, tk::sizeIconS, p.text3);
        if (st.focused)
            draw::focusRing(dl, p, r, tk::radiusM);
    }

    void drawFxType(DrawList& dl, const UiContext& ctx, const RailItemState& st) const
    {
        const auto& p = ctx.palette;
        const auto r = L::railItemOf(kRailType, kRailCount, kRailW);
        dl.fill(r, st.pressed ? p.surface3 : p.surface2, tk::radiusM);
        dl.text(r.x + 12, r.y + 12, Align::Left, TextStyleId::Caption, p.text2, "FX TYPE");
        dl.text(r.x + r.w - 16, r.y + 12, Align::Centre, TextStyleId::Title, p.text3, "\xE2\x80\xBA");
        const int mode = fxMode();
        const struct
        {
            std::string_view slot, fx;
            int busId;
        } rows[] = {{"SNA", busEffectName(kBusSend), kBusSend},
                    {"SNB", busEffectName(kBusSendB), kBusSendB},
                    {"MST", busEffectName(kBusMaster), kBusMaster}};
        const float nameW = r.w - 58;
        int row = 0;
        for (int i = 0; i < 3; ++i)
        {
            if ((mode == 1 && rows[i].busId == kBusMaster) || (mode == 2 && rows[i].busId != kBusMaster))
                continue;
            const float yy = r.y + 24.0f + 20.0f * static_cast<float>(row++);
            dl.fill({r.x + 12, yy, r.w - 24, 16}, p.surface1, tk::radiusXs);
            dl.text(r.x + 16, yy + 8, Align::Left, TextStyleId::Caption, p.text3, rows[i].slot);
            char buf[24];
            const auto name = TrackTile::middleTruncate(rows[i].fx, nameW, TextStyleId::Caption, ctx.measure, buf,
                                                        sizeof buf);
            dl.text(r.x + 48, yy + 8, Align::Left, TextStyleId::Caption, rows[i].fx == "NONE" ? p.text2 : p.text1,
                    name);
        }
        if (st.focused)
            draw::focusRing(dl, p, r, tk::radiusM);
    }

    void drawLayer(DrawList& dl, const UiContext& ctx, const RailItemState& st) const
    {
        const auto& p = ctx.palette;
        const auto r = L::railItemOf(kRailLayer, kRailCount, kRailW);
        const bool rack = isRackLayer();
        dl.fill(r, st.pressed ? p.surface3 : p.surface2, tk::radiusM);
        dl.text(r.x + 12, r.y + 16, Align::Left, TextStyleId::Caption, p.text2, "LAYER");
        const RectF box {r.x + 12, r.y + 36, r.w - 24, 36};
        dl.fill(box, rack ? p.accentWeak : p.surface1, tk::radiusS);
        dl.stroke(box, rack ? p.accent : p.borderStrong, 1.0f, tk::radiusS);
        dl.text(box.x + box.w / 2, box.y + 18, Align::Centre, TextStyleId::Label, rack ? p.accent : p.text1,
                rack ? "RACKS" : "TRACKS");
        if (st.focused)
            draw::focusRing(dl, p, r, tk::radiusM);
    }

    // A bus meter's model with its level parameter's fader marker.
    MeterModel bus(const UiContext& ctx, std::string_view binds, std::string_view level) const
    {
        auto m = Meter::bus(binds, host_ != nullptr ? &host_->feeds() : nullptr,
                            host_ != nullptr ? &host_->state() : nullptr, ctx.nowMs);
        m.faderDb = host_ != nullptr ? volumeDb(trackParam(*host_, level, 1, 100)) : 0.0f;
        return m;
    }

    // Focus order (the shell's rail, then the strips): ANALOG FILTER → MODE → TYPE → OUTPUT SETTING → strips 1 … 16.
    void activate(int zone)
    {
        switch (zone)
        {
        case AnalogFilter:
            analogFilterPopup();
            break;
        case FxMode:
        {
            ListRequest req;
            req.title = "FX MODE";
            for (int i = 0; i < 3; ++i)
                req.items.push_back({kFxModes[i], {}, {}, i});
            req.current = fxMode();
            req.onChoose = [this](int, const ListItem& it) // the scene's FX mode (FX-008), undoable
            {
                if (host_->values().spec("routing.fxMode") != nullptr)
                    host_->values().set("routing.fxMode", host_->state().trackScope(), static_cast<float>(it.value));
            };
            host_->showList(std::move(req));
            break;
        }
        case FxType:
            openBusPage(kBusSend);
            break;
        case OutputSetting:
            host_->open("mixer.output");
            break;
        case Layer:
        {
            const int newLayer = host_->state().mixerLayer == 0 ? 1 : 0;
            host_->state().mixerLayer = newLayer;
            host_->command({"mixer.toggleLayer", newLayer});
            syncStripBinding();
            break;
        }
        default:
            break;
        }
    }

    // ANALOG FILTER SETTING (mixer.md "Popups"; UID-556/557): enum rows carry the labels, DRIVE and HP CUTOFF are
    // numeric rows stepped by their columns. Each confirmed row is written through the host's values (project scope);
    // PROCESSOR › EXTERNAL opens the loop's page (`mixer.afs`, AFS-005).
    void analogFilterPopup()
    {
        static constexpr std::string_view kRows[] = {"afs.insertTrack", "afs.insertOrder", "afs.active",
                                                     "afs.processor",   "afs.drive",       "afs.hpCutoff"};
        SettingRequest req;
        req.title = "ANALOG FILTER SETTING";
        const bool master = insertTrack() == 0;
        for (const auto key : kRows)
        {
            const auto* p = afsParam(key);
            SettingRow row;
            row.label = p->column.label;
            const float v = afsValue(host_, key);
            if (! p->labels.empty())
            {
                row.options.assign(p->labels.begin(), p->labels.end());
                row.current = static_cast<int>(std::lround(v - p->column.minValue));
            }
            else
            {
                row.spec = &p->column;
                row.value = v;
            }
            row.disabled = key == std::string_view("afs.insertOrder") && master;
            req.rows.push_back(std::move(row));
        }
        req.onCommit = [this](int row, int option, float value)
        {
            if (row < 0 || row >= static_cast<int>(std::size(kRows)) || host_ == nullptr)
                return;
            const auto* p = afsParam(kRows[row]);
            const bool numeric = p->labels.empty();
            const float nextVal = numeric ? value : p->column.minValue + static_cast<float>(option);
            if (kRows[row] == std::string_view("afs.insertTrack"))
            {
                const int trk = std::clamp(static_cast<int>(std::lround(nextVal)), 0, kTracks);
                const int kind = trk == 0 ? 0 : 2;
                const int rack = trk == 0 ? 0 : host_->state().activeScene();
                confirmMoveAfsOwner(host_, kind, rack, trk);
                return;
            }
            host_->values().set(kRows[row], 0, nextVal);
            if (kRows[row] == std::string_view("afs.processor"))
                host_->open("mixer.afs"); // the loop's page: its ports and latency (AFS-005)
        };
        host_->showSetting(std::move(req));
    }

    bool touchAt(const hal::ControlEvent& e)
    {
        const float x = touch::x(e), y = touch::y(e);
        if (e.value == touch::kUp)
        {
            dragTrack_ = 0;
            dragBus_ = 0;
            return true;
        }
        if (e.value == touch::kDrag && dragBus_ > 0)
        {
            setBusFaderFromY(dragBus_, y);
            return true;
        }
        if (e.value == touch::kDrag && dragTrack_ > 0)
        {
            setFaderFromY(dragTrack_, y);
            return true;
        }
        if (e.value != touch::kDown)
            return false;
        if (contains(kSendAChip, x, y))
        {
            openBusPage(kBusSend);
            return true;
        }
        if (contains(kSendBChip, x, y))
        {
            openBusPage(kBusSendB);
            return true;
        }
        if (contains(kMasterChip, x, y))
        {
            openBusPage(kBusMaster);
            return true;
        }
        if (contains(kRetMetersZone, x, y))
        {
            dragBus_ = x < 1200.0f ? 1 : (x < 1232.0f ? 2 : 3);
            setBusFaderFromY(dragBus_, y);
            return true;
        }
        if (isRackLayer())
        {
            for (int r1 = 1; r1 <= base::kRackBuses; ++r1)
            {
                const auto r = ChannelStrip::rect(r1);
                if (! contains({r.x - 2, r.y, ChannelStrip::kPitch, r.h}, x, y))
                    continue;
                const int r0 = r1 - 1;
                auto& rack = host_->state().racks[static_cast<std::size_t>(r0)];
                if (contains(ChannelStrip::muteRect(r1), x, y))
                {
                    rack.mute = ! rack.mute;
                    host_->command({"rack.toggleMute", r0});
                }
                else if (contains(ChannelStrip::soloRect(r1), x, y))
                {
                    rack.solo = ! rack.solo;
                    host_->command({"rack.toggleSolo", r0});
                }
                else if (contains(ChannelStrip::meterRect(r1), x, y))
                {
                    dragTrack_ = r1;
                    setFaderFromY(r1, y);
                }
                else
                {
                    host_->state().focusedScene = r0;
                    host_->command({"scene.focus", r0});
                }
                return true;
            }
            return false;
        }
        for (int t = 1; t <= kTracks; ++t)
        {
            const auto r = ChannelStrip::rect(t);
            if (! contains({r.x - 2, r.y, ChannelStrip::kPitch, r.h}, x, y))
                continue;
            host_->selectTrack(t);
            if (contains(ChannelStrip::muteRect(t), x, y))
                setTrackParam(*host_, "track.mute", t, trackFlag(*host_, "track.mute", t) ? 0.0f : 1.0f);
            else if (contains(ChannelStrip::soloRect(t), x, y))
                setTrackParam(*host_, "track.solo", t, trackFlag(*host_, "track.solo", t) ? 0.0f : 1.0f);
            else if (contains(ChannelStrip::meterRect(t), x, y))
            {
                dragTrack_ = t; // the fader follows the finger (UID-561)
                setFaderFromY(t, y);
            }
            return true;
        }
        return false;
    }

    void setFaderFromY(int t, float y)
    {
        const int vol = volumeIndexAtY(y);
        if (isRackLayer())
        {
            const int r0 = (t - 1) & (base::kRackBuses - 1);
            host_->state().racks[static_cast<std::size_t>(r0)].volume = vol;
            host_->command({"rack.setVolume", r0, vol});
            return;
        }
        setTrackParam(*host_, "track.volume", t, static_cast<float>(vol));
    }

    void setBusFaderFromY(int busId, float y)
    {
        const int vol = busVolumeIndexAtY(y);
        const std::string_view key = busId == 1   ? std::string_view("project.sendVolume")
                                     : busId == 2 ? std::string_view("project.sendBVolume")
                                                  : std::string_view("project.masterVolume");
        setTrackParam(*host_, key, 1, static_cast<float>(vol));
    }

    ScreenHost* host_;
    int dragTrack_ = 0;
    int dragBus_ = 0;
    mutable bool anySolo_ = false;
    mutable bool boundValid_ = false;
    mutable bool boundRackLayer_ = true;
    mutable int boundRack_ = -1;
    mutable int stripFlip_ = 0;
    mutable std::array<FixedText<24>, 2> rackTab_ {};
    mutable std::array<StripSpec, 2> rackStripSpecs_ {};
    mutable std::array<FixedText<8>, base::kTracks> outText_ {};
    mutable char analogOwnerBuf_[24] {};
    mutable FixedText<24> analogOwnerText_ {};
};

std::unique_ptr<Widget> makeMixer(const ScreenSpec&, const BodyArgs& a)
{
    return std::make_unique<MixerBody>(a);
}

constexpr StripSpec kMixerStrip {"TRACK {track}",
                                 {"track.volume", "track.pan", "send.amount", "send.amountB",
                                  "project.sendVolume", "project.sendBVolume"},
                                 1u << 4};
// The rail: the selectors run this screen's popups (railActivate); FX SETTING's MODE and TYPE zones are two items
// drawn as one card.
constexpr RailItemSpec kMixerRail[] = {{RailItemSpec::Kind::Option, "ANALOG FILTER"},
                                       {RailItemSpec::Kind::Option, "FX MODE"},
                                       {RailItemSpec::Kind::Button, "FX TYPE"},
                                       {RailItemSpec::Kind::Button, "OUTPUT SETTING", "mixer.output"},
                                       {RailItemSpec::Kind::Button, "LAYER: RACKS"}};
} // namespace

void registerMixer(ScreenRegistry& screens, BodyRegistry& bodies)
{
    bodies.add("ChannelStrip", &makeMixer);
    screens.add(ScreenSpec {.id = "mixer",
                            .title = "MIXER",
                            .parent = "home",
                            .body = BodyTemplate::RailContentMeters2,
                            .contextBar = ContextBarKind::Menu,
                            .rail = kMixerRail,
                            .bodyComponent = "ChannelStrip",
                            .strip = kMixerStrip});
}
} // namespace gui::screens
