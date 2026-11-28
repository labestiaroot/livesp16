// MIXER and OUTPUT SETTING (07-ui-design/screens/mixer.md; UI-270…274, UID-550…563). Template rail+content+meters2,
// context bar menu (MIXER selected): 16 ChannelStrips at 168 + 62·(n−1), the compact SEND / MASTER pair at x 1168
// (Meter::drawBusPair: bars only) and the 144-wide rail (hardware feedback: the room goes to the strips)
// ANALOG FILTER SETTING (OptionSelector) · FX SETTING (RailCard over slots 2–3: MODE and TYPE zones) ·
// OUTPUT SETTING. The rail is the shell's (ui/shell/RailOwner.h): the FX SETTING card is two rail items (MODE, TYPE)
// with their own rects, drawn by this body as one card; the selectors run this screen's popups. The rotary walks the
// rail, then past its end the strips (railFocusEnter); turning back from strip 1 returns to the rail's last item.
// Selection = the rotary focus on this screen: strip columns 1–3 (VOLUME, PAN, SEND AMOUNT) follow the selected
// track, 4–6 (HEADPHONES, SEND, MASTER) are global (separator before column 4). MUTE/SOLO toggle per strip; a drag on
// a strip's meter moves its fader (UID-561, UI-209). ANALOG FILTER SETTING and the FX zones show their first rows /
// values; the FX parts are the effect screens'.
// ANALOG FILTER SETTING (UID-556/557): the popup's rows are the afs.* parameters — INSERT TRACK, INSERT ORDER (disabled
// while INSERT TRACK = MASTER), ACTIVE, PROCESSOR (EXTERNAL opens the PROCESSOR page `mixer.afs`), DRIVE, LP CUTOFF,
// RESONANCE, HP CUTOFF; the rail value reads the insert track (` · OFF` while ACTIVE is off). OUTPUT SETTING is
// ui/screens/output/.
#include "core/util/GainLaw.h"
#include "ui/screens/effects/FxCatalogue.h"
#include "ui/screens/effects/FxSlots.h"
#include "ui/screens/home/TrackInfo.h"
#include "ui/shell/Layout.h"
#include "ui/shell/Popup.h"
#include "ui/shell/RailOwner.h"
#include "ui/theme/Draw.h"
#include "ui/widgets/Button.h"
#include "ui/widgets/ChannelStrip.h"
#include "ui/widgets/MagneticDragLock.h"
#include "ui/widgets/Meter.h"
#include "ui/widgets/OptionSelector.h"
#include "ui/widgets/Toggle.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace ui
{
namespace
{
namespace tk = ::theme::tokens;
namespace L = layout;
using Kind = io::ControlEvent::Kind;

// The FX SETTING card over rail slots 2–3 and its MODE / TYPE zones; OUTPUT SETTING's info box (rail slot 2).
constexpr float kRailW = L::railNarrowW;
constexpr RectF kFxCard{16, 270, kRailW, 220}, kFxMode{16, 296, kRailW, 72}, kFxType{16, 372, kRailW, 118};
constexpr std::string_view kFxModes[] = {"BOTH", "SEND", "MASTER"};
constexpr std::string_view kAnalogValues[] = {"MASTER",   "TRACK 1",  "TRACK 2",  "TRACK 3",  "TRACK 4",  "TRACK 5",
                                              "TRACK 6",  "TRACK 7",  "TRACK 8",  "TRACK 9",  "TRACK 10", "TRACK 11",
                                              "TRACK 12", "TRACK 13", "TRACK 14", "TRACK 15", "TRACK 16"};
constexpr std::string_view kAnalogOff[] = {"MASTER \xC2\xB7 OFF",   "TRACK 1 \xC2\xB7 OFF",  "TRACK 2 \xC2\xB7 OFF",
                                           "TRACK 3 \xC2\xB7 OFF",  "TRACK 4 \xC2\xB7 OFF",  "TRACK 5 \xC2\xB7 OFF",
                                           "TRACK 6 \xC2\xB7 OFF",  "TRACK 7 \xC2\xB7 OFF",  "TRACK 8 \xC2\xB7 OFF",
                                           "TRACK 9 \xC2\xB7 OFF",  "TRACK 10 \xC2\xB7 OFF", "TRACK 11 \xC2\xB7 OFF",
                                           "TRACK 12 \xC2\xB7 OFF", "TRACK 13 \xC2\xB7 OFF", "TRACK 14 \xC2\xB7 OFF",
                                           "TRACK 15 \xC2\xB7 OFF", "TRACK 16 \xC2\xB7 OFF"};
enum Zone : int
{
    AnalogFilter = 0,
    FxMode,
    FxType,
    OutputSetting,
    Strips
};

float volumeDb(float index) noexcept
{
    const double db = core::GainLaw::decibels(static_cast<int>(std::lround(index)));
    return std::isinf(db) ? -120.0f : static_cast<float>(db);
}

// Rail indices (the descriptor below).
constexpr int kRailAnalog = 0, kRailMode = 1, kRailType = 2, kRailOutput = 3;

// Mutant FaderMatrix toggle and header controls (all >= 44 lpx touch targets, standalone MC-707).
constexpr RectF kMatrixToggleBtn{1168, 560, 96, 48};
constexpr RectF kMatrixVolBtn{172, 154, 92, 44};
constexpr RectF kMatrixSendBtn{270, 154, 92, 44};
constexpr RectF kMatrixCueBtn{368, 154, 92, 44};
constexpr RectF kMatrixReadoutBadge{468, 154, 588, 44};
constexpr RectF kMatrixStripsBtn{1064, 154, 92, 44};

constexpr RectF matrixLaneRect(int t1Based) noexcept
{
    return {ChannelStrip::kX0 + ChannelStrip::kPitch * static_cast<float>(t1Based - 1), 208.0f, ChannelStrip::kW,
            268.0f};
}
constexpr RectF matrixMuteRect(int t1Based) noexcept
{
    return {ChannelStrip::kX0 + ChannelStrip::kPitch * static_cast<float>(t1Based - 1), 480.0f, ChannelStrip::kW,
            44.0f};
}
constexpr RectF matrixCueRect(int t1Based) noexcept
{
    return {ChannelStrip::kX0 + ChannelStrip::kPitch * static_cast<float>(t1Based - 1), 528.0f, ChannelStrip::kW,
            44.0f};
}

enum class MatrixParam : std::uint8_t
{
    Volume = 0,
    Send = 1,
    CuePan = 2
};

class MixerBody final : public Widget, public RailOwner
{
public:
    explicit MixerBody(const WidgetArgs& a) noexcept : shell_(a.shell), state_(a.state) {}
    RectF bounds() const noexcept override { return {16, L::contentTop, 1248, L::contentH}; }

    ChannelStripModel strip(int t) const noexcept
    {
        ChannelStripModel m;
        m.track = t;
        m.variant = ChannelStripModel::Variant::Mixer;
        if (shell_ == nullptr || state_ == nullptr)
            return m;
        auto& sh = *shell_;
        const auto& s = state_->tracks[static_cast<std::size_t>(t - 1)];
        const int colour = m1::padColour(sh, t);
        m.colour = theme::trackColour(colour);
        m.colourDim = theme::trackColour(colour, true);
        m.hasContent = s.hasContent;
        m.selected = t == state_->selectedTrack;
        m.faderDb = volumeDb(m1::trackParam(sh, "track.volume", t, 100));
        m.pan = m1::trackParam(sh, "track.pan", t) / 64.0f;
        m.send01 = m1::trackParam(sh, "track.sendAmount", t) / 127.0f;
        m.mute = m1::trackFlag(sh, "track.mute", t) || s.muted;
        m.solo = m1::trackFlag(sh, "track.solo", t) || s.soloed;
        m.otherSolo = anySolo_ && ! m.solo;
        const int mode = m1::trackMode(sh, t);
        m.midi = mode == 1 || mode == 3;
        auto out = m1::trackLabel(sh, "routing.outAssign", t); // the short form (`3-4`) on the strip
        if (out.substr(0, 3) == "OUT")
            out.remove_prefix(3);
        m.outAssign = out.empty() ? std::string_view("--") : out;
        const auto& lv = m1::feedsOf(shell_).track(t);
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
        if (shell_ != nullptr)
            for (int t = 1; t <= 16; ++t)
                anySolo_ |=
                    m1::trackFlag(*shell_, "track.solo", t) || state_->tracks[static_cast<std::size_t>(t - 1)].soloed;
        if (matrixMode_)
            buildMatrix(dl, ctx);
        else
        {
            for (int t = 1; t <= 16; ++t)
                ChannelStrip::draw(dl, ctx, strip(t));
        }
        Meter::drawBusPair(dl, ctx, "SEND", bus(ctx, "send", "mixer.sendReturnVolume"), "MASTER",
                           bus(ctx, "master", "mixer.masterVolume"));
        Button::draw(dl, ctx, kMatrixToggleBtn,
                     {matrixMode_ ? "STRIPS" : "MATRIX", matrixMode_ ? ButtonStyle::Primary : ButtonStyle::Plain, false,
                      false, false});
    }

    bool dirty(double nowMs) const override
    {
        (void)nowMs;
        const auto& f = m1::feedsOf(shell_);
        if (f.master().db[0] > -120.0f || f.send().db[0] > -120.0f)
            return true;
        for (int t = 1; t <= 16; ++t)
            if (f.track(t).db[0] > -120.0f || f.track(t).db[1] > -120.0f)
                return true;
        return false;
    }

    bool handle(const io::ControlEvent& e, UiContext&) override
    {
        if (shell_ == nullptr || state_ == nullptr)
            return false;
        // The body holds the focus on the strips (the shell's rail holds it otherwise): the rotary walks the strips,
        // turning back from strip 1 hands the focus to the rail's last item (the shell, on false).
        if (e.control == io::Control::Selector && e.kind == Kind::Turn)
        {
            const int t = state_->selectedTrack + e.value;
            if (t < 1)
                return false;
            shell_->selectTrack(std::min(t, 16));
            return true;
        }
        if (e.control == io::Control::Bar4 && e.kind == Kind::Press)
        {
            matrixMode_ = ! matrixMode_;
            dragLock_.reset();
            dragTrack_ = 0;
            return true;
        }
        if (e.control == io::Control::SelectorPush && e.kind == Kind::Press)
            return true;
        if (touch::isTouch(e))
            return touchAt(e);
        return false;
    }

    // --- RailOwner ---------------------------------------------------------------------------------------------------
    bool railActivate(int index, const RailItemSpec&, float, float y) override
    {
        if (shell_ == nullptr || state_ == nullptr)
            return false;
        if (zoneOf(index) == FxType && y >= 0) // a tap on a TYPE row opens the bus page on that row's slot
        {
            openBusPage(busRowAt(y));
            return true;
        }
        activate(zoneOf(index));
        return true;
    }
    // FX SETTING (FX-008, UI-267): the scene's FX mode and the bus slots, through the FX slot access (the project).
    int fxMode() const
    {
        return state_ != nullptr ? static_cast<int>(fx::environment().slotAccess().mode(state_->scene)) : 0;
    }
    std::string_view busEffectName(fx::Slot slot) const
    {
        const auto& env = fx::environment();
        const auto id = env.slotAccess().effect(slot, state_->scene, state_->selectedTrack);
        const auto* d = fx::isNone(id) ? nullptr : fx::findEffect(env.effectRegistry(), id);
        return d != nullptr ? d->name : std::string_view("NONE");
    }
    // The bus a TYPE row stands for: SEND / MASTER in mode BOTH (top / bottom row), the running one otherwise.
    fx::Slot busRowAt(float y) const
    {
        const int mode = fxMode();
        if (mode == 1)
            return fx::Slot::Send;
        if (mode == 2)
            return fx::Slot::Master;
        return y < kFxCard.y + 130 + 42 ? fx::Slot::Send : fx::Slot::Master;
    }
    void openBusPage(fx::Slot slot)
    {
        const int mode = fxMode(); // a parity mode shows its running bus (the page's segment switches both)
        fx::busPage() = mode == 1 ? fx::Slot::Send : mode == 2 ? fx::Slot::Master : slot;
        shell_->open("mixer.busFx");
    }
    void railState(int index, const RailItemSpec&, RailItemState& st) const override
    {
        switch (zoneOf(index))
        {
        case AnalogFilter:
        {
            const int k = std::clamp(static_cast<int>(std::lround(afs("afs.insertTrack"))), 0, 16);
            st.value = afs("afs.active") >= 0.5f ? kAnalogValues[k] : kAnalogOff[k];
            st.on = afs("afs.active") >= 0.5f;
            break;
        }
        default:
            break;
        }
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
        if (shell_ == nullptr)
            return false;
        shell_->selectTrack(std::clamp(detents, 1, 16)); // past the rail's end: strip 1, then on
        return true;
    }

private:
    float afs(std::string_view id) const noexcept { return shell_ != nullptr ? m1::trackParam(*shell_, id, 1) : 0.0f; }
    int zoneOf(int railIndex) const noexcept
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

    // ANALOG FILTER SETTING on the narrow rail: the OptionSelector look with a short caption, the insert track as the
    // value and `OFF` in place of the chevron while the filter is inactive (`MASTER · OFF` does not fit 144 lpx).
    void drawAnalog(DrawList& dl, const UiContext& ctx, const RailItemState& st) const
    {
        const auto& p = ctx.palette;
        const auto r = L::railItem(kRailAnalog, false, kRailW);
        dl.fill(r, st.pressed ? p.surface3 : p.surface2, tk::radiusM);
        dl.text(r.x + 16, r.y + 18, Align::Left, TextStyleId::Caption, p.text2, "ANALOG FILTER");
        const RectF box{r.x + 12, r.y + r.h - 48, r.w - 24, 36};
        dl.fill(box, p.surface1, tk::radiusS);
        const int k = std::clamp(static_cast<int>(std::lround(afs("afs.insertTrack"))), 0, 16);
        dl.text(r.x + 24, box.y + 18, Align::Left, TextStyleId::BodyStrong, st.on ? p.text1 : p.text2,
                kAnalogValues[k]);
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
        // The bus slots' effects (hardware feedback: the rows were fixed text and TYPE opened no page).
        const struct
        {
            std::string_view slot, fx;
        } rows[] = {{"SEND", busEffectName(fx::Slot::Send)}, {"MASTER", busEffectName(fx::Slot::Master)}};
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
        auto m = Meter::bus(binds, &m1::feedsOf(shell_), state_, ctx.nowMs);
        m.faderDb = shell_ != nullptr ? volumeDb(m1::trackParam(*shell_, level, 1, 100)) : 0.0f;
        return m;
    }

    // Focus order (the shell's rail, then the strips): ANALOG FILTER → MODE → TYPE → OUTPUT SETTING → strips 1 … 16
    // (mixer.md "RailCard").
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
            req.onChoose = [this](int, const ListItem& it) // SetFxMode (FX-008): the project's FX mode, undoable
            { fx::environment().slotAccess().setMode(state_->scene, static_cast<fx::FxMode>(it.value)); };
            shell_->showList(std::move(req));
            break;
        }
        case FxType:
            openBusPage(fx::busPage());
            break;
        case OutputSetting:
            shell_->open("mixer.output");
            break;
        default:
            break;
        }
    }

    // ANALOG FILTER SETTING (mixer.md "Popups"; UID-556/557): the afs.* parameters. Enum rows
    // carry the ParamSpec's labels; DRIVE … HP CUTOFF are numeric rows stepped by their ParamSpecs. Each confirmed row
    // is written through the shell's values (the engine follows); PROCESSOR › EXTERNAL opens the PROCESSOR page
    // (`mixer.afs`: the external loop's MEASURE and latency, AFS-005).
    void analogFilterPopup()
    {
        static constexpr std::string_view kRows[] = {"afs.insertTrack", "afs.insertOrder", "afs.active",
                                                     "afs.processor",   "afs.drive",       "afs.lpCutoff",
                                                     "afs.resonance",   "afs.hpCutoff"};
        SettingRequest req;
        req.title = "ANALOG FILTER SETTING";
        const auto& params = shell_->params();
        const bool master = std::lround(afs("afs.insertTrack")) == 0;
        for (const auto id : kRows)
        {
            const auto* spec = params.find(id);
            if (spec == nullptr)
                continue;
            SettingRow row;
            row.label = spec->label;
            const float v = afs(id);
            if (spec->type == core::ParamType::Enum || spec->type == core::ParamType::Bool)
            {
                for (const auto l : spec->enumLabels)
                    row.options.push_back(l);
                if (row.options.empty())
                    row.options = {"OFF", "ON"};
                row.current = static_cast<int>(std::lround(v - spec->minValue));
            }
            else
            {
                row.spec = spec;
                row.value = v;
            }
            row.disabled = id == std::string_view("afs.insertOrder") && master;
            req.rows.push_back(std::move(row));
        }
        req.onCommit = [this](int row, int option, float value)
        {
            if (row < 0 || row >= static_cast<int>(std::size(kRows)) || shell_ == nullptr)
                return;
            const auto* spec = shell_->params().find(kRows[row]);
            if (spec == nullptr)
                return;
            const bool numeric = spec->type != core::ParamType::Enum && spec->type != core::ParamType::Bool;
            m1::setTrackParam(*shell_, kRows[row], 1, numeric ? value : spec->minValue + static_cast<float>(option));
            if (kRows[row] == std::string_view("afs.processor") && option == 1)
                shell_->open("mixer.afs"); // the external loop's page (AFS-005)
        };
        shell_->showSetting(std::move(req));
    }

    void buildMatrix(DrawList& dl, const UiContext& ctx) const
    {
        if (shell_ == nullptr || state_ == nullptr)
            return;
        const auto& p = ctx.palette;
        Button::draw(dl, ctx, kMatrixVolBtn,
                     {"VOLUME", matrixParam_ == MatrixParam::Volume ? ButtonStyle::Primary : ButtonStyle::Plain});
        Button::draw(dl, ctx, kMatrixSendBtn,
                     {"SEND", matrixParam_ == MatrixParam::Send ? ButtonStyle::Primary : ButtonStyle::Plain});
        Button::draw(dl, ctx, kMatrixCueBtn,
                     {"CUE/PAN", matrixParam_ == MatrixParam::CuePan ? ButtonStyle::Primary : ButtonStyle::Plain});
        Button::draw(dl, ctx, kMatrixStripsBtn, {"STRIPS", ButtonStyle::Plain});

        const int activeT = dragLock_.locked() ? dragLock_.lockedId() : state_->selectedTrack;
        const auto activeCol = theme::trackColour(m1::padColour(*shell_, activeT));
        formatMatrixValue(activeT, matrixReadout_);
        matrixChip_.format("TR %d", activeT);
        MagneticDragLock::drawHeaderBadge(dl, ctx, kMatrixReadoutBadge, activeCol, matrixChip_.view(),
                                          matrixReadout_.view(), dragLock_.fineScrub());

        for (int t = 1; t <= 16; ++t)
        {
            const auto lane = matrixLaneRect(t);
            const auto& s = state_->tracks[static_cast<std::size_t>(t - 1)];
            const auto colour = theme::trackColour(m1::padColour(*shell_, t));
            const auto colourDim = theme::trackColour(m1::padColour(*shell_, t), true);
            const bool muted = m1::trackFlag(*shell_, "track.mute", t) || s.muted;
            const bool soloed = m1::trackFlag(*shell_, "track.solo", t) || s.soloed;
            const bool selected = t == state_->selectedTrack;
            const bool locked = dragLock_.locked() && dragLock_.lockedId() == t;

            dl.fill(lane, p.surface2, tk::radiusS);
            if (selected)
                dl.stroke(lane, colour, 1.5f, tk::radiusS);

            const float norm = matrixNorm(t);
            const RectF trackBar{lane.x + 12.0f, lane.y + 34.0f, lane.w - 24.0f, lane.h - 46.0f};
            dl.fill(trackBar, p.surface1, tk::radiusXs);

            if (matrixParam_ == MatrixParam::CuePan)
            {
                const float midY = trackBar.y + trackBar.h * 0.5f;
                const float posY = trackBar.bottom() - norm * trackBar.h;
                const float topY = std::min(midY, posY);
                const float botY = std::max(midY, posY);
                dl.fill({trackBar.x, topY, trackBar.w, std::max(4.0f, botY - topY)},
                        muted ? theme::withOpacity(colour, 0.4f) : colour, tk::radiusXs);
            }
            else
            {
                const float fillH = std::max(4.0f, norm * trackBar.h);
                dl.fill({trackBar.x, trackBar.bottom() - fillH, trackBar.w, fillH},
                        muted ? theme::withOpacity(colour, 0.4f) : colour, tk::radiusXs);
            }

            const float capY =
                std::clamp(trackBar.bottom() - norm * trackBar.h - 3.0f, trackBar.y, trackBar.bottom() - 6.0f);
            dl.fill({lane.x + 6.0f, capY, lane.w - 12.0f, 6.0f}, p.text1, 2.0f);

            FixedText<24> valTxt{};
            formatMatrixShortValue(t, valTxt);
            dl.text(lane.x + lane.w * 0.5f, lane.y + 18.0f, Align::Centre, TextStyleId::Caption,
                    locked ? p.text1 : p.text2, valTxt.view());

            if (locked)
                MagneticDragLock::drawLockOverlay(dl, ctx, lane, colour, dragLock_.fineScrub());

            Toggle::draw(dl, ctx, matrixMuteRect(t), {"M", muted, false, false, false, p.accent});
            Toggle::draw(dl, ctx, matrixCueRect(t), {"CUE", soloed, false, false, false, p.warn});

            const auto chipCol = s.hasContent ? colour : colourDim;
            dl.fill({lane.x + 4.0f, 576.0f, lane.w - 8.0f, 28.0f}, muted ? theme::withOpacity(chipCol, 0.45f) : chipCol,
                    tk::radiusXs);
            matrixChip_.format("%d", t);
            dl.text(lane.x + lane.w * 0.5f, 590.0f, Align::Centre, TextStyleId::BodyStrong,
                    s.hasContent ? p.onAccent : p.text1, matrixChip_.view());
        }
    }

    float matrixNorm(int t) const noexcept
    {
        if (shell_ == nullptr)
            return 0.0f;
        switch (matrixParam_)
        {
        case MatrixParam::Volume:
            return std::clamp(m1::trackParam(*shell_, "track.volume", t, 100.0f) / 127.0f, 0.0f, 1.0f);
        case MatrixParam::Send:
            return std::clamp(m1::trackParam(*shell_, "track.sendAmount", t, 0.0f) / 127.0f, 0.0f, 1.0f);
        case MatrixParam::CuePan:
            return std::clamp((m1::trackParam(*shell_, "track.pan", t, 0.0f) + 64.0f) / 128.0f, 0.0f, 1.0f);
        }
        return 0.0f;
    }

    void applyMatrixNorm(int t, float norm01) noexcept
    {
        if (shell_ == nullptr)
            return;
        const float n = std::clamp(norm01, 0.0f, 1.0f);
        switch (matrixParam_)
        {
        case MatrixParam::Volume:
            m1::setTrackParam(*shell_, "track.volume", t, std::round(n * 127.0f));
            break;
        case MatrixParam::Send:
            m1::setTrackParam(*shell_, "track.sendAmount", t, std::round(n * 127.0f));
            break;
        case MatrixParam::CuePan:
            m1::setTrackParam(*shell_, "track.pan", t, std::round(n * 128.0f - 64.0f));
            break;
        }
    }

    void formatMatrixValue(int t, FixedText<24>& out) const noexcept
    {
        if (shell_ == nullptr)
        {
            out.set("--");
            return;
        }
        switch (matrixParam_)
        {
        case MatrixParam::Volume:
        {
            const float db = volumeDb(m1::trackParam(*shell_, "track.volume", t, 100.0f));
            if (db <= -119.0f)
                out.set("-INF dB");
            else
                out.format("%+.1f dB", static_cast<double>(db));
            break;
        }
        case MatrixParam::Send:
        {
            const int pct =
                static_cast<int>(std::lround(m1::trackParam(*shell_, "track.sendAmount", t, 0.0f) * 100.0f / 127.0f));
            out.format("SND %d%%", pct);
            break;
        }
        case MatrixParam::CuePan:
        {
            const int pan = static_cast<int>(std::lround(m1::trackParam(*shell_, "track.pan", t, 0.0f)));
            if (pan == 0)
                out.set("PAN C");
            else
                out.format("PAN %c%d", pan < 0 ? 'L' : 'R', pan < 0 ? -pan : pan);
            break;
        }
        }
    }

    void formatMatrixShortValue(int t, FixedText<24>& out) const noexcept
    {
        if (shell_ == nullptr)
        {
            out.set("--");
            return;
        }
        switch (matrixParam_)
        {
        case MatrixParam::Volume:
            out.format("%d", static_cast<int>(std::lround(m1::trackParam(*shell_, "track.volume", t, 100.0f))));
            break;
        case MatrixParam::Send:
            out.format("%d", static_cast<int>(std::lround(m1::trackParam(*shell_, "track.sendAmount", t, 0.0f))));
            break;
        case MatrixParam::CuePan:
        {
            const int pan = static_cast<int>(std::lround(m1::trackParam(*shell_, "track.pan", t, 0.0f)));
            if (pan == 0)
                out.set("C");
            else
                out.format("%c%d", pan < 0 ? 'L' : 'R', pan < 0 ? -pan : pan);
            break;
        }
        }
    }

    bool touchAt(const io::ControlEvent& e)
    {
        const float x = touch::x(e), y = touch::y(e);
        if (e.value == touch::kUp)
        {
            dragLock_.end(x, y);
            dragTrack_ = 0;
            return true;
        }
        if (e.value == touch::kDrag && dragTrack_ > 0)
        {
            dragLock_.drag(x, y, state_->shift);
            if (matrixMode_)
            {
                applyMatrixNorm(dragTrack_, dragLock_.value01());
                return true;
            }
            if (dragLock_.fineScrub())
                m1::setTrackParam(*shell_, "track.volume", dragTrack_, std::round(dragLock_.value01() * 127.0f));
            else
                setFaderFromY(dragTrack_, y);
            return true;
        }
        if (e.value != touch::kDown)
            return false;

        if (contains(kMatrixToggleBtn, x, y))
        {
            matrixMode_ = ! matrixMode_;
            dragLock_.reset();
            dragTrack_ = 0;
            return true;
        }

        if (matrixMode_)
        {
            if (contains(kMatrixStripsBtn, x, y))
            {
                matrixMode_ = false;
                dragLock_.reset();
                dragTrack_ = 0;
                return true;
            }
            if (contains(kMatrixVolBtn, x, y))
            {
                matrixParam_ = MatrixParam::Volume;
                return true;
            }
            if (contains(kMatrixSendBtn, x, y))
            {
                matrixParam_ = MatrixParam::Send;
                return true;
            }
            if (contains(kMatrixCueBtn, x, y))
            {
                matrixParam_ = MatrixParam::CuePan;
                return true;
            }
            for (int t = 1; t <= 16; ++t)
            {
                const auto lane = matrixLaneRect(t);
                const auto mute = matrixMuteRect(t);
                const auto cue = matrixCueRect(t);
                if (contains({lane.x - 2, 208.0f, ChannelStrip::kPitch, 400.0f}, x, y))
                {
                    shell_->selectTrack(t);
                    if (contains(mute, x, y))
                        m1::setTrackParam(*shell_, "track.mute", t,
                                          m1::trackFlag(*shell_, "track.mute", t) ? 0.0f : 1.0f);
                    else if (contains(cue, x, y))
                        m1::setTrackParam(*shell_, "track.solo", t,
                                          m1::trackFlag(*shell_, "track.solo", t) ? 0.0f : 1.0f);
                    else if (contains(lane, x, y))
                    {
                        dragTrack_ = t;
                        dragLock_.begin(t, DragAxis::Vertical, x, y, matrixNorm(t), lane.h - 46.0f);
                    }
                    return true;
                }
            }
            return false;
        }

        for (int t = 1; t <= 16; ++t)
        {
            const auto r = ChannelStrip::rect(t);
            if (! contains({r.x - 2, r.y, ChannelStrip::kPitch, r.h}, x, y))
                continue;
            shell_->selectTrack(t);
            if (contains(ChannelStrip::muteRect(t), x, y))
                m1::setTrackParam(*shell_, "track.mute", t, m1::trackFlag(*shell_, "track.mute", t) ? 0.0f : 1.0f);
            else if (contains(ChannelStrip::soloRect(t), x, y))
                m1::setTrackParam(*shell_, "track.solo", t, m1::trackFlag(*shell_, "track.solo", t) ? 0.0f : 1.0f);
            else if (contains(ChannelStrip::meterRect(t), x, y))
            {
                dragTrack_ = t; // the fader follows the finger (UID-561) + MagneticDragLock fine-scrub
                dragLock_.begin(t, DragAxis::Vertical, x, y,
                                std::clamp(m1::trackParam(*shell_, "track.volume", t, 100.0f) / 127.0f, 0.0f, 1.0f),
                                ChannelStrip::kMeterBottom - ChannelStrip::kMeterTop);
                setFaderFromY(t, y);
            }
            return true;
        }
        return false;
    }

    void setFaderFromY(int t, float y)
    {
        int best = 100;
        float bestD = 1e9f;
        for (int i = 0; i <= 127; ++i)
        {
            const float d = std::fabs(
                meterY(volumeDb(static_cast<float>(i)), ChannelStrip::kMeterTop, ChannelStrip::kMeterBottom) - y);
            if (d < bestD)
            {
                bestD = d;
                best = i;
            }
        }
        m1::setTrackParam(*shell_, "track.volume", t, static_cast<float>(best));
    }

    ShellApi* shell_;
    UiState* state_;
    int dragTrack_ = 0;
    bool matrixMode_ = false;
    MatrixParam matrixParam_ = MatrixParam::Volume;
    MagneticDragLock dragLock_{};
    mutable FixedText<24> matrixReadout_{};
    mutable FixedText<12> matrixChip_{};
    mutable bool anySolo_ = false;
};

