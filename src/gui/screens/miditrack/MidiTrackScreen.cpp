// MIDI track screens (07-ui-design/screens/midi-track.md, UID-800…811; 03-ui/screens.md MIDI NOTE / CC1 / CC2;
// MID-040…050; v1 ui/screens/miditrack). Screen ids `track.note`, `track.cc1`, `track.cc2` over the midi.*
// parameters; the knob strips bind at run time (ScreenHost::bindStrip: an AS-1 track has no chord columns).
//   - MIDI NOTE: the PianoKeyboard (two octaves in bands, the overview C0–B9 with the shown window framed, ‹ ›); NOTE
//     in the track colour, NOTE2–4 at 60 % with their index. Knobs NOTE, VELOCITY, LENGTH, NOTE2, NOTE3, NOTE4 —
//     NOTE2–4 are semitones from NOTE (`+7`; −127 ~ OFF ~ +127, the manual's MIDI NOTE settings), so a new NOTE
//     moves the chord. Rotary: the window by octaves; a tap on a key sets NOTE, SHIFT + tap puts the key on the
//     first free chord note (NOTE2–4). A TORAIZ AS-1 track has no chord (manual p.41): knobs 4–6 blank, no chord
//     keys, SHIFT + tap does nothing.
//   - MIDI CC1 / CC2: six CcCards (CC1: Pitch Bend, After Touch, CC #7, #1, #2, #10 — numbers 3–6 programmable; CC2:
//     #71…#76) with ACTIVE toggles; knobs = the six values (an inactive card's column `text-3`, still editable).
//     Rotary: the card focus; push toggles ACTIVE; SHIFT + push (or a second tap) opens the CC NUMBER list (the popup
//     over the card's number parameter, e.g. `midi.cc1.p3.cc`; miditrack/Commands.md); SHIFT + turn on a column steps that card's CC
//     number.
// The popups SELECT CH, BANK SELECT and PROG CHANGE that TRACK MENU's MIDI cards open belong to the popup stack.
#include "gui/core/Layout.h"
#include "gui/core/Owners.h"
#include "gui/core/Touch.h"
#include "gui/core/TouchGesture.h"
#include "gui/screens/Screens.h"
#include "gui/screens/TrackInfo.h"
#include "gui/widgets/Button.h"
#include "gui/widgets/CcCard.h"
#include "gui/widgets/ParamColumn.h"
#include "gui/widgets/PianoKeyboard.h"

#include "base/Limits.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>

namespace gui::screens
{
namespace
{
namespace L = layout;
using Kind = hal::ControlEvent::Kind;
constexpr int kCards = base::kKnobs;
constexpr int kAs1 = 3; // trackMode: Instrument (TORAIZ AS-1)
constexpr int kChordNotes = base::kMidiNotesPerStep;

constexpr StripSpec kNoteStrip {"NOTE",
                                {"midi.note", "midi.velocity", "midi.length", "midi.note2", "midi.note3", "midi.note4"}};
constexpr StripSpec kAs1NoteStrip {"NOTE", {"midi.note", "midi.velocity", "midi.length", "", "", ""}};
constexpr StripSpec kCc1Strip {
    "CC1", {"midi.pitchBend", "midi.aftertouch", "midi.cc1.p3", "midi.cc1.p4", "midi.cc1.p5", "midi.cc1.p6"}};
constexpr StripSpec kCc2Strip {
    "CC2", {"midi.cc2.p1", "midi.cc2.p2", "midi.cc2.p3", "midi.cc2.p4", "midi.cc2.p5", "midi.cc2.p6"}};
constexpr std::array<std::string_view, kCards> kCc1Num = {
    {{}, {}, "midi.cc1.p3.cc", "midi.cc1.p4.cc", "midi.cc1.p5.cc", "midi.cc1.p6.cc"}};
constexpr std::array<std::string_view, kCards> kCc1Act = {{"midi.pitchBendActive", "midi.aftertouchActive",
                                                           "midi.cc1.p3.active", "midi.cc1.p4.active",
                                                           "midi.cc1.p5.active", "midi.cc1.p6.active"}};
constexpr std::array<std::string_view, kCards> kCc2Num = {
    {"midi.cc2.p1.cc", "midi.cc2.p2.cc", "midi.cc2.p3.cc", "midi.cc2.p4.cc", "midi.cc2.p5.cc", "midi.cc2.p6.cc"}};
constexpr std::array<std::string_view, kCards> kCc2Act = {{"midi.cc2.p1.active", "midi.cc2.p2.active",
                                                           "midi.cc2.p3.active", "midi.cc2.p4.active",
                                                           "midi.cc2.p5.active", "midi.cc2.p6.active"}};
constexpr std::array<int, kCards> kCc1Defaults = {{-1, -2, 7, 1, 2, 10}};    // MID-041 (−1 Pitch Bend, −2 After Touch)
constexpr std::array<int, kCards> kCc2Defaults = {{71, 72, 73, 74, 75, 76}}; // MID-042
constexpr std::array<std::string_view, kChordNotes> kNoteIds = {{"midi.note", "midi.note2", "midi.note3", "midi.note4"}};

// The value of a track parameter of the selected track, `fallback` while the ParamSource does not know it.
float value(ScreenHost& h, std::string_view id, float fallback)
{
    return trackParam(h, id, h.state().selectedTrack, fallback);
}
void setValue(ScreenHost& h, std::string_view id, float v)
{
    setTrackParam(h, id, h.state().selectedTrack, v);
}

// ---- MIDI NOTE ------------------------------------------------------------------------------------------------------
class MidiNoteBody final : public Widget
{
public:
    explicit MidiNoteBody(const BodyArgs& a) : host_(a.host) {}
    ~MidiNoteBody() override
    {
        if (host_ != nullptr && (activeNote_ >= 0 || dragKeys_ || dragOverview_))
        {
            releaseActiveNote();
            host_->clearTouchOverlay();
        }
    }
    RectF bounds() const noexcept override { return {16, L::contentTop, 1248, L::contentH}; }

