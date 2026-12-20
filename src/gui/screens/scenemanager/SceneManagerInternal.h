#pragma once

// SCENE MANAGER (07-ui-design/screens/scene-manager.md; UI-280, UI-284…288, UID-600…612). Template rail+content,
// context bar menu with the SCENE | PATTERN item lit (the shell does that for the id `sceneManager`; a tap on it
// closes the screen, UID-612). One screen whose rail items PATTERN · SEQ. · TRACK are the shell's (RailOwner: the
// body draws them as RailTabs and switches the tab; slot 4 stays free); the selected tab, the clipboard and INCLUDE
// SEQUENCE are remembered for the session.
//   PATTERN: 16 SceneKeys of the scenes over 16 of the focused scene's patterns; two-level selection (turn over scenes,
//     push into the patterns, turn and push to commit; tap = focus, tap again = enter / commit, UID-603); the commit
//     posts `scene.queue` (scene × 16 + pattern) — queued to the switch boundary while playing (pending key blinking
//     at 2 Hz from the PlayheadFeed until the engine switches), immediate when stopped. Closing before a commit
//     changes nothing. COPY / PASTE / DELETE act on the focused scene or pattern (PASTE disabled for an empty clipboard
//     or the other kind, UI-286; the copied key carries the copy glyph); deleting a scene or the playing pattern asks
//     (UI-287); results are toasts (UID-611). SCENE BPM (its own popup through ScreenHost::showPopup: set, OFF, USE
//     CURRENT) and FILE (EXPORT / IMPORT SCENE, P2: disabled).
//     Strip `SCENE nn`: NAME (turning opens the name dialog) and COLOR of the focused scene (UID-609).
//   SEQ.: a read-only four-bar overview of one pattern for all 16 tracks (cached geometry, rebuilt on change), a
//     selection rectangle (track row or ALL × BAR LENGTH from the start bar; a tap on a ruler bar or a drag over the
//     rows moves the start) that COPY / PASTE / DELETE use; strip SCENE No., PATTERN No., TRACK, TRACK No., BAR LENGTH
//     (UI state).
//   TRACK: 2 × 8 scene keys and a 4 × 4 track map in pad order; a tap (or a pad) chooses the track; COPY / PASTE /
//     DELETE disabled until one is chosen; INCLUDE SEQUENCE toggle; strip TRACK (CURRENT / ALL).
// v2: the project data (names, content, pattern lengths, trigger steps, the queued switch) comes from the
// "sceneManager" view (SceneManagerView.h); scene colour and scene BPM are the scene.colour / scene.bpm parameters of
// the focused scene; the switch, COPY / PASTE / DELETE (and SHIFT + PASTE = swap) are UiCommands (Commands.md) the
// domain applies through the session's one clipboard, one undo step each; the local Clipboard keeps only what the
// buttons and marks show. NAME / COLOR are StripOwner columns of the focused scene. Interim: BACK always closes the
// screen (the shell handles BACK before the body, so "BACK from the pattern row returns to the scene row" needs a
// shell hook).
#include "gui/screens/scenemanager/SceneManagerColumns.h"
#include "gui/screens/scenemanager/SceneManagerView.h"

#include "gui/core/Layout.h"
#include "gui/core/Owners.h"
#include "gui/core/Popup.h"
#include "gui/core/ScreenHost.h"
#include "gui/core/Touch.h"
#include "gui/core/UiState.h"
#include "gui/screens/Screens.h"
#include "gui/screens/TrackInfo.h"
#include "gui/theme/Draw.h"
#include "gui/theme/Glyphs.h"
#include "gui/widgets/Button.h"
#include "gui/widgets/SceneKey.h"