std::unique_ptr<Widget> makeMixer(const ScreenSpec&, const WidgetArgs& a)
{
    return std::make_unique<MixerBody>(a);
}

constexpr StripSpec kMixerStrip{"TRACK {track}",
                                {"track.volume", "track.pan", "track.sendAmount", "mixer.headphoneVolume",
                                 "mixer.sendReturnVolume", "mixer.masterVolume"},
                                1u << 3};
// The rail: the selectors run this screen's popups (railActivate); FX SETTING's MODE and TYPE zones are two items
// drawn as one card.
constexpr RailItemSpec kMixerRail[] = {{RailItemSpec::Kind::Option, "ANALOG FILTER SETTING"},
                                       {RailItemSpec::Kind::Option, "FX MODE"},
                                       {RailItemSpec::Kind::Button, "FX TYPE"},
                                       {RailItemSpec::Kind::Button, "OUTPUT SETTING", "mixer.output"}};
} // namespace
} // namespace ui

APP_REGISTER_WIDGET("ChannelStrip", &ui::makeMixer)
APP_REGISTER_SCREEN((ui::ScreenSpec{.id = "mixer",
                                    .title = "MIXER",
                                    .parent = "home",
                                    .body = ui::BodyTemplate::RailContentMeters2,
                                    .contextBar = ui::ContextBarKind::Menu,
                                    .rail = ui::kMixerRail,
                                    .bodyComponent = "ChannelStrip",
                                    .strip = ui::kMixerStrip}))
// OUTPUT SETTING (mixer.output): ui/screens/output/OutputScreen.cpp.
