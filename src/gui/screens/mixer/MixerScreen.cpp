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

// The FX SETTING card over rail slots 2–3 (their rects follow the rail's item height) and its MODE / TYPE zones.
constexpr float kRailW = L::railNarrowW;
constexpr RectF kFxCard {16, L::railItem(1).y, kRailW, L::railItem(2).y + L::railItemH - L::railItem(1).y};
constexpr RectF kFxMode {16, kFxCard.y + 26, kRailW, 72}, kFxType {16, kFxCard.y + 102, kRailW, kFxCard.h - 102};
constexpr std::string_view kFxModes[] = {"BOTH", "SEND", "MASTER"};
constexpr std::string_view kAnalogValues[] = {"MASTER",   "TRACK 1",  "TRACK 2",  "TRACK 3",  "TRACK 4",  "TRACK 5",
                                              "TRACK 6",  "TRACK 7",  "TRACK 8",  "TRACK 9",  "TRACK 10", "TRACK 11",
                                              "TRACK 12", "TRACK 13", "TRACK 14", "TRACK 15", "TRACK 16"};
constexpr std::string_view kAnalogOff[] = {
    "MASTER \xC2\xB7 OFF",   "TRACK 1 \xC2\xB7 OFF",  "TRACK 2 \xC2\xB7 OFF",  "TRACK 3 \xC2\xB7 OFF",
    "TRACK 4 \xC2\xB7 OFF",  "TRACK 5 \xC2\xB7 OFF",  "TRACK 6 \xC2\xB7 OFF",  "TRACK 7 \xC2\xB7 OFF",
    "TRACK 8 \xC2\xB7 OFF",  "TRACK 9 \xC2\xB7 OFF",  "TRACK 10 \xC2\xB7 OFF", "TRACK 11 \xC2\xB7 OFF",
    "TRACK 12 \xC2\xB7 OFF", "TRACK 13 \xC2\xB7 OFF", "TRACK 14 \xC2\xB7 OFF", "TRACK 15 \xC2\xB7 OFF",
    "TRACK 16 \xC2\xB7 OFF"};
enum Zone : int
{
    AnalogFilter = 0,
    FxMode,
    FxType,
    OutputSetting,
    Strips
};
constexpr int kRailAnalog = 0, kRailMode = 1, kRailType = 2, kRailOutput = 3;
constexpr int kBusSend = 0, kBusMaster = 1; // the "mixer.busPage" command's slot

