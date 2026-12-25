// ARRANGER (07-ui-design/screens/arranger.md, UID-575…583; UI-300…306; ARR-001…012; v1
// ui/screens/arranger/ArrangerScreen.cpp). Template rail+content+meter, context bar menu (ARRANGER lit): rail
// ARRANGEMENT (toggle on project.playArrangement, `play` LED) · COPY · PASTE · DELETE, the arrangement DataTable
// (No., POSITION, LENGTH, SCENE swatch, PATTERN dot, REPEAT, BPM; END OF ARRANGEMENT always last), the MASTER meter.
// The rows come from the "arranger" view (ArrangerView.h); every edit is a UiCommand (Commands.md), one undo step.
//   - Rotary: the focus row (no wrap); up from row 1 hands the focus to the rail, past the rail's last item it returns
//     to row 1. SHIFT + turn moves the focused row (ARR-003).
//   - Push: insert the current scene/pattern before the focused row (UI-303); SHIFT + push with ARRANGEMENT on: start
//     the song from the focused row (UI-305; RailOwner::ownsShiftPush).
//   - Knobs 1–4 (arrangement.row.*, ArrangerColumns.h) show and edit the focused row (UI-301, StripOwner); on END OF
//     ARRANGEMENT they show `–` and the first turn appends a row (UI-302). Knobs 5–6 HEADPHONES / MASTER. The strip
//     tab reads `ROW nnn` / `END`.
//   - COPY (SHIFT: duplicate), PASTE (before the focused row), DELETE (a Toast; SHIFT + DELETE asks first, UID-582);
//     ext.copy / ext.paste / ext.clear / ext.undo / ext.redo do the same on this screen.
//   - Playing: ▶ + play bar on the playing row, its REPEAT cell `remaining / repeats` in `play` (UID-579); the view
//     follows the playing row unless the focus moved in the last 4 s (UID-583); SCENE | PATTERN greyed (ARR-007).
#include "gui/screens/arranger/ArrangerColumns.h"
#include "gui/screens/arranger/ArrangerView.h"

#include "gui/core/Layout.h"
#include "gui/core/Owners.h"
#include "gui/core/Touch.h"
#include "gui/core/TouchGesture.h"
#include "gui/core/UiState.h"
#include "gui/screens/Screens.h"
#include "gui/theme/Draw.h"
#include "gui/widgets/DataTable.h"
#include "gui/widgets/ListPopup.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdio>
#include <memory>
#include <string>

