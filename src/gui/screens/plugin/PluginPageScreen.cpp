// PLUGIN (track.plugin; freesp16 PR #16's OPEN UI page, plan §10.2; v1 ui/screens/plugin/PluginScreen.cpp): the
// selected track's CLAP instrument in the current scene. Template full, context bar trackContext (BACK + track box),
// parent TRACK MENU (its OPEN UI); view plugin.page (PluginView.h), commands in Commands.md.
//   - With org.sixteen.screen/2: the plug-in's canvas fills the body, 1:1 on the unit's panel (780 × 285 px at
//     {16, 152} lpx); a touch that starts inside it, the rotary and its push go to the plug-in. The page opens the
//     canvas while it is shown (plugin.screen); the app renders it when the plug-in asks and hands over the rectangles
//     that changed (a DrawList image). Bypassed: the canvas dims under a BYPASSED chip.
//   - Without: the host's parameter page — the name, the vendor, ‹ PG n/m ›, PRESETS, SELECT PLUGIN and BYPASS, six
//     cards with the encoders' parameters (SHIFT: slots 7–8 on the first two when the page has them); the rotary steps
//     the page, a touch on a card turns its parameter by dragging (UI-123). PRESETS opens the plug-in's presets
//     (popup plugin.presets, PluginPresets.h).
//   - SHIFT + push opens the PLUGIN menu (SELECT PLUGIN, PRESETS, BYPASS) on both pages: over a canvas the only way
//     to them.
//   - The six encoders: PluginKnobs (plugin.turn, through the plug-in's remote-controls pages).
//   - No plug-in on the track: NO PLUGIN and SELECT PLUGIN; one that does not run: its name, why, SELECT PLUGIN.
//   - The page keeps its instrument (SelectionKeeper): a pad of another PLUGIN track moves the page to that one; any
//     other pad plays without taking the selection, so the page, the encoders and MIDI stay on the instrument.
#include "gui/screens/plugin/PluginKnobs.h"
#include "gui/screens/plugin/PluginPresets.h"
#include "gui/screens/plugin/PluginView.h"

#include "gui/core/Layout.h"
#include "gui/core/Owners.h"
#include "gui/core/Touch.h"
#include "gui/screens/Screens.h"
#include "gui/screens/TrackInfo.h"
#include "gui/theme/Draw.h"
#include "gui/widgets/Button.h"
#include "gui/widgets/Toggle.h"
#include "gui/widgets/TrackTile.h"

#include <algorithm>
#include <array>
#include <cmath>

namespace gui::screens
{
namespace
{
namespace tk = ::gui::tokens;
namespace L = layout;
using Kind = hal::ControlEvent::Kind;
using Status = PluginPageView::Status;

constexpr RectF kBody{16, L::contentTop, 1248, L::contentH}; // {16, 152, 1248, 456} lpx = 780 × 285 px on the unit
constexpr RectF kPick{490, 404, 300, 64};                    // SELECT PLUGIN of the empty states
// The parameter page's header row.
constexpr RectF kPrev{496, 168, 60, 56}, kNext{672, 168, 60, 56};
constexpr RectF kPresets{748, 168, 152, 56}, kSelect{912, 168, 184, 56}, kBypass{1108, 168, 136, 56};
constexpr float kRuleY = 238;
constexpr RectF cardRect(int col) noexcept
{
    return {32.0f + static_cast<float>(col) * 204.0f, 252.0f, 192.0f, 336.0f};
}
// The canvas: canvas pixels × 1.6 lpx (the unit's panel pixel), from the body's corner.
constexpr RectF canvasRect(int w, int h) noexcept
{
    return {kBody.x, kBody.y, static_cast<float>(w) * touch::kToCanvas, static_cast<float>(h) * touch::kToCanvas};
}
constexpr std::int32_t kTouchDown = 0, kTouchMove = 1, kTouchUp = 2; // sixteen_touch_phase

class PluginPage final : public Widget, public StripOwner, public PresetOwner, public SelectionKeeper
{
public:
    // SelectionKeeper: while the page shows an instrument only another PLUGIN track takes it; a pad of any other track
    // just plays. Opened on a track without one (NO PLUGIN), the page follows the pads as before.
    bool keepsSelection(int track) const override
    {
        return host_ != nullptr && trackMode(*host_, host_->state().selectedTrack) == 4 && trackMode(*host_, track) != 4;
    }