#include "base/Limits.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace gui::screens
{
namespace scene_manager_detail
{
namespace tk = ::gui::tokens;
namespace L = layout;
using Kind = hal::ControlEvent::Kind;
constexpr int kLastScene = base::kScenes - 1, kLastPattern = base::kPatterns - 1;
constexpr int kStepsPerBar = 16; // lint-ok: steps per bar (4 beats of 4 steps), not a track count
constexpr int kNameColumn = 4, kColourColumn = 5; // strip columns of NAME / COLOR on the PATTERN tab

// --- descriptors ------------------------------------------------------------------------------------------------
constexpr std::string_view kSceneTabs[] = {"SCENE 01", "SCENE 02", "SCENE 03", "SCENE 04", "SCENE 05", "SCENE 06",
                                             "SCENE 07", "SCENE 08", "SCENE 09", "SCENE 10", "SCENE 11", "SCENE 12",
                                             "SCENE 13", "SCENE 14", "SCENE 15", "SCENE 16"};
constexpr StripSpec patternStrip(int i) noexcept
{
    return {kSceneTabs[i], {"", "", "", "", "scene.name", "scene.colour"}, 0};
}
constexpr StripSpec kPatternStrips[] = {patternStrip(0),  patternStrip(1),  patternStrip(2),  patternStrip(3),
                                          patternStrip(4),  patternStrip(5),  patternStrip(6),  patternStrip(7),
                                          patternStrip(8),  patternStrip(9),  patternStrip(10), patternStrip(11),
                                          patternStrip(12), patternStrip(13), patternStrip(14), patternStrip(15)};
constexpr StripSpec kSeqStrip{"SEQ.",
                              {"sceneManager.seq.scene", "sceneManager.seq.pattern", "sceneManager.seq.trackMode",
                               "sceneManager.seq.track", "sceneManager.seq.barLength", ""},
                              0};
constexpr StripSpec kTrackStrip{"TRACK", {"sceneManager.track.mode", "", "", "", "", ""}, 0};

// --- geometry (scene-manager.md "Layout") --------------------------------------------------------------------------
constexpr RectF kTab(int i) noexcept // the rail's items
{
    return layout::railItem(i);
}
constexpr float kActionY = layout::contentBottom - 80; // the action row on the content bottom (y 552)
constexpr RectF kCopy{224, kActionY, 192, 80}, kPaste{432, kActionY, 192, 80}, kDelete{640, kActionY, 192, 80},
    kSlot4{864, kActionY, 192, 80}, kSlot5{1072, kActionY, 192, 80};
constexpr RectF patternKey(int row, int n) noexcept // row 0 scenes, 1 patterns; n 1–16
{
    return {236 + 64 * static_cast<float>(n - 1), row == 0 ? 184.0f : 320.0f, 56, 88};
}
constexpr RectF trackTabScene(int n) noexcept
{
    const int col = (n - 1) % 8;
    const int row = (n - 1) / 8;
    return {224 + 64 * static_cast<float>(col), 328 + 88 * static_cast<float>(row), 56, 80};
}
constexpr RectF trackCell(int t) noexcept // pad order: 13–16 on top
{
    const int col = (t - 1) % 4;
    const int row = 3 - (t - 1) / 4;
    return {744 + 132 * static_cast<float>(col), 184 + 80 * static_cast<float>(row), 124, 72};
}
constexpr float kGx = 288, kStepW = 15, kRowY0 = 212, kRowH = 18;
constexpr const char* kNumbers[] = {"1", "2",  "3",  "4",  "5",  "6",  "7",  "8",
                                    "9", "10", "11", "12", "13", "14", "15", "16"};
constexpr const char* kBeatLabels[] = {"1.1", "1.2", "1.3", "1.4", "2.1", "2.2", "2.3", "2.4",
                                         "3.1", "3.2", "3.3", "3.4", "4.1", "4.2", "4.3", "4.4"};
constexpr RailItemSpec kTabs[] = {{RailItemSpec::Kind::Button, "PATTERN"},
                                  {RailItemSpec::Kind::Button, "SEQ."},
                                  {RailItemSpec::Kind::Button, "TRACK"}};

// --- session state (remembered while the app runs, UID-600 "remembered per project session") ----------------------
using Clipboard = gui::UiSessionMemory::Clipboard;

inline void toast(ScreenHost& shell, std::string_view text)
{
    ToastRequest t;
    t.text.assign(text);
    shell.showToast(std::move(t));
}

inline std::uint16_t sceneScope(int scene0) noexcept
{
    return static_cast<std::uint16_t>((scene0 & kLastScene) << 4); // the scene bits of a ParamSource scope
}
// The scene's colour index 0–15: scene.colour, its default (-1) = the scene's own number.
inline int sceneColourIndex(ScreenHost& host, int scene0)
{
    const float c = host.values().spec("scene.colour") != nullptr ? host.values().get("scene.colour", sceneScope(scene0))
                                                                  : -1.0f;
    return c < 0 ? (scene0 & kLastScene) : static_cast<int>(std::lround(c)) & kLastScene;
}
inline std::uint32_t sceneColour(ScreenHost& host, int scene0)
{
    return theme::trackColour(sceneColourIndex(host, scene0) + 1);
}

// SCENE BPM popup (scene-manager.md "Popups"): a Message-sized panel 640 × 320, centred: the value in `display`
// (`124.0`, or `---` for no scene BPM) with the stepper's + / − marks, the rotary ±1 BPM (SHIFT ±0.1, SYN-002), a
// vertical drag on the value turns it (8 lpx per detent); OFF clears the field, USE CURRENT takes the project tempo,
// OK (primary, also push) commits, CANCEL / BACK close without a change.
class SceneBpmPopup final : public PopupWidget
{
public:
    static constexpr RectF kPanel{320, 224, 640, 320};
    using Commit = std::function<void(std::optional<double>)>;
    SceneBpmPopup(std::optional<double> bpm, double current, Commit commit)
        : PopupWidget(PopupSpec::Kind::Modal), value_(bpm), current_(current), commit_(std::move(commit))
    {
    }
    RectF bounds() const noexcept override { return place(kPanel); }
    std::optional<double> value() const noexcept { return value_; }

    void build(DrawList& dl, const UiContext& ctx) const override
    {
        const auto& p = ctx.palette;
        const auto b = bounds();
        draw::panel(dl, p, b);
        draw::titleBand(dl, p, b, 48, "SCENE BPM", true, true, true);
        const RectF field = valueRect();
        dl.fill(field, p.surface2, tk::radiusM);
        if (value_)
            text_.format("%.1f", *value_);
        else
            text_.set("---");
        dl.text(field.x + field.w / 2, field.y + field.h / 2, Align::Centre, TextStyleId::Display,
                value_ ? p.text1 : p.text2, text_.view());
        dl.text(field.x + field.w - 32, field.y + 24, Align::Centre, TextStyleId::Title, p.text2, "+");
        dl.text(field.x + field.w - 32, field.y + field.h - 24, Align::Centre, TextStyleId::Title, p.text2,
                "\xE2\x88\x92");
        draw::focusRing(dl, p, field, tk::radiusM); // the value has the focus (default focus)
        static constexpr std::string_view labels[4] = {"OFF", "USE CURRENT", "CANCEL", "OK"};
        for (int i = 0; i < 4; ++i)
            Button::draw(dl, ctx, button(i),
                         {labels[i], i == 3 ? ButtonStyle::Primary : ButtonStyle::Plain, false, pressed_ == i});
    }

    bool handle(const hal::ControlEvent& e, UiContext&) override
    {
        const bool fine = state != nullptr && state->shift;
        if (e.control == hal::Control::Selector && e.kind == hal::ControlEvent::Kind::Turn)
        {
            step(e.value, fine);
            return true;
        }
        if (e.control == hal::Control::SelectorPush && e.kind == hal::ControlEvent::Kind::Press)
        {
            finish(3);
            return true;
        }
        if (e.control == hal::Control::Back && e.kind == hal::ControlEvent::Kind::Press)
        {
            cancel();
            return true;
        }
        if (! touch::isTouch(e))
            return false;
        const float x = touch::x(e), y = touch::y(e);
        if (e.value == touch::kDrag && dragging_) // a vertical drag on the value turns it
        {
            const int detents = static_cast<int>((dragY_ - y) / (8 * touch::kToCanvas));
            if (detents != 0)
            {
                step(detents, fine);
                dragY_ -= static_cast<float>(detents) * 8 * touch::kToCanvas;
            }
            return true;
        }
        if (e.value == touch::kUp)
        {
            dragging_ = false;
            pressed_ = -1;
            return true;
        }
        if (e.value != touch::kDown)
            return true;
        const auto b = bounds();
        if (y < b.y + 48 && x >= b.x + b.w - 56)
        {
            cancel(); // ✕
            return true;
        }
        const RectF field = valueRect();
        if (contains(field, x, y))
        {
            if (x >= field.x + field.w - 64) // the stepper's + / − halves
                step(y < field.y + field.h / 2 ? 1 : -1, fine);
            dragging_ = true;
            dragY_ = y;
            return true;
        }
        for (int i = 0; i < 4; ++i)
            if (contains(button(i), x, y))
            {
                pressed_ = i;
                finish(i);
            }
        return true; // a tap outside: ignored (modal)
    }

private:
    RectF valueRect() const noexcept
    {
        const auto b = bounds();
        return {b.x + 24, b.y + 72, b.w - 48, 144};
    }
    RectF button(int i) const noexcept
    {
        const auto b = bounds();
        const float w = (b.w - 48 - 3 * 8) / 4;
        return {b.x + 24 + (w + 8) * static_cast<float>(i), b.y + b.h - 72, w, 48};
    }
    void step(int detents, bool fine)
    {
        const double base = value_ ? *value_ : current_;
        const double v = std::clamp(base + detents * (fine ? 0.1 : 1.0), 20.0, 300.0);
        value_ = std::round(v * 10.0) / 10.0;
    }
    void finish(int i)
    {
        switch (i)
        {
        case 0:
            value_.reset(); // OFF
            return;
        case 1:
            value_ = std::round(current_ * 10.0) / 10.0; // USE CURRENT
            return;
        case 2:
            cancel();
            return;
        default:
            closed = true;
            if (commit_)
                commit_(value_);
            return;
        }
    }

    std::optional<double> value_;
    double current_;
    Commit commit_;
    int pressed_ = -1;
    bool dragging_ = false;
    float dragY_ = 0;
    mutable FixedText<12> text_;
};

class SceneManagerBody final : public Widget, public RailOwner, public StripOwner
{
public:
public:
    using Memory = gui::UiSessionMemory::SceneManager;
    Memory& memory() const noexcept;
explicit SceneManagerBody(const BodyArgs& a);
~SceneManagerBody() override;
RectF bounds() const noexcept override;
void build(DrawList& dl, const UiContext& ctx) const override;
bool dirty(double) const override;
bool handle(const hal::ControlEvent& e, UiContext&) override;
private:
    
    const SceneManagerView* view() const;
const SceneSlot* slot(int scene0) const;
const ScenePattern* patternOf(int scene0, int pattern0) const;
int patternLength(int scene0, int pattern0) const;
bool sceneHasContent(int scene0) const;
bool patternHasContent(int scene0, int pattern0) const;
bool trackHasTriggers(int scene0, int pattern0, int track0) const;
std::string_view sceneName(int scene0) const;
std::uint32_t revision() const;
std::pair<int, int> pending() const;
bool queued() const;
std::array<bool, 3> buttons() const;
void apply(const UiCommand& c, std::string_view text);
float param(std::string_view id) const;
void setParam(std::string_view id, float v);
static int at(int scene0, int pattern0) noexcept;
int seqScene() const;
int seqPattern() const;
bool seqAll() const;
int seqTrack() const;
int seqBars() const;
std::pair<int, int> seqSelection() const;
void sync();
void stripColumn(int column0, ParamColumnModel& c) const override;
bool stripTurn(int column0, const ColumnSpec&, int detents, bool) override;
void setTab(int t);
void enter();
void commit(int scene, int pattern);
void copy();
void paste();
void remove();
void confirm(std::string_view title, std::string_view line, std::string_view action, std::function<void()> run);
void sceneBpm();
bool railActivate(int index, const RailItemSpec&, float, float) override;
bool railDraw(int index, const RailItemSpec& item, const RailItemState& st, DrawList& dl,
                  const UiContext& ctx) const override;
bool railFocusEnter(int) override;
void file();
void askName();
bool tap(float x, float y);
void caption(DrawList& dl, const UiContext& ctx, float x, float y, float w, std::string_view text) const;
void drawButtons(DrawList& dl, const UiContext& ctx) const;
bool blinkOn(double nowMs) const;
SceneKeyModel sceneKeyModel(int n, double nowMs, bool trackTab) const;
SceneKeyModel patternKeyModel(int n, double nowMs) const;
void drawPatternTab(DrawList& dl, const UiContext& ctx) const;
struct Hit{
        RectF r;
        std::uint8_t track;
    }
;
    void rebuildOverview() const;
void drawSeqTab(DrawList& dl, const UiContext& ctx) const;
void trackContent();
bool trackHasContent(int track0) const;
void drawTrackTab(DrawList& dl, const UiContext& ctx) const;
ScreenHost* shell_;
    UiState* state_;
    int level_ = 0;
    int focusScene_ = 1, focusPattern_ = 1;
    int chosenTrack_ = 0;
    int seqStartBar_ = 0;
    bool draggingSelection_ = false;
    std::pair<int, int> pending_{0, 0}
;
    const StripSpec* boundStrip_ = nullptr;
    std::uint16_t trackMask_ = 0;
    unsigned overviewRevision_ = 0;
    mutable unsigned overviewKey_ = ~0u;
    mutable std::vector<Hit> hits_;
    mutable FixedText<96> info1_, info2_, line_;
    mutable FixedText<12> bpm_, colourText_;
};
} // namespace scene_manager_detail
} // namespace gui::screens