namespace gui::screens
{
namespace
{
namespace tk = ::gui::tokens;
namespace L = layout;
using Kind = hal::ControlEvent::Kind;

class RackMaskPopup final : public PopupWidget
{
public:
    RackMaskPopup(ListRequest req, std::uint16_t rawMask, std::uint16_t effMask)
        : PopupWidget(PopupSpec::Kind::List), inner_(std::move(req)), raw_(rawMask), eff_(effMask)
    {
    }
    RectF bounds() const noexcept override
    {
        sync();
        return inner_.bounds();
    }
    std::string_view stripTitle() const override { return inner_.stripTitle(); }
    void build(DrawList& dl, const UiContext& ctx) const override
    {
        sync();
        inner_.build(dl, ctx);
        const auto b = inner_.bounds();
        const int first = inner_.firstVisibleRow();
        const int n = std::min(inner_.rowCount() - first, L::listVisibleRows);
        for (int i = 0; i < n; ++i)
        {
            const int r = first + i;
            const bool active = r == 0
                                    ? (raw_ == 0xFFFFu)
                                    : (r == 1 ? (raw_ == 0u) : (r < 2 + base::kRacks && ((eff_ >> (r - 2)) & 1u) != 0));
            const std::string_view status = r < 2 ? (active ? "ON" : "") : (active ? "ON" : "OFF");
            if (! status.empty())
                dl.text(b.x + b.w * 0.5f, b.y + L::popupTitleH + L::rowH * (static_cast<float>(i) + 0.5f), Align::Left,
                        TextStyleId::Body, active ? ctx.palette.accent : ctx.palette.text2, status);
        }
    }
    bool handle(const hal::ControlEvent& e, UiContext& ctx) override
    {
        sync();
        const bool u = inner_.handle(e, ctx);
        closed = inner_.closed;
        return u;
    }
    bool textKey(TextKey k) override
    {
        sync();
        const bool u = inner_.textKey(k);
        closed = inner_.closed;
        return u;
    }
    bool text(std::string_view s) override
    {
        sync();
        const bool u = inner_.text(s);
        closed = inner_.closed;
        return u;
    }
    void cancel() override
    {
        sync();
        inner_.cancel();
        closed = inner_.closed;
    }

private:
    void sync() const noexcept
    {
        inner_.state = state;
        inner_.host = host;
        inner_.dx = dx;
        inner_.dy = dy;
    }
    mutable ListPopup inner_;
    std::uint16_t raw_ = 0, eff_ = 0;
};

constexpr DataColumn kColumns[] = {
    {0, 80, "NO.", {}},     {80, 152, "POSITION", "BAR.STEP"}, {232, 152, "LENGTH", "BAR.STEP"},
    {384, 136, "RACK", {}}, {520, 136, "PATTERN", {}},         {656, 136, "REPEAT", {}},
    {792, 144, "BPM", {}}};
constexpr bool checkArrangerColumnsOnGrid() noexcept
{
    for (const auto& c : kColumns)
        if (! L::onGrid(c.x) || ! L::onGrid(c.w))
            return false;
    return L::onGrid(RectF{224, L::contentTop, 936, L::contentH}) &&
           L::insideTemplate(BodyTemplate::RailContentMeter, RectF{224, L::contentTop, 936, L::contentH});
}
static_assert(checkArrangerColumnsOnGrid(), "Arranger columns must lie on 4 lpx grid");
constexpr double kFollowAfterMs = 4000; // UID-583
constexpr int kRailPlay = 0, kRailCopy = 1, kRailPaste = 2, kRailDelete = 3;
constexpr int kMaxRepeats = 99;
constexpr std::size_t kCells = std::size(kColumns), kBpmCell = kCells - 1; // the BPM column is the last
constexpr int kLast = base::kTracks - 1;                                   // scene / pattern indices 0–15
enum Field : int
{
    Scene = 0,
    Pattern,
    Repeat,
    Bpm
};

// The knob columns (v1 core/params/catalogue/arrangement.cpp).
int formatOneBased(const void*, float v, char* buf, int n) noexcept
{
    return std::snprintf(buf, static_cast<std::size_t>(n > 0 ? n : 0), "%d", static_cast<int>(v + 0.5f) + 1);
}
int formatRowBpm(const void*, float v, char* buf, int n) noexcept
{
    return v < 20.0f ? std::snprintf(buf, static_cast<std::size_t>(n > 0 ? n : 0), "--")
                     : std::snprintf(buf, static_cast<std::size_t>(n > 0 ? n : 0), "%.1f", static_cast<double>(v));
}
int formatInt(const void*, float v, char* buf, int n) noexcept
{
    return std::snprintf(buf, static_cast<std::size_t>(n > 0 ? n : 0), "%ld", std::lround(v));
}
int formatRowRackMask(const void*, float v, char* buf, int n) noexcept
{
    const auto mask = static_cast<std::uint16_t>(std::clamp(std::lround(v), 0L, 65535L));
    return static_cast<int>(formatRackMask(mask, buf, n).size());
}
constexpr ColumnSpec column(std::string_view label, ColumnSpec::Kind kind, float lo, float hi, float coarse, float fine,
                            int (*format)(const void*, float, char*, int) noexcept) noexcept
{
    ColumnSpec c;
    c.label = label;
    c.kind = kind;
    c.minValue = lo;
    c.maxValue = hi;
    c.coarseStep = coarse;
    c.fineStep = fine;
    c.format = format;
    return c;
}
struct RowColumn
{
    std::string_view key;
    ColumnSpec spec;
    float defaultValue;
};
const RowColumn kRowColumns[] = {
    {"arrangement.row.scene", column("RACK", ColumnSpec::Kind::Integer, 0, 15, 1, 1, &formatOneBased), 0},
    {"arrangement.row.pattern", column("PATTERN", ColumnSpec::Kind::Integer, 0, 15, 1, 1, &formatOneBased), 0},
    {"arrangement.row.repeat", column("REPEAT", ColumnSpec::Kind::Integer, 1, 99, 1, 1, &formatInt), 1},
    {"arrangement.row.bpm", column("BPM", ColumnSpec::Kind::Continuous, 0, 300, 1, 0.1f, &formatRowBpm), 0},
    {"arrangement.row.rackMask", column("RACKS", ColumnSpec::Kind::Integer, 0, 65535, 1, 1, &formatRowRackMask), 0},
};

// remembered focus lives in UiSessionMemory (per UiState).

class ArrangerBody final : public Widget, public RailOwner, public StripOwner
{
public:
    explicit ArrangerBody(const BodyArgs& a) : host_(a.host)
    {
        if (host_ != nullptr)
            focus_ = host_->state().sessionMemory.arrangerFocus;
    }
    ~ArrangerBody() override
    {
        if (host_ != nullptr)
            host_->state().sessionMemory.arrangerFocus = focus_;
    }
    RectF bounds() const noexcept override { return {224, L::contentTop, 936, L::contentH}; }