    // PresetOwner: the instrument's presets (view "plugin.presets"): the PRESET card in the context bar, in the place
    // the FX slots' card is (a plug-in's own screen fills the body, sp16plugins SPEC 9.5).
    PresetSource* presetSource() const override
    {
        const auto* v = host_ != nullptr ? host_->viewAs<PluginPresetsView>("plugin.presets") : nullptr;
        return v != nullptr ? v->source : nullptr;
    }

public:
    explicit PluginPage(const BodyArgs& a) : host_(a.host), knobs_(a.host)
    {
        if (host_ != nullptr)
            host_->command({"plugin.screen", 1, 0, 0}); // the canvas opens while the page is shown
    }
    ~PluginPage() override
    {
        if (host_ != nullptr)
            host_->command({"plugin.screen", 0, 0, 0});
    }
    RectF bounds() const noexcept override { return kBody; }

    void build(DrawList& dl, const UiContext& ctx) const override
    {
        if (host_ == nullptr)
            return;
        if (const auto* s = knobs_.strip(); s != bound_) // the encoders' page names the strip
        {
            bound_ = s;
            host_->bindStrip(s);
        }
        const auto* v = view();
        drawnChanges_ = v != nullptr ? v->changes : 0;
        drawnSerial_ = v != nullptr ? v->screen.serial : 0;
        const auto& p = ctx.palette;
        const auto colour = theme::trackColour(padColour(*host_, host_->state().selectedTrack));
        if (v == nullptr || v->status != Status::Live)
        {
            empty(dl, ctx, v, colour);
            return;
        }
        if (canvas(*v))
        {
            const auto r = canvasRect(v->screen.width, v->screen.height);
            dl.fill(kBody, p.bg);
            dl.image(r, v->screen);
            if (bypassed())
            {
                dl.fill(r, theme::withOpacity(p.bg, 0.55f));
                dl.fill({kBody.right() - 144, kBody.y + 16, 128, 32}, p.warn, tk::radiusS);
                dl.text(kBody.right() - 80, kBody.y + 32, Align::Centre, TextStyleId::Label, p.onAccent, "BYPASSED");
            }
            return;
        }
        parameters(dl, ctx, *v, colour);
    }

    bool dirty(double) const override
    {
        const auto* v = view();
        return v != nullptr && (v->changes != drawnChanges_ || v->screen.serial != drawnSerial_);
    }

    bool handle(const hal::ControlEvent& e, UiContext&) override
    {
        if (host_ == nullptr)
            return false;
        const auto* v = view();
        const bool live = v != nullptr && v->status == Status::Live;
        const bool shift = host_->state().shift;
        if (e.control == hal::Control::SelectorPush && e.kind == Kind::Press)
        {
            if (! live)
                host_->open("plugin.select");
            else if (shift)
                menu();
            else if (canvas(*v))
                host_->command({"plugin.push", 0, 0, 0});
            return true;
        }
        if (e.control == hal::Control::Selector && e.kind == Kind::Turn)
        {
            if (live)
                host_->command({canvas(*v) ? "plugin.selector" : "plugin.page", e.value, 0, 0});
            return true;
        }
        if (! touch::isTouch(e))
            return false;
        const float x = touch::x(e), y = touch::y(e);
        if (live && canvas(*v))
            return canvasTouch(*v, e, x, y);
        if (e.value != touch::kDown)
            return false;
        if (! live)
        {
            if (contains(kPick, x, y))
                host_->open("plugin.select");
            return contains(kBody, x, y);
        }
        if (contains(hitArea(kPrev), x, y))
            host_->command({"plugin.page", -1, 0, 0});
        else if (contains(hitArea(kNext), x, y))
            host_->command({"plugin.page", 1, 0, 0});
        else if (contains(kPresets, x, y))
            host_->open("plugin.presets");
        else if (contains(kSelect, x, y))
            host_->open("plugin.select");
        else if (contains(kBypass, x, y))
            toggleBypass();
        else
            for (int col = 0; col < base::kKnobs; ++col)
                if (contains(cardRect(col), x, y) && ! slotOf(*v, col).name.empty())
                {
                    host_->dragColumn(col); // the rest of the touch turns the parameter (UI-123)
                    return true;
                }
        return contains(kBody, x, y);
    }

    // --- StripOwner: the encoders' page (PluginKnobs) -----------------------------------------------------------
    const ColumnSpec* stripSpec(std::string_view key) const override { return knobs_.stripSpec(key); }
    void stripColumn(int column0, ParamColumnModel& c) const override { knobs_.stripColumn(column0, c); }
    bool stripTurn(int column0, const ColumnSpec&, int detents, bool fine) override
    {
        return knobs_.stripTurn(column0, detents, fine);
    }

private:
    const PluginPageView* view() const { return host_->viewAs<PluginPageView>("plugin.page"); }
    static bool canvas(const PluginPageView& v) noexcept
    {
        return v.hasScreen && v.screenOpen && v.screen.pixels != nullptr;
    }
    bool bypassed() const { return trackFlag(*host_, "plugin.bypass", host_->state().selectedTrack); }
    void toggleBypass()
    {
        setTrackParam(*host_, "plugin.bypass", host_->state().selectedTrack, bypassed() ? 0.0f : 1.0f);
    }
    const PluginParamView& slotOf(const PluginPageView& v, int col) const
    {
        return v.slots[static_cast<std::size_t>(pluginSlot(v, col, host_->state().shift))];
    }