    PianoKeyboardModel model() const
    {
        PianoKeyboardModel m; // NOTE2–4 are offsets from NOTE (0 = OFF): the keyboard shows their keys
        m.notes[0] = static_cast<int>(std::lround(value(*host_, kNoteIds[0], 60.0f)));
        for (int k = 1; k < kChordNotes && ! as1(); ++k) // an AS-1 track plays no chord: NOTE alone
        {
            const int offset = static_cast<int>(std::lround(value(*host_, kNoteIds[static_cast<std::size_t>(k)], 0.0f)));
            const int note = m.notes[0] + offset;
            m.notes[static_cast<std::size_t>(k)] = offset != 0 && note >= 0 && note <= 127 ? note : -1;
        }
        const int octave = m.notes[0] / 12; // C0 = 0
        if (window_ < 0 || (m.notes[0] != lastNote_ && (octave < window_ || octave > window_ + 1)))
            window_ = std::clamp(octave - 1, 0, 8);
        lastNote_ = m.notes[0];
        m.firstOctave = window_;
        m.focusedNote = m.notes[0];
        m.colour = theme::trackColour(padColour(*host_, host_->state().selectedTrack));
        return m;
    }
    void build(DrawList& dl, const UiContext& ctx) const override
    {
        if (host_ == nullptr)
            return;
        if (const bool as1Track = as1(); ! bound_ || as1Track != as1Bound_)
        {
            host_->bindStrip(as1Track ? &kAs1NoteStrip : &kNoteStrip);
            bound_ = true;
            as1Bound_ = as1Track;
        }
        PianoKeyboard::draw(dl, ctx, model());
    }
    bool handle(const hal::ControlEvent& e, UiContext&) override
    {
        if (host_ == nullptr)
            return false;
        if (e.control == hal::Control::Selector && e.kind == Kind::Turn)
        {
            (void) model();
            window_ = std::clamp(window_ + e.value, 0, 8); // the shown octaves (‹ ›)
            return true;
        }
        if (e.control == hal::Control::SelectorPush && e.kind == Kind::Press)
            return true;
        if (! touch::isTouch(e))
            return false;
        const float x = touch::x(e), y = touch::y(e);
        if (e.value == touch::kUp)
        {
            if (dragKeys_ || dragOverview_ || activeNote_ >= 0)
            {
                releaseActiveNote();
                dragKeys_ = false;
                dragOverview_ = false;
                host_->clearTouchOverlay();
                return true;
            }
            return false;
        }
        if (e.value == touch::kDrag)
        {
            if (dragOverview_)
            {
                window_ = PianoKeyboard::octaveForOverviewX(x);
                publishOctaveOverlay(x, y);
                return true;
            }
            if (dragKeys_)
            {
                const auto m = model();
                const int note = PianoKeyboard::noteAt(m, x, y);
                if (note >= 0 && note != activeNote_)
                    triggerNote(note, x, y);
                else if (activeNote_ >= 0)
                    publishNoteOverlay(activeNote_, x, y);
                return true;
            }
            return false;
        }
        if (e.value != touch::kDown)
            return false;
        if (PianoKeyboard::inOverview(x, y))
        {
            dragOverview_ = true;
            dragKeys_ = false;
            window_ = PianoKeyboard::octaveForOverviewX(x);
            publishOctaveOverlay(x, y);
            return true;
        }
        const auto m = model();
        const int note = PianoKeyboard::noteAt(m, x, y);
        if (note < 0)
            return false;
        if (! host_->state().shift)
        {
            dragKeys_ = true;
            dragOverview_ = false;
            triggerNote(note, x, y);
        }
        else if (note != m.notes[0] && ! as1()) // SHIFT + tap: the first free chord note (UID-802), its offset
            for (int k = 1; k < kChordNotes; ++k)
                if (m.notes[static_cast<std::size_t>(k)] < 0)
                {
                    setValue(*host_, kNoteIds[static_cast<std::size_t>(k)], static_cast<float>(note - m.notes[0]));
                    break;
                }
        return true;
    }

private:
    bool as1() const { return trackMode(*host_, host_->state().selectedTrack) == kAs1; }
    void triggerNote(int note, float x, float y)
    {
        const int clamped = std::clamp(note, 0, 119);
        const int t0 = (host_->state().selectedTrack - 1) & (base::kTracks - 1);
        if (activeNote_ >= 0 && activeNote_ != clamped)
            host_->command({"midi.noteOff", t0, activeNote_, 0});
        setValue(*host_, kNoteIds[0], static_cast<float>(clamped));
        const int vel = std::clamp(static_cast<int>(std::lround(value(*host_, "midi.velocity", 100.0f))), 1, 127);
        host_->command({"midi.noteOn", t0, clamped, vel});
        activeNote_ = clamped;
        publishNoteOverlay(clamped, x, y);
    }
    void releaseActiveNote()
    {
        if (activeNote_ < 0 || host_ == nullptr)
            return;
        const int t0 = (host_->state().selectedTrack - 1) & (base::kTracks - 1);
        host_->command({"midi.noteOff", t0, activeNote_, 0});
        activeNote_ = -1;
    }
    void publishNoteOverlay(int note, float x, float y) const
    {
        touch::TouchOverlayState ov{};
        ov.active = true;
        ov.fingerX = x;
        ov.fingerY = y;
        ov.phase = touch::GesturePhase::Dragging;
        char name[12]{}, val[24]{};
        PianoKeyboard::formatNote(note, name, sizeof name);
        std::snprintf(val, sizeof val, "%s (%d)", name, note);
        ov.setText("MIDI NOTE", val);
        host_->setTouchOverlay(ov);
    }
    void publishOctaveOverlay(float x, float y) const
    {
        touch::TouchOverlayState ov{};
        ov.active = true;
        ov.fingerX = x;
        ov.fingerY = y;
        ov.phase = touch::GesturePhase::Dragging;
        char val[24]{};
        std::snprintf(val, sizeof val, "C%d \xE2\x80\x93 B%d", window_, window_ + 1);
        ov.setText("OCTAVE", val);
        host_->setTouchOverlay(ov);
    }

