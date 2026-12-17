#include "gui/screens/xyfx/XyFxScreen.h"

#include "gui/core/Layout.h"
#include "gui/core/Owners.h"
#include "gui/core/Touch.h"
#include "gui/screens/Screens.h"
#include "gui/theme/Draw.h"
#include "viewmodel/XyFxView.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <string_view>

namespace gui::screens::xyfx
{
namespace
{
namespace tk = ::gui::tokens;
namespace L = layout;
using Kind = hal::ControlEvent::Kind;

constexpr RectF kBody {16.0f, L::contentTop, 1248.0f, L::contentH};
constexpr RectF kPad {32.0f, 160.0f, 560.0f, 464.0f};
constexpr RectF kFxPrev {624.0f, 176.0f, 56.0f, 44.0f};
constexpr RectF kFxNext {1184.0f, 176.0f, 56.0f, 44.0f};
constexpr RectF kFxName {688.0f, 176.0f, 488.0f, 44.0f};

constexpr RectF kHoldBtn {624.0f, 252.0f, 136.0f, 48.0f};
constexpr RectF kLatchBtn {772.0f, 252.0f, 136.0f, 48.0f};
constexpr RectF kStripBtn {920.0f, 252.0f, 136.0f, 48.0f};
constexpr RectF kBypassBtn {1068.0f, 252.0f, 172.0f, 48.0f};

constexpr RectF kMixDown {624.0f, 332.0f, 56.0f, 44.0f};
constexpr RectF kMixUp {1184.0f, 332.0f, 56.0f, 44.0f};
constexpr RectF kMixBar {688.0f, 332.0f, 488.0f, 44.0f};

constexpr RectF kOutDown {624.0f, 408.0f, 56.0f, 44.0f};
constexpr RectF kOutUp {1184.0f, 408.0f, 56.0f, 44.0f};
constexpr RectF kOutBox {688.0f, 408.0f, 488.0f, 44.0f};

constexpr RectF kHint {624.0f, 484.0f, 616.0f, 140.0f};

constexpr bool inside(const RectF& r, float x, float y) noexcept
{
    return x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h;
}

class XyFxBody final : public Widget, public StripOwner
{
public:
    explicit XyFxBody(const BodyArgs& a) noexcept : host_(a.host) {}

    RectF bounds() const noexcept override { return kBody; }