    DataTableModel model(double nowMs) const
    {
        DataTableModel m;
        m.columns = kColumns;
        m.rows = rowCount();
        m.terminal = true;
        m.terminalText = "END OF ARRANGEMENT";
        focus_ = std::clamp(focus_, 0, m.rows);
        m.focused = focus_;
        m.playing = playingRow();
        first_ = std::clamp(first_, 0, std::max(0, DataTable::count(m) - m.visible));
        if (m.playing >= 0 && nowMs - focusMovedMs_ > kFollowAfterMs)
        {
            manualScroll_ = false;
            first_ = DataTable::scrollFor(m.playing, first_, DataTable::count(m), m.visible);
        }
        else if (! manualScroll_)
            first_ = DataTable::scrollFor(focus_, first_, DataTable::count(m), m.visible);
        m.first = first_;
        return m;
    }

    void build(DrawList& dl, const UiContext& ctx) const override
    {
        const auto& pal = ctx.palette;
        const auto m = model(ctx.nowMs);
        rebindTab(m.rows);
        if (host_ != nullptr)
            host_->state().sceneLocked = m.playing >= 0; // ARR-007
        DataTable::drawFrame(dl, ctx, m);
        const auto sections = rows();
        long start16 = 0;
        for (int r = 0; r < m.first && r < m.rows; ++r)
            start16 += sections[static_cast<std::size_t>(r)].length16;
        const int last = std::min(DataTable::count(m), m.first + m.visible);
        for (int r = m.first; r < last; ++r)
        {
            const auto rr = DataTable::drawRow(dl, ctx, m, r);
            if (r == m.rows)
            {
                DataTable::drawTerminal(dl, ctx, m, rr);
                continue;
            }
            const auto& sec = sections[static_cast<std::size_t>(r)];
            const bool strong = r == m.focused;
            const auto len = sec.length16;
            auto& t = cells_;
            t[0].format("%03d", r + 1);
            DataTable::cell(dl, m, pal, rr, 0, t[0].view(), 0, strong, 6);
            t[1].format("%03d.%02d", static_cast<int>(start16 / 16) + 1, static_cast<int>(start16 % 16) + 1);
            DataTable::cell(dl, m, pal, rr, 1, t[1].view(), 0, strong);
            t[2].format("%03d.%02d", static_cast<int>(len / 16), static_cast<int>(len % 16));
            DataTable::cell(dl, m, pal, rr, 2, t[2].view(), 0, strong);
            const auto singleColIdx = [&]() -> int
            {
                if (sec.rackMask != 0 && std::popcount(sec.rackMask) == 1)
                    return std::countr_zero(sec.rackMask) & kLast;
                return sec.scene & kLast;
            }();
            const auto colour = theme::sceneColour(singleColIdx + 1);
            if (sec.rackMask == 0 && sec.scene < 0)
            {
                t[3].set("--");
                DataTable::cell(dl, m, pal, rr, 3, t[3].view(), pal.text2, strong);
            }
            else if (sec.rackMask == 0 || std::popcount(sec.rackMask) == 1)
            {
                dl.fill({rr.x + 418, rr.y + 12, 20, 20}, colour, tk::radiusXs);
                t[3].format("%02d", singleColIdx + 1);
                DataTable::cell(dl, m, pal, rr, 3, t[3].view(), 0, strong, 76, Align::Left);
            }
            else
            {
                char maskBuf[20];
                t[3].set(formatRackMask(sec.rackMask, maskBuf, sizeof maskBuf));
                DataTable::cell(dl, m, pal, rr, 3, t[3].view(), pal.accent, strong);
            }
            dl.fill({rr.x + 558, rr.y + 19, 6, 6}, colour, 3);
            t[4].format("%02d", (sec.pattern & kLast) + 1);
            DataTable::cell(dl, m, pal, rr, 4, t[4].view(), 0, strong, 4);
            const bool playing = r == m.playing;
            if (playing)
            {
                const auto* v = view(); // m.playing ≥ 0 only with a view
                t[5].format("%d / %d", std::clamp(v != nullptr ? v->remaining : 1, 1, sec.repeats), sec.repeats);
            }
            else
                t[5].format("%d", sec.repeats);
            DataTable::cell(dl, m, pal, rr, 5, t[5].view(), playing ? pal.play : 0, strong);
            if (sec.bpm >= 20.0f)
                t[kBpmCell].format("%.1f", static_cast<double>(sec.bpm));
            else
                t[kBpmCell].set("--");
            DataTable::cell(dl, m, pal, rr, 6, t[kBpmCell].view(), sec.bpm >= 20.0f ? 0 : pal.text2, strong);
            start16 += len;
        }
    }