    ScreenHost* host_;
    int activeNote_ = -1;
    bool dragKeys_ = false, dragOverview_ = false;
    mutable int window_ = -1, lastNote_ = -1;
    mutable bool bound_ = false, as1Bound_ = false;
};

// ---- MIDI CC1 / CC2 (PR-D2 D-12/D-13: centered floating modal with 1:1 KnobStrip) ----------------------------------
constexpr RectF kCcModalArea {104, 188, 1072, 464};
static_assert(L::onGrid(kCcModalArea) && L::onGrid(CcCard::cardIn(kCcModalArea, 0)) &&
              L::onGrid(CcCard::cardIn(kCcModalArea, 5)) && L::onGrid(CcCard::toggleIn(kCcModalArea, 0)));

class MidiCcBody final : public Widget, public StripOwner
{
public:
    MidiCcBody(const BodyArgs& a, int page) : host_(a.host), page_(page) {}
    ~MidiCcBody() override
    {
        if (host_ != nullptr && ccPickup_.active())
            host_->clearTouchOverlay();
    }
    RectF bounds() const noexcept override { return kCcModalArea; }

    int ccOf(int i) const
    {
        const auto& ids = numbers();
        const int def = (page_ == 1 ? kCc1Defaults : kCc2Defaults)[static_cast<std::size_t>(i)];
        if (ids[static_cast<std::size_t>(i)].empty())
            return def;
        return static_cast<int>(std::lround(value(*host_, ids[static_cast<std::size_t>(i)], static_cast<float>(def))));
    }
    bool activeOf(int i) const { return value(*host_, actives()[static_cast<std::size_t>(i)], 0) >= 0.5f; }