    void build(DrawList& dl, const UiContext& ctx) const override
    {
        const auto& p = ctx.palette;
        const auto* v = host_ != nullptr ? host_->viewAs<viewmodel::XyFxView>("xyfx") : nullptr;
        viewmodel::XyFxView empty {};
        const auto& m = v != nullptr ? *v : empty;

        dl.fill(kBody, p.bg);
        dl.fill(kPad, p.surface2, tk::radiusM);
        dl.stroke(kPad, m.bypass ? p.border : (m.active ? p.accent : p.border), m.active && !m.bypass ? 2.0f : 1.0f, tk::radiusM);

        const float cx = kPad.x + std::clamp(m.x, 0.0f, 1.0f) * kPad.w;
        const float cy = kPad.y + (1.0f - std::clamp(m.y, 0.0f, 1.0f)) * kPad.h;
        draw::hline(dl, kPad.x + 8.0f, kPad.x + kPad.w - 8.0f, kPad.y + kPad.h * 0.5f, p.border);
        draw::vline(dl, kPad.x + kPad.w * 0.5f, kPad.y + 8.0f, kPad.y + kPad.h - 8.0f, p.border);
        draw::hline(dl, kPad.x + 8.0f, kPad.x + kPad.w - 8.0f, cy, m.bypass ? p.text3 : p.accent);
        draw::vline(dl, cx, kPad.y + 8.0f, kPad.y + kPad.h - 8.0f, m.bypass ? p.text3 : p.accent);
        dl.fill({cx - 10.0f, cy - 10.0f, 20.0f, 20.0f}, m.bypass ? p.surface3 : p.accent, 10.0f);
        dl.stroke({cx - 10.0f, cy - 10.0f, 20.0f, 20.0f}, p.text1, 1.0f, 10.0f);

        dl.text(kPad.x + 16.0f, kPad.y + 20.0f, Align::Left, TextStyleId::Caption, p.text2, "X/Y PAD");
        dl.text(kPad.x + kPad.w - 16.0f, kPad.y + 20.0f, Align::Right, TextStyleId::Caption,
                m.active ? p.play : p.text3, m.active ? "ACTIVE" : "IDLE");
        char pos[32];
        std::snprintf(pos, sizeof(pos), "X %d%%   Y %d%%", static_cast<int>(std::lround(m.x * 100.0f)),
                      static_cast<int>(std::lround(m.y * 100.0f)));
        dl.text(kPad.x + 16.0f, kPad.y + kPad.h - 16.0f, Align::Left, TextStyleId::Body, p.text1, pos);

        drawButton(dl, p, kFxPrev, "<");
        drawButton(dl, p, kFxNext, ">");
        dl.fill(kFxName, p.surface2, tk::radiusS);
        dl.stroke(kFxName, p.border, 1.0f, tk::radiusS);
        const std::string_view name = m.effectName.empty() ? std::string_view("FX") : m.effectName;
        char eff[64];
        std::snprintf(eff, sizeof(eff), "%02d/%02d  %.*s", std::clamp(m.effect + 1, 1, 99),
                      std::clamp(m.effectCount, 1, 99), static_cast<int>(name.size()), name.data());
        dl.text(kFxName.x + kFxName.w * 0.5f, kFxName.y + kFxName.h * 0.5f, Align::Centre, TextStyleId::BodyStrong,
                p.text1, eff);

        drawToggle(dl, p, kHoldBtn, "HOLD", m.hold);
        drawToggle(dl, p, kLatchBtn, "LATCH", m.latch);
        drawToggle(dl, p, kStripBtn, "STRIP", m.strip);
        drawToggle(dl, p, kBypassBtn, "BYPASS", m.bypass, true);

        drawButton(dl, p, kMixDown, "-");
        drawButton(dl, p, kMixUp, "+");
        dl.fill(kMixBar, p.surface2, tk::radiusS);
        dl.stroke(kMixBar, p.border, 1.0f, tk::radiusS);
        const float mix01 = std::clamp(m.mix, 0.0f, 1.0f);
        dl.fill({kMixBar.x + 4.0f, kMixBar.y + 4.0f, (kMixBar.w - 8.0f) * mix01, kMixBar.h - 8.0f}, p.accentWeak,
                tk::radiusXs);
        char mixTxt[32];
        std::snprintf(mixTxt, sizeof(mixTxt), "WET / MIX  %d%%", static_cast<int>(std::lround(mix01 * 100.0f)));
        dl.text(kMixBar.x + kMixBar.w * 0.5f, kMixBar.y + kMixBar.h * 0.5f, Align::Centre, TextStyleId::Body, p.text1,
                mixTxt);

        drawButton(dl, p, kOutDown, "-");
        drawButton(dl, p, kOutUp, "+");
        dl.fill(kOutBox, p.surface2, tk::radiusS);
        dl.stroke(kOutBox, p.border, 1.0f, tk::radiusS);
        char outTxt[32];
        std::snprintf(outTxt, sizeof(outTxt), "OUTPUT / ROUTING  %d", std::clamp(m.output, 0, 15));
        dl.text(kOutBox.x + kOutBox.w * 0.5f, kOutBox.y + kOutBox.h * 0.5f, Align::Centre, TextStyleId::Body, p.text1,
                outTxt);

        dl.fill(kHint, p.surface1, tk::radiusM);
        dl.stroke(kHint, p.border, 1.0f, tk::radiusM);
        dl.text(kHint.x + 16.0f, kHint.y + 28.0f, Align::Left, TextStyleId::Caption, p.text2,
                "Touch pad: drag to move X/Y. Release posts touch off.");
        dl.text(kHint.x + 16.0f, kHint.y + 58.0f, Align::Left, TextStyleId::Caption, p.text2,
                "Knobs: Effect / X / Y / Wet / Hold / Output.");
        dl.text(kHint.x + 16.0f, kHint.y + 88.0f, Align::Left, TextStyleId::Caption, p.text3,
                "Bypass suppresses XY FX processing safely.");
    }

    bool handle(const hal::ControlEvent& e, UiContext&) override
    {
        if (host_ == nullptr)
            return false;
        const auto* v = host_->viewAs<viewmodel::XyFxView>("xyfx");
        viewmodel::XyFxView empty {};
        const auto& m = v != nullptr ? *v : empty;

        if (touch::isTouch(e))
        {
            const float x = touch::x(e);
            const float y = touch::y(e);
            if (e.value == touch::kDown || e.value == touch::kDrag)
            {
                if (padActive_ || (e.value == touch::kDown && inside(kPad, x, y)))
                {
                    padActive_ = true;
                    sendPad(x, y, true);
                    return true;
                }
                return false;
            }
            if (e.value == touch::kUp)
            {
                if (padActive_)
                {
                    padActive_ = false;
                    touchSent_ = false;
                    host_->command({"xyfx.touch", 0});
                    return true;
                }
                if (! inside(kBody, x, y))
                    return false;
                return handleTap(x, y, m);
            }
        }
        return false;
    }