    bool dirty(double) const override { return playingRow() >= 0; }

    bool handle(const hal::ControlEvent& e, UiContext& ctx) override
    {
        if (host_ == nullptr)
            return false;
        auto& state = host_->state();
        const int n = rowCount();
        if (e.control == hal::Control::Selector && e.kind == Kind::Turn)
        {
            manualScroll_ = false;
            if (state.shift && focus_ < n) // SHIFT + turn: move the focused row (ARR-003)
            {
                const int to = std::clamp(focus_ + e.value, 0, n - 1);
                if (to != focus_ && host_->command({"arranger.move", focus_, to}))
                    focus_ = to;
                moved(ctx.nowMs);
                return true;
            }
            const int f = focus_ + e.value;
            if (f < 0)
                return false; // up from row 1: the rail takes the focus (its last item)
            focus_ = std::min(f, n);
            moved(ctx.nowMs);
            return true;
        }
        if (e.kind != Kind::Press)
            return touch::isTouch(e) && touchAt(e, ctx);
        switch (e.control)
        {
        case hal::Control::SelectorPush:
            if (state.shift)
                startFromFocus();
            else if (host_->command({"arranger.insertCurrent", focus_}))
                ++focus_; // UI-303: the focus stays on the row it was on
            return true;
        case hal::Control::ExtCopy:
            copy();
            return true;
        case hal::Control::ExtPaste:
            paste();
            return true;
        case hal::Control::ExtClear:
            erase();
            return true;
        case hal::Control::ExtUndo:
            host_->command({"edit.undo"});
            return true;
        case hal::Control::ExtRedo:
            host_->command({"edit.redo"});
            return true;
        default:
            return false;
        }
    }