    void build(DrawList& dl, const UiContext& ctx) const override
    {
        if (host_ == nullptr)
            return;
        if (! bound_)
        {
            host_->bindStrip(page_ == 1 ? &kCc1Strip : &kCc2Strip);
            bound_ = true;
        }
        for (int i = 0; i < kCards; ++i)
        {
            CcCardModel m;
            m.index = i;
            m.cc = ccOf(i);
            CcCard::nameOf(m.cc, m.name1, m.name2);
            if (m.cc < 0)
                m.cc = -1; // Pitch Bend / After Touch: no number
            m.active = activeOf(i);
            m.focused = i == focus_;
            CcCard::drawIn(dl, ctx, m, kCcModalArea);
        }
    }
    bool handle(const hal::ControlEvent& e, UiContext&) override
    {
        if (host_ == nullptr)
            return false;
        if (e.control == hal::Control::Selector && e.kind == Kind::Turn)
        {
            focus_ = std::clamp(focus_ + e.value, 0, kCards - 1);
            return true;
        }
        if (e.control == hal::Control::SelectorPush && e.kind == Kind::Press)
        {
            if (host_->state().shift)
                ccList(focus_);
            else
                toggleActive(focus_);
            return true;
        }
        if (! touch::isTouch(e))
            return false;
        const float x = touch::x(e), y = touch::y(e);
        if (e.value == touch::kUp)
        {
            if (dragCard_ >= 0 || ccPickup_.active())
            {
                const int card = dragCard_;
                const bool openList = wasFocused_;
                dragCard_ = -1;
                wasFocused_ = false;
                const auto res = ccPickup_.end();
                host_->clearTouchOverlay();
                if (res.wasCleanTap && openList && ! host_->state().shift && card >= 0)
                    ccList(card); // the second clean tap: CC NUMBER (UID-806)
                return true;
            }
            return false;
        }
        if (e.value == touch::kDrag)
        {
            if (dragCard_ < 0)
                return false;
            float lo = 0.0f, hi = 127.0f;
            valueRange(dragCard_, lo, hi);
            const auto res = ccPickup_.move(y, host_->state().shift);
            if (res.valueChanged)
            {
                const float nv = std::round(lo + res.value01 * (hi - lo));
                setValue(*host_, valueKey(dragCard_), nv);
                publishCcOverlay(dragCard_, x, y, nv, res);
            }
            else if (res.phase == touch::GesturePhase::Catching)
            {
                publishCcOverlay(dragCard_, x, y, value(*host_, valueKey(dragCard_), 0.0f), res);
            }
            return true;
        }
        if (e.value != touch::kDown)
            return false;
        for (int i = 0; i < kCards; ++i)
        {
            if (contains(CcCard::toggleIn(kCcModalArea, i), x, y))
            {
                toggleActive(i);
                return true;
            }
            const RectF cardR = CcCard::cardIn(kCcModalArea, i);
            if (contains(cardR, x, y))
            {
                wasFocused_ = (focus_ == i);
                focus_ = i;
                dragCard_ = i;
                dragCardRect_ = cardR;
                float lo = 0.0f, hi = 127.0f;
                valueRange(i, lo, hi);
                const float cur = value(*host_, valueKey(i), 0.0f);
                const float curNorm = std::clamp((cur - lo) / std::max(1.0f, hi - lo), 0.0f, 1.0f);
                const auto res = ccPickup_.begin(y, curNorm, cardR.y + 16.0f, cardR.bottom() - 16.0f, true,
                                                 host_->touchPickupMode(), host_->state().shift);
                if (res.valueChanged)
                {
                    const float nv = std::round(lo + res.value01 * (hi - lo));
                    setValue(*host_, valueKey(i), nv);
                    publishCcOverlay(i, x, y, nv, res);
                }
                return true;
            }
        }
        return false;
    }