    const ColumnSpec* stripSpec(std::string_view key) const override
    {
        static const ColumnSpec kEffect {"EFFECT", ColumnSpec::Kind::Integer, 0.0f, 21.0f, false, false, 1.0f, 1.0f, nullptr, nullptr};
        static const ColumnSpec kX {"X", ColumnSpec::Kind::Integer, 0.0f, 100.0f, false, false, 1.0f, 1.0f, nullptr, nullptr};
        static const ColumnSpec kY {"Y", ColumnSpec::Kind::Integer, 0.0f, 100.0f, false, false, 1.0f, 1.0f, nullptr, nullptr};
        static const ColumnSpec kMix {"WET", ColumnSpec::Kind::Integer, 0.0f, 100.0f, false, false, 1.0f, 1.0f, nullptr, nullptr};
        static const ColumnSpec kHold {"HOLD", ColumnSpec::Kind::Enum, 0.0f, 1.0f, false, false, 1.0f, 1.0f, nullptr, nullptr};
        static const ColumnSpec kOut {"OUTPUT", ColumnSpec::Kind::Integer, 0.0f, 15.0f, false, false, 1.0f, 1.0f, nullptr, nullptr};
        if (key == "xyfx.effect") return &kEffect;
        if (key == "xyfx.x") return &kX;
        if (key == "xyfx.y") return &kY;
        if (key == "xyfx.mix") return &kMix;
        if (key == "xyfx.hold") return &kHold;
        if (key == "xyfx.output") return &kOut;
        return nullptr;
    }

    void stripColumn(int column0, ParamColumnModel& c) const override
    {
        const auto* v = host_ != nullptr ? host_->viewAs<viewmodel::XyFxView>("xyfx") : nullptr;
        viewmodel::XyFxView empty {};
        const auto& m = v != nullptr ? *v : empty;
        char buf[32];
        switch (column0)
        {
        case 0:
            c.value = static_cast<float>(m.effect);
            {
                const std::string_view name = m.effectName.empty() ? std::string_view("FX") : m.effectName;
                std::snprintf(buf, sizeof(buf), "%.*s", static_cast<int>(std::min<std::size_t>(name.size(), 12u)), name.data());
            }
            c.valueText = copyText(0, buf);
            break;
        case 1:
            c.value = std::clamp(m.x, 0.0f, 1.0f) * 100.0f;
            std::snprintf(buf, sizeof(buf), "%d%%", static_cast<int>(std::lround(c.value)));
            c.valueText = copyText(1, buf);
            break;
        case 2:
            c.value = std::clamp(m.y, 0.0f, 1.0f) * 100.0f;
            std::snprintf(buf, sizeof(buf), "%d%%", static_cast<int>(std::lround(c.value)));
            c.valueText = copyText(2, buf);
            break;
        case 3:
            c.value = std::clamp(m.mix, 0.0f, 1.0f) * 100.0f;
            std::snprintf(buf, sizeof(buf), "%d%%", static_cast<int>(std::lround(c.value)));
            c.valueText = copyText(3, buf);
            break;
        case 4:
            c.value = m.hold ? 1.0f : 0.0f;
            c.valueText = m.hold ? "ON" : "OFF";
            break;
        case 5:
            c.value = static_cast<float>(m.output);
            std::snprintf(buf, sizeof(buf), "%d", std::clamp(m.output, 0, 15));
            c.valueText = copyText(5, buf);
            break;
        default: break;
        }
    }

    bool stripTurn(int column0, const ColumnSpec&, int detents, bool) override
    {
        if (host_ == nullptr || detents == 0)
            return false;
        const auto* v = host_->viewAs<viewmodel::XyFxView>("xyfx");
        viewmodel::XyFxView empty {};
        const auto& m = v != nullptr ? *v : empty;
        switch (column0)
        {
        case 0:
        {
            const int count = std::max(1, m.effectCount);
            const int next = (m.effect + (detents > 0 ? 1 : -1) % count + count) % count;
            host_->command({"xyfx.effect", next});
            return true;
        }
        case 1:
            host_->command({"xyfx.x", std::clamp(static_cast<int>(std::lround(m.x * 100.0f)) + detents, 0, 100)});
            return true;
        case 2:
            host_->command({"xyfx.y", std::clamp(static_cast<int>(std::lround(m.y * 100.0f)) + detents, 0, 100)});
            return true;
        case 3:
            host_->command({"xyfx.mix", std::clamp(static_cast<int>(std::lround(m.mix * 100.0f)) + detents, 0, 100)});
            return true;
        case 4:
            host_->command({"xyfx.hold", m.hold ? 0 : 1});
            return true;
        case 5:
            host_->command({"xyfx.output", std::clamp(m.output + (detents > 0 ? 1 : -1), 0, 15)});
            return true;
        default:
            return false;
        }
    }

private:
    static void drawButton(DrawList& dl, const tk::Palette& p, const RectF& r, std::string_view label)
    {
        dl.fill(r, p.surface3, tk::radiusS);
        dl.stroke(r, p.border, 1.0f, tk::radiusS);
        dl.text(r.x + r.w * 0.5f, r.y + r.h * 0.5f, Align::Centre, TextStyleId::BodyStrong, p.text1, label);
    }