    // A touch that starts on the canvas belongs to the plug-in until it ends (moves and the release follow it out).
    bool canvasTouch(const PluginPageView& v, const hal::ControlEvent& e, float x, float y)
    {
        const auto r = canvasRect(v.screen.width, v.screen.height);
        if (e.value == touch::kDown)
        {
            if (! contains(r, x, y))
                return contains(kBody, x, y);
            touching_ = true;
        }
        else if (! touching_)
            return false;
        // Back to panel points (the touch's own unit): canvas pixel = point − the body's corner.
        const auto pixel = [](float lpx, float origin, int size)
        { return std::clamp(static_cast<int>(std::floor((lpx - origin) / touch::kToCanvas + 1e-3f)), 0, size - 1); };
        const int px = pixel(x, r.x, v.screen.width), py = pixel(y, r.y, v.screen.height);
        const std::int32_t phase = e.value == touch::kDown   ? kTouchDown
                                   : e.value == touch::kDrag ? kTouchMove
                                                             : kTouchUp;
        if (phase == kTouchUp)
            touching_ = false;
        host_->command({"plugin.touch", phase, px, py});
        return true;
    }

    // The PLUGIN menu: SELECT PLUGIN, PRESETS and BYPASS.
    void menu()
    {
        enum : int
        {
            kSelectItem,
            kPresetsItem,
            kBypassItem
        };
        ListRequest req;
        req.title = "PLUGIN";
        req.items.push_back({"SELECT PLUGIN", {}, {}, kSelectItem});
        req.items.push_back({"PRESETS", {}, {}, kPresetsItem});
        req.items.push_back(
            {bypassed() ? std::string_view("BYPASS: ON") : std::string_view("BYPASS: OFF"), {}, {}, kBypassItem});
        req.current = -1;
        req.onChoose = [this](int, const ListItem& item)
        {
            if (item.value == kSelectItem)
                host_->open("plugin.select");
            else if (item.value == kPresetsItem)
                host_->open("plugin.presets");
            else
                toggleBypass();
        };
        host_->showList(std::move(req));
    }

    void empty(DrawList& dl, const UiContext& ctx, const PluginPageView* v, std::uint32_t colour) const
    {
        const auto& p = ctx.palette;
        dl.fill(kBody, p.surface1, tk::radiusM);
        dl.stroke(kBody, colour, tk::borderTrackFrame, tk::radiusM);
        const float cx = kBody.x + kBody.w * 0.5f;
        const Status s = v != nullptr ? v->status : Status::None;
        if (s == Status::None)
        {
            dl.text(cx, 296, Align::Centre, TextStyleId::Display, p.text2, "NO PLUGIN");
            dl.text(cx, 344, Align::Centre, TextStyleId::Body, p.text3, "Choose a CLAP instrument for this track.");
        }
        else
        {
            char buf[96];
            const auto name =
                TrackTile::middleTruncate(v->name, kBody.w - 96, TextStyleId::Title, ctx.measure, buf, sizeof buf);
            dl.text(cx, 296, Align::Centre, TextStyleId::Title, p.text1, name);
            if (s == Status::Loading)
                dl.text(cx, 344, Align::Centre, TextStyleId::Body, p.text3, "STARTING\xE2\x80\xA6"); // …
            else
                dl.text(cx, 344, Align::Centre, TextStyleId::Body, p.warn,
                        v->error.empty() ? std::string_view("NOT INSTALLED") : v->error);
        }
        Button::draw(dl, ctx, kPick, {"SELECT PLUGIN", ButtonStyle::Primary, false, false, true});
    }