    void stripColumn(int column0, ParamColumnModel& c) const override
    {
        if (c.spec == nullptr || column0 < 0 || column0 >= kCards)
            return;
        if (! activeOf(column0))
            c.inactive = true; // UID-803: text-3, still editable
    }
    bool stripTurn(int column0, const ColumnSpec&, int detents, bool) override
    {
        if (! host_->state().shift || column0 < 0 || column0 >= kCards)
            return false; // the value: the shell's default write
        const auto id = numbers()[static_cast<std::size_t>(column0)];
        if (id.empty())
            return true;
        setValue(*host_, id, static_cast<float>(std::clamp(ccOf(column0) + detents, 0, 127)));
        return true;
    }

private:
    const std::array<std::string_view, kCards>& numbers() const noexcept { return page_ == 1 ? kCc1Num : kCc2Num; }
    const std::array<std::string_view, kCards>& actives() const noexcept { return page_ == 1 ? kCc1Act : kCc2Act; }
    std::string_view valueKey(int i) const noexcept
    {
        return (page_ == 1 ? kCc1Strip : kCc2Strip).columns[static_cast<std::size_t>(std::clamp(i, 0, kCards - 1))];
    }
    void valueRange(int i, float& lo, float& hi) const noexcept
    {
        if (const auto* sp = host_->values().spec(valueKey(i)); sp != nullptr && sp->maxValue > sp->minValue)
        {
            lo = sp->minValue;
            hi = sp->maxValue;
            return;
        }
        if (page_ == 1 && i == 0)
        {
            lo = -8192.0f;
            hi = 8191.0f;
            return;
        }
        lo = 0.0f;
        hi = 127.0f;
    }
    void publishCcOverlay(int i, float x, float y, float val, const touch::PickupResult& res) const
    {
        touch::TouchOverlayState ov{};
        ov.active = true;
        ov.fingerX = x;
        ov.fingerY = y;
        ov.phase = res.phase;
        ov.ghostValue01 = ccPickup_.startValue01();
        ov.catchDir = ccPickup_.catchDirection();
        ov.targetRect = dragCardRect_;
        const int cc = ccOf(i);
        std::string_view n1{}, n2{};
        CcCard::nameOf(cc, n1, n2);
        char lbl[32]{}, valBuf[24]{};
        if (cc >= 0)
            std::snprintf(lbl, sizeof lbl, "CC#%d %.*s", cc & 127, static_cast<int>(n1.size()), n1.data());
        else if (! n2.empty())
            std::snprintf(lbl, sizeof lbl, "%.*s %.*s", static_cast<int>(n1.size()), n1.data(),
                          static_cast<int>(n2.size()), n2.data());
        else
            std::snprintf(lbl, sizeof lbl, "%.*s", static_cast<int>(n1.size()), n1.data());
        std::snprintf(valBuf, sizeof valBuf, "%d", static_cast<int>(std::lround(val)));
        ov.setText(lbl, valBuf);
        host_->setTouchOverlay(ov);
    }
    void toggleActive(int i)
    {
        setValue(*host_, actives()[static_cast<std::size_t>(i)], activeOf(i) ? 0.0f : 1.0f);
    }
    void ccList(int i)
    {
        const auto id = numbers()[static_cast<std::size_t>(i)];
        if (id.empty())
            return; // Pitch Bend / After Touch have no number
        host_->open(id); // the CC NUMBER list over the card's number parameter: "CC #n <name>" 0–127, current ✓
    }

    ScreenHost* host_;
    int page_;
    int focus_ = 0;
    int dragCard_ = -1;
    bool wasFocused_ = false;
    RectF dragCardRect_{};
    touch::TouchPickup1D ccPickup_{};
    mutable bool bound_ = false;
};

std::unique_ptr<Widget> makeNote(const ScreenSpec&, const BodyArgs& a)
{
    return std::make_unique<MidiNoteBody>(a);
}
std::unique_ptr<Widget> makeCc(const ScreenSpec& s, const BodyArgs& a)
{
    return std::make_unique<MidiCcBody>(a, s.id == "track.cc2" ? 2 : 1);
}
} // namespace

void registerMidiTrack(ScreenRegistry& screens, BodyRegistry& bodies)
{
    bodies.add("PianoKeyboard", &makeNote);
    bodies.add("CcCards", &makeCc);
    screens.add(ScreenSpec {.id = "track.note",
                            .title = "MIDI NOTE",
                            .parent = "track.menu",
                            .body = BodyTemplate::Full,
                            .contextBar = ContextBarKind::TrackContext,
                            .rail = {},
                            .bodyComponent = "PianoKeyboard",
                            .strip = {"NOTE", {}}});
    screens.add(ScreenSpec {.id = "track.cc1",
                            .title = "MIDI CC1",
                            .parent = "track.menu",
                            .body = BodyTemplate::Full,
                            .contextBar = ContextBarKind::TrackContext,
                            .rail = {},
                            .bodyComponent = "CcCards",
                            .strip = kCc1Strip,
                            .modal = true});
    screens.add(ScreenSpec {.id = "track.cc2",
                            .title = "MIDI CC2",
                            .parent = "track.menu",
                            .body = BodyTemplate::Full,
                            .contextBar = ContextBarKind::TrackContext,
                            .rail = {},
                            .bodyComponent = "CcCards",
                            .strip = kCc2Strip,
                            .modal = true});
}
} // namespace gui::screens
