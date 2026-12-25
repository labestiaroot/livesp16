// The SOURCE picker (gui/popups/SourcePicker.h: makeSourcePicker / openSourcePicker for any screen), registered as THRU
// SOURCE (popup "track.source", opened by the TRACK MENU's SOURCE of a THRU track) and SAMPLING SOURCE (popup
// "sampling.source", the SOURCE chip of SAMPLING/EDIT); LIVE SAMPLING's SOURCE button and UTILITY › SYNC › AUDIO IN
// SOURCE open it directly: which audio input the track passes through, the sampler records or the input tap (AUDIO
// INPUT BPM, AUDIO IN sync) hears, chosen in two steps on one panel — the device on the left, its channels on the
// right.
//
//   ┌ THRU SOURCE · TRACK 05 ────────────────────────────────────────────────────────── ✕ ┐
//   │ ┌ INTERNAL ─────────────┐ │ STEREO                                                 │
//   │ │ LINE IN               │ │ LINE IN L/R                                         ✓  │
//   │ │ 2 CHANNELS · L / R    │ │ MONO                                                   │
//   │ │ ✓ L/R STEREO          │ │ LINE IN L                                              │
//   │ └───────────────────────┘ │ LINE IN R                                              │
//   │ ┌ EXTERNAL · USB ───────┐ │ LINE IN L+R (SUMMED)                                   │
//   │ │ Scarlett 8i6 USB      │ │                                                        │
//   │ │ CONNECTED · 6 INPUTS  │ │                                                        │
//   │ └───────────────────────┘ │                                                        │
//   └──────────────────────────────────────────────────────────────────────────────────────┘
//
// Devices (view "audio.inputs", gui/popups/InputSourcesView.h): INTERNAL = the unit's LINE IN; EXTERNAL = the USB
// interface chosen in UTILITY › AUDIO DEVICE › AUDIO INTERFACE, by name, with its state. Its channels: the running
// interface's inputs, else 1 … 8 (and as far as the current source needs), so a project keeps and can edit its USB
// routing while the interface is unplugged. No interface chosen: the right side says where to choose one. INTERNAL's
// code 3 is LINE IN L+R (SUMMED) for THRU and MASTER OUT (RESAMPLE) for the sampler.
//
// Input: the rotary walks INTERNAL, its channels, EXTERNAL, its channels (the right side follows the device in focus);
// SHIFT + turn jumps between the devices; push on a device enters its channels, push on a channel chooses it and
// closes. Touch: a device shows its channels, a channel focuses, a second tap chooses. BACK, ✕ or outside: no change.
#include "base/Limits.h"
#include "gui/core/Layout.h"
#include "gui/core/Popup.h"
#include "gui/core/ScreenHost.h"
#include "gui/core/TouchGesture.h"
#include "gui/core/UiState.h"
#include "gui/popups/InputSourcesView.h"
#include "gui/popups/Popups.h"
#include "gui/popups/SourcePicker.h"
#include "gui/screens/TrackInfo.h"
#include "gui/screens/sampling/SamplingParts.h"
#include "gui/theme/Draw.h"
#include "gui/theme/Glyphs.h"
#include "gui/widgets/ListRow.h"
#include "gui/widgets/Scrollbar.h"
#include "gui/widgets/TrackTile.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace gui::popups
{
namespace
{
namespace L = layout;
namespace tk = ::gui::tokens;
using Kind = hal::ControlEvent::Kind;
using State = InputSourcesView::State;

constexpr float kW = 880, kLeftW = 304, kTileH = 112, kTileGap = 12;
constexpr int kDevices = 2, kVisibleRows = L::listVisibleRows;
constexpr int kOfflineUsbInputs = 8; // channels offered while the interface is not running

class SourcePopup final : public PopupWidget
{
public:
    using Write = std::function<void(int code)>;
    SourcePopup(const InputSourcesView* view, SourceUse use, int current, std::string_view title, Write write)
        : PopupWidget(PopupSpec::Kind::List), use_(use), current_(clampSource(current)), write_(std::move(write))
    {
        known_ = view != nullptr;
        if (view != nullptr)
            view_ = *view;
        std::snprintf(title_.data(), title_.size(), "%.*s", static_cast<int>(title.size()), title.data());
        buildRows();
        for (int d = 0; d < kDevices; ++d)
        {
            stops_.push_back({d, -1});
            for (int r = 0; r < static_cast<int>(rows_[d].size()); ++r)
                if (! rows_[d][static_cast<std::size_t>(r)].header)
                    stops_.push_back({d, r});
        }
        const int dev = static_cast<int>(sourceDevice(current_));
        focus_ = stopOf(dev, rowOf(dev, current_));
        for (int d = 0; d < kDevices; ++d)
            scrollTo(d, rowOf(d, current_));
    }

    RectF bounds() const noexcept override
    {
        return place(L::centred(kW, L::popupTitleH + L::rowH * static_cast<float>(kVisibleRows)));
    }

    void build(DrawList& dl, const UiContext& ctx) const override
    {
        const auto& p = ctx.palette;
        const auto b = bounds();
        draw::panel(dl, p, b);
        draw::titleBand(dl, p, b, L::popupTitleH, title_.data(), false, true, false);
        draw::vline(dl, b.x + kLeftW, b.y + L::popupTitleH, b.bottom(), p.border);
        for (int d = 0; d < kDevices; ++d)
            tile(dl, ctx, d);
        channels(dl, ctx);
    }

    bool handle(const hal::ControlEvent& e, UiContext&) override
    {
        const bool shift = state != nullptr && state->shift;
        if (e.control == hal::Control::Selector && e.kind == Kind::Turn)
        {
            shift ? jumpDevice(e.value) : moveFocus(e.value);
            return true;
        }
        if (e.control == hal::Control::SelectorPush && e.kind == Kind::Press)
        {
            push();
            return true;
        }
        if (e.control == hal::Control::Back && e.kind == Kind::Press)
        {
            cancel();
            return true;
        }
        if (! touch::isTouch(e))
            return false;
        const float x = touch::x(e), y = touch::y(e);
        if (! std::isfinite(x) || ! std::isfinite(y))
            return false;
        if (e.value == touch::kDown)
        {
            const auto b = bounds();
            if (! contains(b, x, y))
            {
                touchScroll_.cancel();
                touchDevice_ = -1;
                touchStop_ = -1;
                cancel();
                return true;
            }
            if (y < b.y + L::popupTitleH)
            {
                touchScroll_.cancel();
                touchDevice_ = -1;
                touchStop_ = -1;
                if (x >= b.x + b.w - 28 - L::rowH / 2) // ✕ (44 × 44 hit)
                    cancel();
                return true;
            }
            for (int d = 0; d < kDevices; ++d)
                if (contains(tileRect(d), x, y))
                {
                    touchScroll_.cancel();
                    touchDevice_ = -1;
                    touchStop_ = -1;
                    if (shown() == d && stops_[static_cast<std::size_t>(focus_)].row < 0)
                        push(); // a second tap on the device enters its channels
                    else
                        focus_ = stopOf(d, -1);
                    return true;
                }
            if (x >= b.x + kLeftW)
            {
                const int d = shown();
                touchScroll_.begin(y, L::rowH);
                touchDevice_ = d;
                const int r = first_[d] + static_cast<int>((y - b.y - L::popupTitleH) / L::rowH);
                touchStop_ =
                    (r >= 0 && r < static_cast<int>(rows_[d].size()) && ! rows_[d][static_cast<std::size_t>(r)].header)
                        ? stopOf(d, r)
                        : -1;
                return true;
            }
            touchScroll_.cancel();
            touchDevice_ = -1;
            touchStop_ = -1;
            return true;
        }
        if (e.value == touch::kDrag)
        {
            if (! touchScroll_.active())
                return false;
            const auto sr = touchScroll_.move(y, shift);
            if (sr.dragging && sr.deltaRows != 0 && touchDevice_ >= 0 && touchDevice_ < kDevices)
            {
                const int d = touchDevice_;
                const int maxFirst = std::max(0, static_cast<int>(rows_[d].size()) - kVisibleRows);
                first_[d] = std::clamp(first_[d] + sr.deltaRows, 0, maxFirst);
            }
            return true;
        }
        if (e.value == touch::kUp)
        {
            if (! touchScroll_.active())
                return false;
            const auto sr = touchScroll_.end();
            const int s = touchStop_;
            touchDevice_ = -1;
            touchStop_ = -1;
            if (sr.wasCleanTap && s >= 0 && s < static_cast<int>(stops_.size()))
            {
                if (s == focus_)
                    choose();
                else
                    focus_ = s;
            }
            return true;
        }
        return false;
    }

    bool textKey(TextKey k) override
    {
        switch (k)
        {
        case TextKey::Up:
            moveFocus(-1);
            return true;
        case TextKey::Down:
            moveFocus(1);
            return true;
        case TextKey::PageUp:
            moveFocus(-kVisibleRows);
            return true;
        case TextKey::PageDown:
            moveFocus(kVisibleRows);
            return true;
        case TextKey::Left:
            focus_ = stopOf(shown(), -1);
            return true;
        case TextKey::Right:
            if (stops_[static_cast<std::size_t>(focus_)].row < 0)
                push();
            return true;
        case TextKey::Tab:
            jumpDevice(1);
            return true;
        case TextKey::Return:
            push();
            return true;
        case TextKey::Escape:
            cancel();
            return true;
        default:
            return false;
        }
    }

private:
    struct Row
    {
        int code = -1;
        std::string label, value;
        bool header = false;
    };
    struct Stop
    {
        int device, row; // row −1 = the device's tile
    };

    // The USB channels the EXTERNAL side lists (0: none, no interface chosen and none in use).
    int usbChannels() const noexcept
    {
        const auto c = decodeSource(current_);
        const int needed = c.usb ? c.usbLast : 0;
        if (known_ && view_.state == State::Running)
            return std::max(view_.usbInputs, needed);
        if (known_ && view_.state == State::None && needed == 0)
            return 0;
        return std::max(kOfflineUsbInputs, needed);
    }

    void buildRows()
    {
        const auto missing = [&](int code)
        { return sourcePresent(known_ ? &view_ : nullptr, code, use_) ? std::string() : std::string("NOT AVAILABLE"); };
        auto& in = rows_[0];
        in.push_back({-1, "STEREO", {}, true});
        in.push_back({kSourceLine, "LINE IN L/R", missing(kSourceLine)});
        in.push_back({-1, "MONO", {}, true});
        in.push_back({kSourceLineL, "LINE IN L", missing(kSourceLineL)});
        in.push_back({kSourceLineR, "LINE IN R", missing(kSourceLineR)});
        if (use_ == SourceUse::Thru)
            in.push_back({kSourceLineSum, "LINE IN L+R (SUMMED)", missing(kSourceLineSum)});
        else if (use_ == SourceUse::Sampling)
        {
            in.push_back({-1, "RESAMPLE", {}, true});
            in.push_back({kSourceLineSum, "MASTER OUT", {}});
        }

        const int n = usbChannels();
        // While the interface runs, a channel it lacks is NOT AVAILABLE; offline, none is marked (the tile says so).
        const auto usbMissing = [&](int code)
        { return known_ && view_.state == State::Running ? missing(code) : std::string(); };
        auto& usb = rows_[1];
        char t[32];
        if (n >= 2)
            usb.push_back({-1, "STEREO PAIRS", {}, true});
        for (int a = 1; a + 1 <= n; a += 2)
        {
            std::snprintf(t, sizeof t, "IN %d/%d", a, a + 1);
            usb.push_back({usbPairCode(a), t, usbMissing(usbPairCode(a))});
        }
        if (n >= 1)
            usb.push_back({-1, "MONO", {}, true});
        for (int c = 1; c <= n; ++c)
        {
            std::snprintf(t, sizeof t, "IN %d", c);
            usb.push_back({usbMonoCode(c), t, usbMissing(usbMonoCode(c))});
        }
    }

    int rowOf(int device, int code) const noexcept
    {
        const auto& rows = rows_[device];
        for (int r = 0; r < static_cast<int>(rows.size()); ++r)
            if (! rows[static_cast<std::size_t>(r)].header && rows[static_cast<std::size_t>(r)].code == code)
                return r;
        return -1;
    }
    // The stop of a device's row; a row it does not list: the device's tile.
    int stopOf(int device, int row) const noexcept
    {
        for (int s = 0; s < static_cast<int>(stops_.size()); ++s)
            if (stops_[static_cast<std::size_t>(s)].device == device && stops_[static_cast<std::size_t>(s)].row == row)
                return s;
        return row < 0 ? 0 : stopOf(device, -1);
    }
    int shown() const noexcept { return stops_[static_cast<std::size_t>(focus_)].device; }

    void scrollTo(int device, int row)
    {
        const int n = static_cast<int>(rows_[device].size());
        auto& first = first_[device];
        if (n <= kVisibleRows || row < 0)
        {
            first = row < 0 ? first : 0;
            return;
        }
        // One row of context above and below (UID-170); a row's group header stays in view when it fits.
        if (row - 1 < first)
            first = std::max(0, row - 1);
        if (row + 1 >= first + kVisibleRows)
            first = std::min(n - kVisibleRows, row + 2 - kVisibleRows);
    }
    void focusStop(int s)
    {
        focus_ = std::clamp(s, 0, static_cast<int>(stops_.size()) - 1);
        const auto& st = stops_[static_cast<std::size_t>(focus_)];
        scrollTo(st.device, st.row);
    }
    void moveFocus(int detents) { focusStop(focus_ + detents); } // no wrap
    void jumpDevice(int detents)
    {
        const int d = std::clamp(shown() + (detents > 0 ? 1 : -1), 0, kDevices - 1);
        focusStop(stopOf(d, -1));
    }
    void push()
    {
        const auto& st = stops_[static_cast<std::size_t>(focus_)];
        if (st.row >= 0)
        {
            choose();
            return;
        }
        const int d = st.device;
        int row = rowOf(d, current_);
        if (row < 0) // the first channel of the device
            for (int r = 0; r < static_cast<int>(rows_[d].size()) && row < 0; ++r)
                row = rows_[d][static_cast<std::size_t>(r)].header ? -1 : r;
        if (row >= 0)
            focusStop(stopOf(d, row));
    }
    void choose()
    {
        const auto& st = stops_[static_cast<std::size_t>(focus_)];
        if (st.row < 0 || closed)
            return;
        closed = true;
        if (write_)
            write_(rows_[st.device][static_cast<std::size_t>(st.row)].code);
    }

    RectF tileRect(int d) const noexcept
    {
        const auto b = bounds();
        return {b.x + 16, b.y + L::popupTitleH + 16 + (kTileH + kTileGap) * static_cast<float>(d), kLeftW - 32, kTileH};
    }

    void tile(DrawList& dl, const UiContext& ctx, int d) const
    {
        const auto& p = ctx.palette;
        const auto r = tileRect(d);
        const bool isShown = shown() == d;
        const bool focused = isShown && stops_[static_cast<std::size_t>(focus_)].row < 0;
        dl.fill(r, isShown ? p.surface3 : p.surface2, tk::radiusM);
        if (isShown)
            dl.stroke(r, p.accent, 2, tk::radiusM);
        const float x = r.x + 16, w = r.w - 32;
        // Line 1: the side; line 2: the device; line 3: its state; line 4: the source in use on it.
        std::string_view side = d == 0 ? "INTERNAL" : "EXTERNAL \xC2\xB7 USB";
        dl.text(x, r.y + 20, Align::Left, TextStyleId::Caption, p.text3, side);
        std::string_view name = d == 1                        ? std::string_view(view_.interfaceName)
                                : use_ != SourceUse::Sampling ? std::string_view("LINE IN")
                                                              : std::string_view("LINE IN \xC2\xB7 MASTER");
        if (d == 1 && name.empty())
            name = known_ ? "NO INTERFACE" : "USB AUDIO INTERFACE";
        char nameBuf[64];
        dl.text(x, r.y + 44, Align::Left, TextStyleId::Title, d == 1 && view_.interfaceName.empty() ? p.text3 : p.text1,
                TrackTile::middleTruncate(name, w, TextStyleId::Title, ctx.measure, nameBuf, sizeof nameBuf));
        char status[48];
        std::uint32_t ink = p.text2;
        statusOf(d, status, sizeof status, ink, p);
        dl.text(x, r.y + 68, Align::Left, TextStyleId::Caption, ink, status);
        if (static_cast<int>(sourceDevice(current_)) == d)
        {
            const bool present = sourcePresent(known_ ? &view_ : nullptr, current_, use_);
            char ch[32];
            const auto text = sourceChannel(current_, ch, sizeof ch, use_);
            const auto colour = present ? p.accent : p.warn;
            glyph::draw(dl, present ? glyph::Kind::Check : glyph::Kind::Caution, x - 2, r.y + 84, tk::sizeIconS,
                        colour);
            dl.text(x + 20, r.y + 92, Align::Left, TextStyleId::Caption, colour, text);
        }
        if (focused)
            draw::focusRing(dl, p, r, tk::radiusM);
    }

    void statusOf(int d, char* out, std::size_t n, std::uint32_t& ink, const tk::Palette& p) const
    {
        if (d == 0)
        {
            const int in = known_ ? view_.lineInputs : 2;
            if (in <= 0)
            {
                ink = p.warn;
                std::snprintf(out, n, "NO INPUT ON THIS DEVICE");
            }
            else
                std::snprintf(out, n, in == 1 ? "1 CHANNEL \xC2\xB7 L" : "2 CHANNELS \xC2\xB7 L / R");
            return;
        }
        if (! known_)
        {
            ink = p.text3;
            std::snprintf(out, n, "STATE UNKNOWN");
            return;
        }
        switch (view_.state)
        {
        case State::None:
            ink = p.text3;
            std::snprintf(out, n, "NONE CHOSEN");
            return;
        case State::NotConnected:
            ink = p.warn;
            std::snprintf(out, n, "NOT CONNECTED");
            return;
        case State::Connecting:
            std::snprintf(out, n, "CONNECTING\xE2\x80\xA6");
            return;
        case State::Running:
            ink = p.play;
            std::snprintf(out, n, view_.usbInputs == 1 ? "CONNECTED \xC2\xB7 1 INPUT" : "CONNECTED \xC2\xB7 %d INPUTS",
                          view_.usbInputs);
            return;
        }
    }

    void channels(DrawList& dl, const UiContext& ctx) const
    {
        const auto& p = ctx.palette;
        const auto b = bounds();
        const int d = shown();
        const auto& rows = rows_[d];
        const float x = b.x + kLeftW + 1, w = b.w - kLeftW - 1, top = b.y + L::popupTitleH;
        if (rows.empty()) // EXTERNAL with no interface chosen
        {
            const float cy = top + L::rowH * kVisibleRows / 2;
            dl.text(x + w / 2, cy - 14, Align::Centre, TextStyleId::Label, p.text2, "NO USB AUDIO INTERFACE CHOSEN");
            dl.text(x + w / 2, cy + 12, Align::Centre, TextStyleId::Caption, p.text3,
                    "CHOOSE ONE IN UTILITY \xE2\x80\xBA AUDIO DEVICE \xE2\x80\xBA AUDIO INTERFACE");
            return;
        }
        const auto& focus = stops_[static_cast<std::size_t>(focus_)];
        const int first = first_[d];
        const int n = std::min(static_cast<int>(rows.size()) - first, kVisibleRows);
        for (int i = 0; i < n; ++i)
        {
            const int r = first + i;
            const auto& row = rows[static_cast<std::size_t>(r)];
            ListRowModel m;
            m.label = row.label;
            m.zebra = r;
            m.header = row.header;
            if (! row.header)
            {
                m.value = row.value;
                m.valueX = w - 200;
                m.focused = focus.row == r;
                m.current = row.code == current_;
                m.indent = 16;
            }
            ListRow::draw(dl, ctx, {x, top + L::rowH * static_cast<float>(i), w, L::rowH}, m);
        }
        if (static_cast<int>(rows.size()) > kVisibleRows)
            Scrollbar::draw(
                dl, ctx, {b.right() - 8, top + 4, 4, b.bottom() - top - 8},
                {static_cast<float>(rows.size()), static_cast<float>(kVisibleRows), static_cast<float>(first)});
    }

    SourceUse use_;
    int current_ = 0, focus_ = 0;
    Write write_;
    bool known_ = false;
    InputSourcesView view_{};
    std::array<std::vector<Row>, kDevices> rows_{};
    std::array<int, kDevices> first_{};
    std::vector<Stop> stops_;
    std::array<char, 40> title_{};
    touch::TouchScroll touchScroll_{};
    int touchDevice_ = -1;
    int touchStop_ = -1;
};

// THRU: the selected track's track.input.
std::unique_ptr<PopupWidget> makeThruSourcePopup(const PopupSpec&, ScreenHost& h)
{
    const int rack = std::clamp(h.state().activeScene(), 0, base::kRacks - 1) + 1;
    const int track = h.state().selectedTrack;
    char title[40];
    std::snprintf(title, sizeof title, "THRU SOURCE \xC2\xB7 R%02d T%02d", rack, track);
    const int current = static_cast<int>(std::lround(screens::trackParam(h, "track.input", track, 0)));
    return makeSourcePicker(h, {SourceUse::Thru, current, title, [&h, track](int code)
                                { screens::setTrackParam(h, "track.input", track, static_cast<float>(code)); }});
}

// The sampler: the session's sampling.source (the screens open this only while no take records, SMP-001).
std::unique_ptr<PopupWidget> makeSamplingSourcePopup(const PopupSpec&, ScreenHost& h)
{
    return makeSourcePicker(h, samplingSourceRequest(h));
}
} // namespace

std::unique_ptr<PopupWidget> makeSourcePicker(ScreenHost& host, SourceRequest request)
{
    return std::make_unique<SourcePopup>(host.viewAs<InputSourcesView>(kInputSourcesView), request.use, request.current,
                                         request.title, std::move(request.write));
}

PopupWidget* openSourcePicker(ScreenHost& host, SourceRequest request)
{
    return host.showPopup(makeSourcePicker(host, std::move(request)));
}

int samplingSource(ScreenHost& host)
{
    return static_cast<int>(std::lround(screens::sampling::Settings(&host).get(screens::kSmpSource)));
}

SourceRequest samplingSourceRequest(ScreenHost& host, std::string title, SourceUse use)
{
    namespace smp = screens::sampling;
    int current = samplingSource(host);
    if (use == SourceUse::Monitor && current == kSourceLineSum)
        current = kSourceLine; // RESAMPLE: the monitored input is LINE IN
    return {use, current, std::move(title),
            [&host](int code) { smp::Settings(&host).set(screens::kSmpSource, static_cast<float>(code)); }};
}

void registerSourcePopup(PopupRegistry& r)
{
    r.add({.kind = PopupSpec::Kind::List, .id = kSourcePopup, .title = "THRU SOURCE", .create = &makeThruSourcePopup});
    r.add({.kind = PopupSpec::Kind::List,
           .id = kSamplingSourcePopup,
           .title = "SAMPLING SOURCE",
           .create = &makeSamplingSourcePopup});
}
} // namespace gui::popups