    void parameters(DrawList& dl, const UiContext& ctx, const PluginPageView& v, std::uint32_t colour) const
    {
        const auto& p = ctx.palette;
        const bool off = bypassed();
        dl.fill(kBody, p.surface1, tk::radiusM);
        dl.stroke(kBody, colour, tk::borderTrackFrame, tk::radiusM);
        draw::hline(dl, kBody.x + 16, kBody.right() - 16, kRuleY, p.border);
        char buf[96];
        dl.text(40, 184, Align::Left, TextStyleId::Title, p.text1,
                TrackTile::middleTruncate(v.name.empty() ? std::string_view("CLAP PLUGIN") : v.name, kPrev.x - 56,
                                          TextStyleId::Title, ctx.measure, buf, sizeof buf));
        if (! v.vendor.empty())
            dl.text(40, 214, Align::Left, TextStyleId::Caption, p.text2, v.vendor);
        const int pages = std::max(1, v.pages);
        const int page = std::clamp(v.page, 0, pages - 1);
        Button::draw(dl, ctx, kPrev, {"\xE2\x80\xB9", ButtonStyle::Plain, page <= 0, false, false});         // ‹
        Button::draw(dl, ctx, kNext, {"\xE2\x80\xBA", ButtonStyle::Plain, page + 1 >= pages, false, false}); // ›
        pageText_.format("PG %d/%d", page + 1, pages);
        const float pagerX = kPrev.right() + (kNext.x - kPrev.right()) * 0.5f;
        dl.text(pagerX, 186, Align::Centre, TextStyleId::Label, p.text1, pageText_.view());
        if (! v.pageName.empty())
            dl.text(pagerX, 210, Align::Centre, TextStyleId::Caption, p.text3, v.pageName);
        Button::draw(dl, ctx, kPresets, {"PRESETS", ButtonStyle::Plain, false, false, false});
        Button::draw(dl, ctx, kSelect, {"SELECT PLUGIN", ButtonStyle::Plain, false, false, false});
        Toggle::draw(dl, ctx, kBypass, {"BYPASS", off, false, false, false, p.warn});
        for (int col = 0; col < base::kKnobs; ++col)
            card(dl, ctx, col, slotOf(v, col), colour, off);
    }

    void card(DrawList& dl, const UiContext& ctx, int col, const PluginParamView& k, std::uint32_t colour,
              bool off) const
    {
        const auto& p = ctx.palette;
        const auto r = cardRect(col);
        if (k.name.empty())
        {
            dl.fill(r, p.bg, tk::radiusM);
            dl.stroke(r, p.border, 1.0f, tk::radiusM);
            dl.text(r.x + r.w * 0.5f, r.y + r.h * 0.5f, Align::Centre, TextStyleId::Caption, p.text3, "--");
            return;
        }
        const auto i = static_cast<std::size_t>(col);
        dl.fill(r, p.surface2, tk::radiusM);
        dl.stroke(r, p.borderStrong, 1.0f, tk::radiusM);
        knobText_[i].format("K%d", col + 1);
        dl.text(r.x + 14, r.y + 22, Align::Left, TextStyleId::Caption, colour, knobText_[i].view());
        char name[64];
        dl.text(r.x + r.w * 0.5f, r.y + 72, Align::Centre, TextStyleId::Label, p.text2,
                TrackTile::middleTruncate(k.name, r.w - 16, TextStyleId::Label, ctx.measure, name, sizeof name));
        dl.text(
            r.x + r.w * 0.5f, r.y + 156, Align::Centre,
            fitStyle(ctx.measure, {TextStyleId::ValueL, TextStyleId::Value, TextStyleId::ValueS}, k.value, r.w - 16),
            off ? p.text3 : p.text1, k.value);
        const RectF bar{r.x + 20, r.y + 224, r.w - 40, 10};
        dl.fill(bar, p.surface1, 5.0f);
        const float norm = std::clamp(k.norm, 0.0f, 1.0f);
        const auto ink = off ? p.text3 : colour;
        if (k.bipolar)
        {
            const float mid = bar.x + bar.w * 0.5f, pos = bar.x + bar.w * norm;
            dl.fill({std::min(mid, pos), bar.y, std::max(4.0f, std::fabs(pos - mid)), bar.h}, ink, 5.0f);
        }
        else
            dl.fill({bar.x, bar.y, std::max(4.0f, bar.w * norm), bar.h}, ink, 5.0f);
        dl.text(r.x + r.w * 0.5f, r.y + 286, Align::Centre, TextStyleId::Caption, p.text3, "DRAG / TURN");
    }

    ScreenHost* host_;
    PluginKnobs knobs_;
    bool touching_ = false;
    mutable const StripSpec* bound_ = nullptr;
    mutable std::uint64_t drawnChanges_ = ~std::uint64_t{0}, drawnSerial_ = ~std::uint64_t{0};
    mutable FixedText<24> pageText_{};
    mutable std::array<FixedText<8>, base::kKnobs> knobText_{};
};

std::unique_ptr<Widget> makePluginPage(const ScreenSpec&, const BodyArgs& a)
{
    return std::make_unique<PluginPage>(a);
}
} // namespace

void registerPluginPage(ScreenRegistry& screens, BodyRegistry& bodies)
{
    bodies.add("PluginPage", &makePluginPage);
    screens.add(ScreenSpec{
        .id = "track.plugin",
        .title = "PLUGIN",
        .parent = "track.menu",
        .body = BodyTemplate::Full,
        .contextBar = ContextBarKind::TrackContext,
        .rail = {},
        .bodyComponent = "PluginPage",
        .strip = {"PLUGIN", {"plugin.k1", "plugin.k2", "plugin.k3", "plugin.k4", "plugin.k5", "plugin.k6"}}});
}
} // namespace gui::screens