    // --- RailOwner ---------------------------------------------------------------------------------------------------
    bool railActivate(int index, const RailItemSpec&, float, float) override
    {
        if (host_ == nullptr)
            return true;
        switch (index)
        {
        case kRailPlay:
            if (host_->values().spec("project.playArrangement") != nullptr) // UI-300
                host_->values().set("project.playArrangement", 0, playArrangement() ? 0.0f : 1.0f);
            break;
        case kRailCopy:
            copy();
            break;
        case kRailPaste:
            paste();
            break;
        case kRailDelete:
            erase();
            break;
        default:
            break;
        }
        return true;
    }
    void railState(int index, const RailItemSpec&, RailItemState& st) const override
    {
        const int n = rowCount();
        const bool shift = host_ != nullptr && host_->state().shift;
        switch (index)
        {
        case kRailPlay:
            st.on = playArrangement();
            st.onColour = theme::palette(host_ == nullptr || host_->state().dark).play; // UID-581
            break;
        case kRailCopy:
        case kRailDelete:
            st.disabled = focus_ >= n && ! (index == kRailDelete && shift && n > 0);
            break;
        case kRailPaste:
        {
            const auto* v = view();
            st.disabled = v == nullptr || ! v->clipboardHasRow;
        }
        break;
        default:
            break;
        }
    }
    bool ownsShiftPush() const override { return playArrangement(); }
    bool railFocusEnter(int detents) override
    {
        manualScroll_ = false;
        focus_ = std::max(0, detents - 1); // past DELETE: row 1, then on
        focusMovedMs_ = lastNowMs_;
        return true;
    }