    static void drawToggle(DrawList& dl, const tk::Palette& p, const RectF& r, std::string_view label, bool on,
                           bool warn = false)
    {
        const auto bg = on ? (warn ? p.warn : p.accentWeak) : p.surface2;
        const auto fg = on ? p.text1 : p.text2;
        dl.fill(r, bg, tk::radiusS);
        dl.stroke(r, on ? (warn ? p.warn : p.accent) : p.border, on ? 2.0f : 1.0f, tk::radiusS);
        dl.text(r.x + r.w * 0.5f, r.y + r.h * 0.5f, Align::Centre, TextStyleId::BodyStrong, fg, label);
    }

    const char* copyText(int slot, const char* text) const
    {
        auto& dst = text_[static_cast<std::size_t>(slot)];
        std::snprintf(dst.data(), dst.size(), "%s", text);
        return dst.data();
    }

    void sendPad(float x, float y, bool touchOn)
    {
        const float nx = std::clamp((x - kPad.x) / kPad.w, 0.0f, 1.0f);
        const float ny = std::clamp(1.0f - (y - kPad.y) / kPad.h, 0.0f, 1.0f);
        const int xi = static_cast<int>(std::lround(nx * 100.0f));
        const int yi = static_cast<int>(std::lround(ny * 100.0f));
        host_->command({"xyfx.x", xi});
        host_->command({"xyfx.y", yi});
        if (touchOn && !touchSent_)
        {
            host_->command({"xyfx.touch", 1});
            touchSent_ = true;
        }
    }

    bool handleTap(float x, float y, const viewmodel::XyFxView& m)
    {
        if (inside(kFxPrev, x, y))
        {
            const int count = std::max(1, m.effectCount);
            host_->command({"xyfx.effect", (m.effect - 1 + count) % count});
            return true;
        }
        if (inside(kFxNext, x, y))
        {
            const int count = std::max(1, m.effectCount);
            host_->command({"xyfx.effect", (m.effect + 1) % count});
            return true;
        }
        if (inside(kHoldBtn, x, y)) { host_->command({"xyfx.hold", m.hold ? 0 : 1}); return true; }
        if (inside(kLatchBtn, x, y)) { host_->command({"xyfx.latch", m.latch ? 0 : 1}); return true; }
        if (inside(kStripBtn, x, y)) { host_->command({"xyfx.strip", m.strip ? 0 : 1}); return true; }
        if (inside(kBypassBtn, x, y)) { host_->command({"xyfx.bypass", m.bypass ? 0 : 1}); return true; }
        if (inside(kMixDown, x, y))
        {
            host_->command({"xyfx.mix", std::clamp(static_cast<int>(std::lround(m.mix * 100.0f)) - 5, 0, 100)});
            return true;
        }
        if (inside(kMixUp, x, y))
        {
            host_->command({"xyfx.mix", std::clamp(static_cast<int>(std::lround(m.mix * 100.0f)) + 5, 0, 100)});
            return true;
        }
        if (inside(kOutDown, x, y)) { host_->command({"xyfx.output", std::clamp(m.output - 1, 0, 15)}); return true; }
        if (inside(kOutUp, x, y)) { host_->command({"xyfx.output", std::clamp(m.output + 1, 0, 15)}); return true; }
        if (inside(kPad, x, y))
        {
            sendPad(x, y, true);
            host_->command({"xyfx.touch", 0});
            touchSent_ = false;
            return true;
        }
        return false;
    }

    ScreenHost* host_ = nullptr;
    bool padActive_ = false;
    bool touchSent_ = false;
    mutable std::array<std::array<char, 32>, 6> text_ {};
};

} // namespace

inline constexpr StripSpec kXyStrip {"XY FX", {"xyfx.effect", "xyfx.x", "xyfx.y", "xyfx.mix", "xyfx.hold", "xyfx.output"}};

std::unique_ptr<Widget> makeXyFx(const ScreenSpec&, const BodyArgs& a)
{
    auto w = std::make_unique<XyFxBody>(a);
    if (a.host != nullptr)
        a.host->bindStrip(&kXyStrip);
    return w;
}
} // namespace gui::screens::xyfx

namespace gui::screens
{
void registerXyFx(gui::ScreenRegistry& screens, gui::BodyRegistry& bodies)
{
    bodies.add("XyFx", &gui::screens::xyfx::makeXyFx);
    screens.add(ScreenSpec{.id = "xyfx",
                           .title = "XY FX",
                           .parent = "home",
                           .body = BodyTemplate::Full,
                           .contextBar = ContextBarKind::Menu,
                           .rail = {},
                           .bodyComponent = "XyFx",
                           .strip = xyfx::kXyStrip});
}
} // namespace gui::screens