class MixerBody final : public Widget, public RailOwner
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
        char buf[24];
        auto out = trackLabel(h, "track.output", t, buf, sizeof buf); // the short form (`3-4`) on the strip
        if (out.substr(0, 3) == "OUT")
            out.remove_prefix(3);
        outText_[static_cast<std::size_t>((t - 1) & (kTracks - 1))].set(out);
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

    void build(DrawList& dl, const UiContext& ctx) const override
    {
        anySolo_ = false;
        if (host_ != nullptr)
            for (int t = 1; t <= kTracks; ++t)
                anySolo_ |= trackFlag(*host_, "track.solo", t) ||
                            host_->state().tracks[static_cast<std::size_t>(t - 1)].soloed;
        for (int t = 1; t <= kTracks; ++t)
            ChannelStrip::draw(dl, ctx, strip(t));
        Meter::drawBusPair(dl, ctx, "SEND", bus(ctx, "send", "project.sendVolume"), "MASTER",
                           bus(ctx, "master", "project.masterVolume"));
    }

    bool dirty(double) const override
    {
        if (host_ == nullptr)
            return false;
        const auto& f = host_->feeds();
        if (f.master().db[0] > -120.0f || f.send().db[0] > -120.0f)
            return true;
        for (int t = 1; t <= kTracks; ++t)
            if (f.track(t).db[0] > -120.0f || f.track(t).db[1] > -120.0f)
                return true;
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
        const bool active = afsValue(host_, "afs.active") >= 0.5f;
        st.value = active ? kAnalogValues[k] : kAnalogOff[k];
        st.on = active;
    }
    bool railRect(int index, const RailItemSpec&, RectF& r) const override
    {
        if (index == kRailMode)
            r = kFxMode;
        else if (index == kRailType)
            r = kFxType;
        else
            return false;
        return true;
    }
    bool railDraw(int index, const RailItemSpec&, const RailItemState& st, DrawList& dl,
                  const UiContext& ctx) const override
    {
        if (index == kRailAnalog)
        {
            drawAnalog(dl, ctx, st);
            return true;
        }
        if (index != kRailMode && index != kRailType)
            return false;
        if (index == kRailMode)
            drawFxCard(dl, ctx);
        if (st.focused)
            draw::focusRing(dl, ctx.palette, index == kRailMode ? kFxMode : kFxType, tk::radiusM);
        return true;
    }
    bool railFocusEnter(int detents) override
    {
        if (host_ == nullptr)
            return false;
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
        const auto name = v == nullptr ? std::string_view {} : (bus == kBusSend ? v->sendFx : v->masterFx);
        return name.empty() ? std::string_view("NONE") : name;
    }
    // The bus a TYPE row stands for: SEND / MASTER in mode BOTH (top / bottom row), the running one otherwise.
    int busRowAt(float y) const noexcept
    {
        const int mode = fxMode();
        if (mode == 1)
            return kBusSend;
        if (mode == 2)
            return kBusMaster;
        return y < kFxCard.y + 130 + 42 ? kBusSend : kBusMaster;
    }
    void openBusPage(int bus)
    {
        const int mode = fxMode(); // a parity mode shows its running bus (the page's segment switches both)
        host_->command({"mixer.busPage", mode == 1 ? kBusSend : mode == 2 ? kBusMaster : bus});
        host_->open("mixer.busFx");
    }

    // ANALOG FILTER SETTING on the narrow rail: the OptionSelector look with a short caption, the insert track as the
    // value and `OFF` in place of the chevron while the filter is inactive (`MASTER · OFF` does not fit 144 lpx).
    void drawAnalog(DrawList& dl, const UiContext& ctx, const RailItemState& st) const
    {
        const auto& p = ctx.palette;
        const auto r = L::railItem(kRailAnalog, false, kRailW);
        dl.fill(r, st.pressed ? p.surface3 : p.surface2, tk::radiusM);
        dl.text(r.x + 16, r.y + 18, Align::Left, TextStyleId::Caption, p.text2, "ANALOG FILTER");
        const RectF box {r.x + 12, r.y + r.h - 48, r.w - 24, 36};
        dl.fill(box, p.surface1, tk::radiusS);
        const auto value = kAnalogValues[insertTrack()];
        const float offW = ctx.measure ? ctx.measure(TextStyleId::Caption, "OFF") : 24;
        const float valueW = r.w - 24 - 12 - (st.on ? 32 : offW + 14); // up to the chevron or OFF
        dl.text(r.x + 24, box.y + 18, Align::Left,
                fitStyle(ctx.measure, {TextStyleId::BodyStrong, TextStyleId::Caption}, value, valueW),
                st.on ? p.text1 : p.text2, value);
        if (st.on)
            glyph::draw(dl, glyph::Kind::ChevronDown, r.x + r.w - 38, box.y + 8, 20, p.text3);
        else
            dl.text(r.x + r.w - 22, box.y + 18, Align::Right, TextStyleId::Caption, p.text3, "OFF");
        if (st.focused)
            draw::focusRing(dl, p, r, tk::radiusM);
    }

    void drawFxCard(DrawList& dl, const UiContext& ctx) const
    {
        const auto& p = ctx.palette;
        // FX SETTING RailCard (mixer.md "RailCard"): MODE zone + TYPE zone with one row per running bus slot. On the
        // narrow rail a TYPE row is two lines: the bus caption over its effect's name (shrunk to fit when long).
        const auto c = kFxCard;
        dl.fill(c, p.surface2, tk::radiusM);
        dl.text(c.x + 16, c.y + 18, Align::Left, TextStyleId::Caption, p.text2, "FX SETTING");
        dl.text(c.x + 16, c.y + 46, Align::Left, TextStyleId::Caption, p.text2, "MODE");
        dl.fill({c.x + 12, c.y + 56, c.w - 24, 36}, p.surface1, tk::radiusS);
        const int mode = fxMode();
        dl.text(c.x + 24, c.y + 74, Align::Left, TextStyleId::BodyStrong, p.text1, kFxModes[mode]);
        glyph::draw(dl, glyph::Kind::ChevronDown, c.x + c.w - 36, c.y + 66, tk::sizeIconS, p.text3);
        draw::hline(dl, c.x + 12, c.x + c.w - 12, c.y + 102, p.border);
        dl.text(c.x + 16, c.y + 116, Align::Left, TextStyleId::Caption, p.text2, "TYPE");
        dl.text(c.x + c.w - 20, c.y + 116, Align::Centre, TextStyleId::Title, p.text3, "\xE2\x80\xBA");
        const struct
        {
            std::string_view slot, fx;
        } rows[] = {{"SEND", busEffectName(kBusSend)}, {"MASTER", busEffectName(kBusMaster)}};
        const float nameW = c.w - 24 - 16;
        int row = 0;
        for (int i = 0; i < 2; ++i)
        {
            if ((mode == 1 && i == 1) || (mode == 2 && i == 0))
                continue;
            const float yy = c.y + 130 + 42.0f * static_cast<float>(row++);
            dl.fill({c.x + 12, yy, c.w - 24, 36}, p.surface1, tk::radiusS);
            dl.text(c.x + 20, yy + 9, Align::Left, TextStyleId::Caption, p.text3, rows[i].slot);
            auto style = TextStyleId::BodyStrong;
            if (ctx.measure && ctx.measure(style, rows[i].fx) > nameW)
                style = TextStyleId::Caption;
            dl.text(c.x + 20, yy + 25, Align::Left, style, rows[i].fx == "NONE" ? p.text2 : p.text1, rows[i].fx);
        }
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
            host_->values().set(kRows[row], 0, numeric ? value : p->column.minValue + static_cast<float>(option));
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
            return true;
        }
        if (e.value == touch::kDrag && dragTrack_ > 0)
        {
            setFaderFromY(dragTrack_, y);
            return true;
        }
        if (e.value != touch::kDown)
            return false;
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
        setTrackParam(*host_, "track.volume", t, static_cast<float>(volumeIndexAtY(y)));
    }

    ScreenHost* host_;
    int dragTrack_ = 0;
    mutable bool anySolo_ = false;
    mutable std::array<FixedText<8>, base::kTracks> outText_ {};
};

std::unique_ptr<Widget> makeMixer(const ScreenSpec&, const BodyArgs& a)
{
    return std::make_unique<MixerBody>(a);
}

constexpr StripSpec kMixerStrip {"TRACK {track}",
                                 {"track.volume", "track.pan", "send.amount", "project.headphoneVolume",
                                  "project.sendVolume", "project.masterVolume"},
                                 1u << 3};
// The rail: the selectors run this screen's popups (railActivate); FX SETTING's MODE and TYPE zones are two items
// drawn as one card.
constexpr RailItemSpec kMixerRail[] = {{RailItemSpec::Kind::Option, "ANALOG FILTER SETTING"},
                                       {RailItemSpec::Kind::Option, "FX MODE"},
                                       {RailItemSpec::Kind::Button, "FX TYPE"},
                                       {RailItemSpec::Kind::Button, "OUTPUT SETTING", "mixer.output"}};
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