    // --- StripOwner --------------------------------------------------------------------------------------------------
    const ColumnSpec* stripSpec(std::string_view key) const override { return arrangerColumn(key); }
    void stripColumn(int column0, ParamColumnModel& c) const override
    {
        if (column0 < 0 || column0 > Bpm || c.spec == nullptr)
            return;
        const int n = rowCount();
        if (host_ != nullptr && host_->state().stepHeld > 0)
            c.disabled = true; // row values are not lockable
        c.stepped = column0 < Repeat;
        if (focus_ < 0 || focus_ >= n)
        {
            c.valueText = "\xE2\x80\x93"; // – : END OF ARRANGEMENT shows the captions only (UI-302)
            c.inactive = true;
            c.value = c.spec->minValue;
            return;
        }
        const float v = rowValue(focus_, column0);
        c.value = v;
        auto& t = strip_[static_cast<std::size_t>(column0)];
        switch (column0)
        {
        case Scene:
        case Pattern:
            t.format("%02d", static_cast<int>(std::lround(v)) + 1);
            break;
        case Repeat:
            t.format("%d", static_cast<int>(std::lround(v)));
            break;
        default:
            if (v >= 20.0f)
                t.format("%.1f", static_cast<double>(v));
            else
                t.set("--");
            break;
        }
        c.valueText = t.view();
    }
    bool stripTurn(int column0, const ColumnSpec& spec, int detents, bool fine) override
    {
        if (column0 < 0 || column0 > Bpm || host_ == nullptr)
            return false;
        if (host_->state().stepHeld > 0)
            return true;
        const bool end = focus_ < 0 || focus_ >= rowCount();
        const double now = end ? defaultOf(column0) : static_cast<double>(rowValue(focus_, column0));
        const double v = stepped(column0, now, detents, fine, spec);
        const int value = column0 == Bpm ? static_cast<int>(std::lround(v * 10.0)) : static_cast<int>(std::lround(v));
        if (end)
        {
            if (host_->command({"arranger.append", column0, value}))
                ++focus_; // the focus stays on END OF ARRANGEMENT
        }
        else
            host_->command({"arranger.edit", focus_, column0, value});
        return true;
    }

private:
    const ArrangerView* view() const noexcept
    {
        return host_ != nullptr ? host_->viewAs<ArrangerView>("arranger") : nullptr;
    }
    std::span<const ArrangerRow> rows() const noexcept
    {
        const auto* v = view();
        return v != nullptr ? v->rows : std::span<const ArrangerRow>{};
    }
    int rowCount() const noexcept { return static_cast<int>(rows().size()); }
    int playingRow() const noexcept
    {
        const auto* v = view();
        return v != nullptr && v->playing >= 0 && v->playing < rowCount() ? v->playing : -1;
    }
    bool playArrangement() const noexcept
    {
        return host_ != nullptr && host_->values().spec("project.playArrangement") != nullptr &&
               host_->values().get("project.playArrangement", 0) >= 0.5f;
    }
    float rowValue(int r, int field) const noexcept
    {
        const auto& s = rows()[static_cast<std::size_t>(r)];
        switch (field)
        {
        case Scene:
            return static_cast<float>(s.scene);
        case Pattern:
            return static_cast<float>(s.pattern);
        case Repeat:
            return static_cast<float>(s.repeats);
        default:
            return s.bpm;
        }
    }
    double defaultOf(int field) const noexcept
    {
        switch (field)
        {
        case Scene:
            return host_->state().scene - 1;
        case Pattern:
            return host_->state().pattern - 1;
        case Repeat:
            return 1;
        default:
            return 0;
        }
    }
    double stepped(int field, double now, int d, bool fine, const ColumnSpec& spec) const
    {
        switch (field)
        {
        case Scene:
        case Pattern:
            return std::clamp(now + d, 0.0, static_cast<double>(kLast));
        case Repeat:
            return std::clamp(now + d, 1.0, static_cast<double>(kMaxRepeats));
        default:
        {
            // "--" (below 20) turned up starts at the tempo in force; turned below 20 it becomes "--" (ARR-002).
            if (now < 20.0)
            {
                const double tempo = host_->values().spec("project.tempo") != nullptr
                                         ? static_cast<double>(host_->values().get("project.tempo", 0))
                                         : 120.0;
                return d > 0 ? std::clamp(std::round(tempo * 10.0) / 10.0, 20.0, 300.0) : 0.0;
            }
            const double step = static_cast<double>(fine ? spec.fineStep : spec.coarseStep);
            const double v = std::round((now + d * step) * 10.0) / 10.0;
            return v < 20.0 ? 0.0 : std::min(v, 300.0);
        }
        }
    }
    void rebindTab(int n) const
    {
        const int shown = focus_ >= n ? 0 : focus_ + 1;
        if (host_ == nullptr || shown == tabShown_)
            return;
        tabShown_ = shown;
        // Two strip specs whose tabs point at their own buffers: rebinding alternates between them, so the shell
        // (which keys its binding on the spec's address) takes the new tab text.
        auto& next = strips_[static_cast<std::size_t>(tabSlot_ ^= 1)];
        if (shown == 0)
            std::snprintf(next.text.data(), next.text.size(), "END");
        else
            std::snprintf(next.text.data(), next.text.size(), "ROW %03d", shown);
        next.spec = host_->current().strip;
        next.spec.tab = next.text.data();
        host_->bindStrip(&next.spec);
    }
    void moved(double nowMs)
    {
        focusMovedMs_ = nowMs;
        lastNowMs_ = nowMs;
    }
    void copy()
    {
        if (host_->state().shift) // SHIFT + COPY: duplicate the focused row directly after itself
        {
            host_->command({"arranger.duplicate", focus_});
            return;
        }
        if (focus_ < rowCount() && host_->command({"arranger.copy", focus_}))
            toast("Row copied");
    }
    void paste()
    {
        if (const auto* v = view(); v != nullptr && v->clipboardHasRow && host_->command({"arranger.paste", focus_}))
            ++focus_; // UI-304: always inserts before the focused row (the focus stays on that row)
    }
    void erase()
    {
        const int n = rowCount();
        if (host_->state().shift)
        {
            if (n == 0)
                return;
            MessageRequest req; // UID-582: clearing the whole arrangement asks first
            req.icon = glyph::Kind::Caution;
            req.title = "Clear arrangement";
            req.lines = {"Delete all " + std::to_string(n) + (n == 1 ? " row" : " rows") + " of the arrangement?"};
            req.buttons = {{"CANCEL", ButtonStyle::Plain}, {"DELETE ALL", ButtonStyle::Destructive}};
            req.defaultButton = 0;
            req.onResult = [h = host_](int b)
            {
                if (b == 1)
                    h->command({"arranger.clear"});
            };
            host_->showMessage(std::move(req));
            return;
        }
        if (focus_ >= n)
            return;
        const int number = focus_ + 1;
        if (host_->command({"arranger.delete", focus_})) // undoable (EDT-007): the Toast says so
            toast("Row " + std::to_string(number) + " deleted");
    }
    void startFromFocus()
    {
        if (! playArrangement() || focus_ >= rowCount())
            return;
        host_->command({"arranger.start", focus_}); // UI-305: the engine cues the row
    }
    void toast(std::string text)
    {
        ToastRequest t;
        t.text = std::move(text);
        host_->showToast(std::move(t));
    }
    bool touchAt(const hal::ControlEvent& e, UiContext& ctx)
    {
        const float tx = touch::x(e), ty = touch::y(e);
        if (! std::isfinite(tx) || ! std::isfinite(ty))
            return false;
        if (e.value == touch::kDown)
        {
            const auto m = model(ctx.nowMs);
            const int r = DataTable::rowAt(m, tx, ty);
            if (r < 0)
            {
                touchScroll_.cancel();
                touchRow_ = -1;
                return false;
            }
            touchScroll_.begin(ty, m.rowH);
            touchRow_ = r;
            touchDownX_ = tx;
            return true;
        }
        if (e.value == touch::kDrag)
        {
            if (! touchScroll_.active())
                return false;
            const auto m = model(ctx.nowMs);
            const auto sr = touchScroll_.move(ty, host_->state().shift);
            if (sr.dragging && sr.deltaRows != 0)
            {
                const int maxFirst = std::max(0, DataTable::count(m) - m.visible);
                first_ = std::clamp(first_ + sr.deltaRows, 0, maxFirst);
                manualScroll_ = true;
                moved(ctx.nowMs);
            }
            return true;
        }
        if (e.value == touch::kUp)
        {
            if (! touchScroll_.active())
                return false;
            const auto sr = touchScroll_.end();
            const int r = touchRow_;
            const float downX = touchDownX_;
            touchRow_ = -1;
            if (sr.wasCleanTap && r >= 0 && r <= rowCount())
            {
                manualScroll_ = false;
                const bool alreadyFocused = (r == focus_);
                focus_ = r; // a tap focuses the row (one level only)
                moved(ctx.nowMs);
                if (alreadyFocused && r < rowCount())
                {
                    const auto m = model(ctx.nowMs);
                    const float col3X0 = m.panel.x + kColumns[3].x;
                    const float col3X1 = col3X0 + kColumns[3].w;
                    if (downX >= col3X0 && downX < col3X1)
                        editRackMaskPopup(r);
                }
            }
            return true;
        }
        return false;
    }
    void editRackMaskPopup(int row)
    {
        if (host_ == nullptr || row < 0 || row >= rowCount())
            return;
        const auto& sec = rows()[static_cast<std::size_t>(row)];
        const std::uint16_t curMask =
            sec.rackMask != 0 ? sec.rackMask : static_cast<std::uint16_t>(1u << (sec.scene & kLast));
        ListRequest req;
        req.title = "ROW RACKS";
        req.items.reserve(static_cast<std::size_t>(base::kRacks + 2));
        req.chips.reserve(static_cast<std::size_t>(base::kRacks + 2));
        req.items.push_back({"ALL RACKS", {}, {}, -1});
        req.items.push_back({"SINGLE RACK", {}, {}, -2});
        req.chips.push_back({});
        req.chips.push_back({});
        static constexpr std::array<std::string_view, base::kRacks> kRackLabels{
            "R01", "R02", "R03", "R04", "R05", "R06", "R07", "R08",
            "R09", "R10", "R11", "R12", "R13", "R14", "R15", "R16"};
        for (int r = 0; r < base::kRacks; ++r)
        {
            const bool on = ((curMask >> r) & 1u) != 0;
            req.items.push_back({kRackLabels[static_cast<std::size_t>(r)], {}, {}, r});
            req.chips.push_back({r + 1, r + 1, ! on, ! on});
        }
        req.current = sec.rackMask == 0xFFFFu ? 0 : (sec.rackMask == 0 ? 1 : -1);
        req.onChoose = [this, row, curMask](int, const ListItem& it)
        {
            if (host_ == nullptr)
                return;
            std::uint16_t nextMask = curMask;
            if (it.value == -1)
                nextMask = 0xFFFFu;
            else if (it.value == -2)
                nextMask = 0u;
            else if (it.value >= 0 && it.value < base::kRacks)
                nextMask = static_cast<std::uint16_t>(curMask ^ (std::uint16_t{1} << it.value));
            host_->command({"arranger.setRackMask", row, static_cast<int>(nextMask)});
        };
        host_->showPopup(std::make_unique<RackMaskPopup>(std::move(req), sec.rackMask, curMask));
    }

    struct RowStrip
    {
        std::array<char, 20> text{};
        StripSpec spec{};
    };

    ScreenHost* host_;
    mutable int focus_ = 0, first_ = 0;
    mutable bool manualScroll_ = false;
    double focusMovedMs_ = -1e12, lastNowMs_ = 0;
    mutable std::array<FixedText<20>, kCells> cells_{};
    mutable std::array<FixedText<12>, 4> strip_{};
    mutable std::array<RowStrip, 2> strips_{};
    mutable int tabShown_ = -1, tabSlot_ = 0;
    touch::TouchScroll touchScroll_{};
    int touchRow_ = -1;
    float touchDownX_ = 0.0f;
};

std::unique_ptr<Widget> makeArranger(const ScreenSpec&, const BodyArgs& a)
{
    return std::make_unique<ArrangerBody>(a);
}

constexpr RailItemSpec kRail[] = {{RailItemSpec::Kind::Toggle, "ARRANGEMENT"},
                                  {RailItemSpec::Kind::Button, "COPY"},
                                  {RailItemSpec::Kind::Button, "PASTE"},
                                  {RailItemSpec::Kind::Button, "DELETE"}};
} // namespace

const ColumnSpec* arrangerColumn(std::string_view key) noexcept
{
    for (const auto& c : kRowColumns)
        if (c.key == key)
            return &c.spec;
    return nullptr;
}
float arrangerDefault(std::string_view key) noexcept
{
    for (const auto& c : kRowColumns)
        if (c.key == key)
            return c.defaultValue;
    return 0;
}
std::string_view formatRackMask(std::uint16_t mask, char* buf, int size) noexcept
{
    if (buf == nullptr || size <= 0)
        return {};
    int n = 0;
    const int pop = std::popcount(mask);
    if (pop == 0)
        n = std::snprintf(buf, static_cast<std::size_t>(size), "--");
    else if (mask == 0xFFFFu)
        n = std::snprintf(buf, static_cast<std::size_t>(size), "ALL");
    else
    {
        std::array<int, 3> first{};
        int found = 0;
        for (int r = 0; r < base::kRacks && found < 3; ++r)
            if (((mask >> r) & 1u) != 0)
                first[static_cast<std::size_t>(found++)] = r + 1;
        if (pop == 1)
            n = std::snprintf(buf, static_cast<std::size_t>(size), "R%02d", first[0]);
        else if (pop == 2)
            n = std::snprintf(buf, static_cast<std::size_t>(size), "R%02d+R%02d", first[0], first[1]);
        else if (pop == 3)
            n = std::snprintf(buf, static_cast<std::size_t>(size), "R%02d+R%02d+R%02d", first[0], first[1], first[2]);
        else
            n = std::snprintf(buf, static_cast<std::size_t>(size), "R%02d+R%02d+%d", first[0], first[1], pop - 2);
    }
    return n > 0 ? std::string_view(buf, static_cast<std::size_t>(std::min(n, size - 1))) : std::string_view{};
}

void registerArranger(ScreenRegistry& screens, BodyRegistry& bodies)
{
    bodies.add("DataTable", &makeArranger);
    screens.add(ScreenSpec{.id = "arranger",
                           .title = "ARRANGER",
                           .parent = "home",
                           .body = BodyTemplate::RailContentMeter,
                           .contextBar = ContextBarKind::Menu,
                           .rail = kRail,
                           .bodyComponent = "DataTable",
                           .strip = {"ROW 001",
                                     {"arrangement.row.scene", "arrangement.row.pattern", "arrangement.row.repeat",
                                      "arrangement.row.bpm", "project.headphoneVolume", "project.masterVolume"},
                                     1u << 4},
                           .meter = params::MeterBusId::Master});
}
} // namespace gui::screens
