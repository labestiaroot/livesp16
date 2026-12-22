#include "gui/screens/xyfx/XyFxScreen.h"

#include "base/Limits.h"
#include "gui/core/CommandIds.h"
#include "gui/core/Layout.h"
#include "gui/core/Owners.h"
#include "gui/core/Touch.h"
#include "gui/core/UiState.h"
#include "gui/screens/Screens.h"
#include "gui/theme/Draw.h"
#include "gui/widgets/ListPopup.h"
#include "viewmodel/XyFxView.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <string_view>

namespace gui::screens::xyfx
{
inline constexpr StripSpec kXyStrip{"XY FX",
                                    {"xyfx.effect", "xyfx.x", "xyfx.y", "xyfx.mix", "xyfx.hold", "xyfx.output"}};
inline constexpr StripSpec kXyAdvStrip{
    "XY FX ADV", {"xyfx.xParam", "xyfx.yParam", "xyfx.release", "xyfx.option", "xyfx.tracks", "xyfx.looperSpeed"}};

namespace
{
namespace tk = ::gui::tokens;
namespace L = layout;
using Kind = hal::ControlEvent::Kind;

constexpr RectF kBody{16.0f, L::contentTop, 1248.0f, L::contentH};
constexpr RectF kTargetPill{960.0f, 128.0f, 280.0f, 44.0f};
static_assert(L::onGrid(kTargetPill) && L::insideTemplate(BodyTemplate::Full, kTargetPill));
constexpr std::array<std::string_view, base::kRacks> kRackTargetLabels{
    "RACK 01", "RACK 02", "RACK 03", "RACK 04", "RACK 05", "RACK 06", "RACK 07", "RACK 08",
    "RACK 09", "RACK 10", "RACK 11", "RACK 12", "RACK 13", "RACK 14", "RACK 15", "RACK 16"};
constexpr RectF kPad{32.0f, 160.0f, 560.0f, 464.0f};
constexpr RectF kFxPrev{624.0f, 176.0f, 56.0f, 44.0f};
constexpr RectF kFxNext{1184.0f, 176.0f, 56.0f, 44.0f};
constexpr RectF kFxName{688.0f, 176.0f, 488.0f, 44.0f};

constexpr int kLooperSpeedKnob = 2; // SPEED: the third looper knob

constexpr RectF kHoldBtn{624.0f, 252.0f, 136.0f, 48.0f};
constexpr RectF kLatchBtn{772.0f, 252.0f, 136.0f, 48.0f};
constexpr RectF kStripBtn{920.0f, 252.0f, 136.0f, 48.0f};
constexpr RectF kBypassBtn{1068.0f, 252.0f, 172.0f, 48.0f};

constexpr RectF kMixDown{624.0f, 332.0f, 56.0f, 44.0f};
constexpr RectF kMixUp{1184.0f, 332.0f, 56.0f, 44.0f};
constexpr RectF kMixBar{688.0f, 332.0f, 488.0f, 44.0f};

constexpr RectF kOutDown{624.0f, 408.0f, 56.0f, 44.0f};
constexpr RectF kOutUp{1184.0f, 408.0f, 56.0f, 44.0f};
constexpr RectF kOutBox{688.0f, 408.0f, 488.0f, 44.0f};

constexpr RectF kHint{624.0f, 484.0f, 616.0f, 100.0f};
constexpr RectF kPagePerform{624.0f, 592.0f, 152.0f, 48.0f};
constexpr RectF kPageAdvanced{788.0f, 592.0f, 152.0f, 48.0f};

constexpr RectF advMinus(int row) noexcept
{
    return {624.0f, 176.0f + 52.0f * static_cast<float>(row), 56.0f, 44.0f};
}
constexpr RectF advValue(int row) noexcept
{
    return {688.0f, 176.0f + 52.0f * static_cast<float>(row), 488.0f, 44.0f};
}
constexpr RectF advPlus(int row) noexcept
{
    return {1184.0f, 176.0f + 52.0f * static_cast<float>(row), 56.0f, 44.0f};
}

constexpr RectF trackCell(int i) noexcept
{
    return {40.0f + static_cast<float>(i & 3) * 134.0f, 168.0f + static_cast<float>(i >> 2) * 90.0f, 130.0f, 84.0f};
}
constexpr RectF trackMode(int i) noexcept
{
    return {40.0f + static_cast<float>(i) * 134.0f, 544.0f, 130.0f, 44.0f};
}

constexpr bool inside(const RectF& r, float x, float y) noexcept
{
    return x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h;
}

constexpr int popcount16(int v) noexcept
{
    int n = 0;
    for (int i = 0; i < base::kTracks; ++i)
        n += (v >> i) & 1;
    return n;
}

constexpr int resolvedTracks(int tracks) noexcept
{
    if (tracks == -1 || tracks == -2)
        return 0xffff;
    if (tracks == -3)
        return 0;
    return std::clamp(tracks, 0, 0xffff);
}

constexpr bool trackOn(int tracks, int track1) noexcept
{
    return ((resolvedTracks(tracks) >> (track1 - 1)) & 1) != 0;
}

// The looper SPEED as the strip shows it: the knob's own position when SPEED sits on X or Y, else the speed inverted
// back to the knob range (a 0.47 half-span with a small deadband at 1x).
int looperSpeedPct(const viewmodel::XyFxView& m) noexcept
{
    float norm = 0.5f;
    if (m.xParam == kLooperSpeedKnob)
        norm = m.x;
    else if (m.yParam == kLooperSpeedKnob)
        norm = m.y;
    else
    {
        const float r = std::clamp(m.looperSpeed, -2.0f, 2.0f);
        if (r < 1.0f)
            norm = ((r + 2.0f) / 3.0f) * 0.47f;
        else if (r > 1.0f)
            norm = 0.53f + (r - 1.0f) * 0.47f;
        else
            norm = 0.5f;
    }
    return std::clamp(static_cast<int>(std::lround(std::clamp(norm, 0.0f, 1.0f) * 100.0f)), 0, 100);
}

std::string_view tracksName(int tracks, char* buf, std::size_t n) noexcept
{
    switch (tracks)
    {
    case -1:
        return "OUTPUT";
    case -2:
        return "GROUP A";
    case -3:
        return "GROUP B";
    case 0:
        return "BYPASS";
    default:
        break;
    }
    std::snprintf(buf, n, "%d/16 TRACKS", popcount16(std::clamp(tracks, 0, 0xffff)));
    return buf;
}

std::string_view knobName(int knob, bool looper, char* buf, std::size_t n) noexcept
{
    if (knob < 0)
        return knob == -2 ? std::string_view("OFF") : std::string_view("AUTO");
    if (looper)
    {
        static constexpr std::array<std::string_view, 3> names{"LENGTH", "DIRECTION", "SPEED"};
        if (knob < 3)
            return names[static_cast<std::size_t>(knob)];
    }
    std::snprintf(buf, n, "KNOB %d", knob + 1);
    return buf;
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
        viewmodel::XyFxView empty{};
        const auto& m = v != nullptr ? *v : empty;

        dl.fill(kBody, p.bg);
        drawTargetPill(dl, p, m.targetRack);
        if (advanced())
        {
            buildAdvanced(dl, p, m);
            return;
        }

        dl.fill(kPad, p.surface2, tk::radiusM);
        dl.stroke(kPad, m.bypass ? p.border : (m.active ? p.accent : p.border), m.active && ! m.bypass ? 2.0f : 1.0f,
                  tk::radiusM);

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
        const std::string_view out = m.outputName.empty() ? viewmodel::xyOutputName(m.output) : m.outputName;
        char outTxt[64];
        std::snprintf(outTxt, sizeof(outTxt), "OUTPUT / ROUTING  %.*s", static_cast<int>(out.size()), out.data());
        dl.text(kOutBox.x + kOutBox.w * 0.5f, kOutBox.y + kOutBox.h * 0.5f, Align::Centre, TextStyleId::Body, p.text1,
                outTxt);

        dl.fill(kHint, p.surface1, tk::radiusM);
        dl.stroke(kHint, p.border, 1.0f, tk::radiusM);
        dl.text(kHint.x + 16.0f, kHint.y + 24.0f, Align::Left, TextStyleId::Caption, p.text2,
                "Touch pad: drag to move X/Y. Release posts touch off.");
        dl.text(kHint.x + 16.0f, kHint.y + 48.0f, Align::Left, TextStyleId::Caption, p.text3,
                "Bypass suppresses XY FX processing safely.");
        drawPageTabs(dl, p);
    }

    bool handle(const hal::ControlEvent& e, UiContext&) override
    {
        if (host_ == nullptr)
            return false;
        const auto* v = host_->viewAs<viewmodel::XyFxView>("xyfx");
        viewmodel::XyFxView empty{};
        const auto& m = v != nullptr ? *v : empty;

        if (touch::isTouch(e))
        {
            const float x = touch::x(e);
            const float y = touch::y(e);
            if (e.value == touch::kDown || e.value == touch::kDrag)
            {
                if (! advanced() && (padActive_ || (e.value == touch::kDown && inside(kPad, x, y))))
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
        struct SpecEntry
        {
            std::string_view key;
            ColumnSpec spec;
        };
        using K = ColumnSpec::Kind;
        static constexpr std::array<SpecEntry, 12> kSpecs{{
            {"xyfx.effect", {"EFFECT", K::Integer, 0.0f, 21.0f, false, false, 1.0f, 1.0f, nullptr, nullptr}},
            {"xyfx.x", {"X", K::Integer, 0.0f, 100.0f, false, false, 1.0f, 1.0f, nullptr, nullptr}},
            {"xyfx.y", {"Y", K::Integer, 0.0f, 100.0f, false, false, 1.0f, 1.0f, nullptr, nullptr}},
            {"xyfx.mix", {"WET", K::Integer, 0.0f, 100.0f, false, false, 1.0f, 1.0f, nullptr, nullptr}},
            {"xyfx.hold", {"HOLD", K::Enum, 0.0f, 1.0f, false, false, 1.0f, 1.0f, nullptr, nullptr}},
            {"xyfx.output", {"OUTPUT", K::Integer, 0.0f, 15.0f, false, false, 1.0f, 1.0f, nullptr, nullptr}},
            {"xyfx.xParam", {"X KNOB", K::Integer, -2.0f, 11.0f, false, false, 1.0f, 1.0f, nullptr, nullptr}},
            {"xyfx.yParam", {"Y KNOB", K::Integer, -2.0f, 11.0f, false, false, 1.0f, 1.0f, nullptr, nullptr}},
            {"xyfx.release", {"RELEASE", K::Integer, 0.0f, 4000.0f, false, false, 10.0f, 1.0f, nullptr, nullptr}},
            {"xyfx.option", {"OPTION", K::Integer, 0.0f, 127.0f, false, false, 1.0f, 1.0f, nullptr, nullptr}},
            {"xyfx.tracks", {"TRACKS", K::Integer, -3.0f, 65535.0f, false, false, 1.0f, 1.0f, nullptr, nullptr}},
            {"xyfx.looperSpeed", {"LOOP SPD", K::Integer, 0.0f, 100.0f, false, false, 1.0f, 1.0f, nullptr, nullptr}},
        }};
        for (const auto& entry : kSpecs)
            if (entry.key == key)
                return &entry.spec;
        return nullptr;
    }

    void stripColumn(int column0, ParamColumnModel& c) const override
    {
        const auto* v = host_ != nullptr ? host_->viewAs<viewmodel::XyFxView>("xyfx") : nullptr;
        viewmodel::XyFxView empty{};
        const auto& m = v != nullptr ? *v : empty;
        char buf[40];
        if (! advanced())
        {
            switch (column0)
            {
            case 0:
                c.value = static_cast<float>(m.effect);
                {
                    const std::string_view name = m.effectName.empty() ? std::string_view("FX") : m.effectName;
                    std::snprintf(buf, sizeof(buf), "%.*s", static_cast<int>(std::min<std::size_t>(name.size(), 12u)),
                                  name.data());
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
                c.valueText = m.outputName.empty() ? viewmodel::xyOutputName(m.output) : m.outputName;
                break;
            default:
                break;
            }
            return;
        }
        switch (column0)
        {
        case 0:
            c.value = static_cast<float>(m.xParam);
            c.valueText = copyText(0, knobName(m.xParam, m.looper, buf, sizeof(buf)));
            break;
        case 1:
            c.value = static_cast<float>(m.yParam);
            c.valueText = copyText(1, knobName(m.yParam, m.looper, buf, sizeof(buf)));
            break;
        case 2:
            c.value = m.release;
            std::snprintf(buf, sizeof(buf), "%d ms", static_cast<int>(std::lround(m.release)));
            c.valueText = copyText(2, buf);
            break;
        case 3:
            c.value = static_cast<float>(m.option);
            std::snprintf(buf, sizeof(buf), "O%d %d", m.optionIndex + 1, m.option);
            c.valueText = copyText(3, buf);
            break;
        case 4:
            c.value = static_cast<float>(m.tracks);
            c.valueText = copyText(4, tracksName(m.tracks, buf, sizeof(buf)));
            break;
        case 5:
            c.value = static_cast<float>(looperSpeedPct(m));
            std::snprintf(buf, sizeof(buf), "%.2fx", static_cast<double>(m.looperSpeed));
            c.valueText = copyText(5, buf);
            break;
        default:
            break;
        }
    }

    bool stripTurn(int column0, const ColumnSpec&, int detents, bool) override
    {
        if (host_ == nullptr || detents == 0)
            return false;
        const auto* v = host_->viewAs<viewmodel::XyFxView>("xyfx");
        viewmodel::XyFxView empty{};
        const auto& m = v != nullptr ? *v : empty;
        if (! advanced())
        {
            switch (column0)
            {
            case 0:
            {
                const int count = std::max(1, m.effectCount);
                const int next = ((m.effect + detents) % count + count) % count;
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
                host_->command(
                    {"xyfx.mix", std::clamp(static_cast<int>(std::lround(m.mix * 100.0f)) + detents, 0, 100)});
                return true;
            case 4:
                host_->command({"xyfx.hold", m.hold ? 0 : 1});
                return true;
            case 5:
                host_->command({"xyfx.output", std::clamp(m.output + detents, 0, 15)});
                return true;
            default:
                return false;
            }
        }
        switch (column0)
        {
        case 0:
            host_->command({"xyfx.xParam", std::clamp(m.xParam + detents, m.axisOff, m.knobCount - 1)});
            return true;
        case 1:
            host_->command({"xyfx.yParam", std::clamp(m.yParam + detents, m.axisOff, m.knobCount - 1)});
            return true;
        case 2:
            host_->command({"xyfx.release", std::clamp(static_cast<int>(std::lround(m.release)) + detents * 10, 0,
                                                       static_cast<int>(m.releaseMax))});
            return true;
        case 3:
            host_->command({"xyfx.option", std::clamp(m.option + detents, 0, 127), optionIndex()});
            return true;
        case 4:
            host_->command({"xyfx.tracks", std::clamp(resolvedTracks(m.tracks) + detents, 0, 0xffff)});
            return true;
        case 5:
            host_->command({"xyfx.looperSpeed", std::clamp(looperSpeedPct(m) + detents, 0, 100)});
            return true;
        default:
            return false;
        }
    }

private:
    bool advanced() const { return host_ != nullptr && host_->state().sessionMemory.xyFx.advanced; }
    int optionIndex() const { return host_ != nullptr ? host_->state().sessionMemory.xyFx.optionIndex : 0; }
    void setAdvanced(bool on)
    {
        if (host_ == nullptr)
            return;
        host_->state().sessionMemory.xyFx.advanced = on;
        host_->bindStrip(on ? &kXyAdvStrip : &kXyStrip);
    }

    void buildAdvanced(DrawList& dl, const tk::Palette& p, const viewmodel::XyFxView& m) const
    {
        dl.fill(kPad, p.surface2, tk::radiusM);
        dl.stroke(kPad, p.border, 1.0f, tk::radiusM);
        dl.text(kPad.x + 16.0f, kPad.y + 24.0f, Align::Left, TextStyleId::Caption, p.text2, "INPUT TRACKS");
        char tracksBuf[24];
        const auto tracks = tracksName(m.tracks, tracksBuf, sizeof(tracksBuf));
        dl.text(kPad.x + kPad.w - 16.0f, kPad.y + 24.0f, Align::Right, TextStyleId::Caption, p.text3, tracks);
        for (int t = 0; t < base::kTracks; ++t)
        {
            const auto r = trackCell(t);
            const bool on = trackOn(m.tracks, t + 1);
            dl.fill(r, on ? p.accentWeak : p.surface1, tk::radiusS);
            dl.stroke(r, on ? p.accent : p.border, on ? 2.0f : 1.0f, tk::radiusS);
            char num[8];
            std::snprintf(num, sizeof(num), "%d", t + 1);
            dl.text(r.x + r.w * 0.5f, r.y + r.h * 0.5f, Align::Centre, TextStyleId::BodyStrong, on ? p.text1 : p.text3,
                    num);
        }
        static constexpr std::array<std::string_view, 4> kModes{"OUTPUT", "ALL", "GROUP A", "GROUP B"};
        static constexpr std::array<int, 4> kModeValues{-1, 0xffff, -2, -3};
        for (int i = 0; i < 4; ++i)
        {
            const auto r = trackMode(i);
            const bool on = m.tracks == kModeValues[static_cast<std::size_t>(i)];
            dl.fill(r, on ? p.accentWeak : p.surface3, tk::radiusS);
            dl.stroke(r, on ? p.accent : p.border, on ? 2.0f : 1.0f, tk::radiusS);
            dl.text(r.x + r.w * 0.5f, r.y + r.h * 0.5f, Align::Centre, TextStyleId::BodyStrong, on ? p.text1 : p.text2,
                    kModes[static_cast<std::size_t>(i)]);
        }

        char v0[24], v1[24];
        for (int row = 0; row < 8; ++row)
        {
            drawButton(dl, p, advMinus(row), "-");
            drawButton(dl, p, advPlus(row), "+");
            dl.fill(advValue(row), p.surface2, tk::radiusS);
            dl.stroke(advValue(row), p.border, 1.0f, tk::radiusS);
            char text[80];
            switch (row)
            {
            case 0:
                std::snprintf(text, sizeof(text), "X KNOB  %.*s",
                              static_cast<int>(knobName(m.xParam, m.looper, v0, sizeof(v0)).size()),
                              knobName(m.xParam, m.looper, v0, sizeof(v0)).data());
                break;
            case 1:
                std::snprintf(text, sizeof(text), "Y KNOB  %.*s",
                              static_cast<int>(knobName(m.yParam, m.looper, v1, sizeof(v1)).size()),
                              knobName(m.yParam, m.looper, v1, sizeof(v1)).data());
                break;
            case 2:
                std::snprintf(text, sizeof(text), "RELEASE  %d ms", static_cast<int>(std::lround(m.release)));
                break;
            case 3:
                std::snprintf(text, sizeof(text), "OPTION %d/%d  %d", m.optionIndex + 1, m.optionCount, m.option);
                break;
            case 4:
                std::snprintf(text, sizeof(text), "REVERSE  %s", m.reverse ? "ON" : "OFF");
                break;
            case 5:
                std::snprintf(text, sizeof(text), "LIMITER  %s", m.limiter ? "ON" : "OFF");
                break;
            case 6:
                std::snprintf(text, sizeof(text), "TRACKS  %.*s",
                              static_cast<int>(tracksName(m.tracks, tracksBuf, sizeof(tracksBuf)).size()),
                              tracksName(m.tracks, tracksBuf, sizeof(tracksBuf)).data());
                break;
            case 7:
                std::snprintf(text, sizeof(text), "LOOPER SPEED  %.2fx", static_cast<double>(m.looperSpeed));
                break;
            default:
                break;
            }
            const auto r = advValue(row);
            dl.text(r.x + r.w * 0.5f, r.y + r.h * 0.5f, Align::Centre, TextStyleId::Body, p.text1, text);
        }
        drawPageTabs(dl, p);
    }

    static void drawTargetPill(DrawList& dl, const tk::Palette& p, int targetRack)
    {
        const bool isRack = targetRack >= 0 && targetRack < base::kRacks;
        dl.fill(kTargetPill, isRack ? p.accentWeak : p.surface2, tk::radiusS);
        dl.stroke(kTargetPill, isRack ? p.accent : p.border, isRack ? 2.0f : 1.0f, tk::radiusS);
        char txt[24];
        if (isRack)
            std::snprintf(txt, sizeof(txt), "TARGET: R%02d", targetRack + 1);
        else
            std::snprintf(txt, sizeof(txt), "TARGET: MASTER");
        dl.text(kTargetPill.x + kTargetPill.w * 0.5f, kTargetPill.y + kTargetPill.h * 0.5f, Align::Centre,
                TextStyleId::BodyStrong, p.text1, txt);
    }

    void openTargetPicker(int targetRack)
    {
        ListRequest req;
        req.title = "XY FX TARGET";
        req.items.reserve(static_cast<std::size_t>(base::kRacks + 1));
        req.items.push_back({"MASTER", {}, {}, -1});
        for (int r = 0; r < base::kRacks; ++r)
            req.items.push_back({kRackTargetLabels[static_cast<std::size_t>(r)], {}, {}, r});
        req.current = std::clamp(targetRack + 1, 0, base::kRacks);
        ScreenHost* host = host_;
        req.onChoose = [host](int, const ListItem& it) { host->command({cmd::kXyFxSetTargetRack, it.value, 0, 0}); };
        host_->showPopup(std::make_unique<ListPopup>(std::move(req)));
    }

    void drawPageTabs(DrawList& dl, const tk::Palette& p) const
    {
        const bool adv = advanced();
        drawTab(dl, p, kPagePerform, "PERFORM", ! adv);
        drawTab(dl, p, kPageAdvanced, "ADVANCED", adv);
    }

    static void drawTab(DrawList& dl, const tk::Palette& p, const RectF& r, std::string_view label, bool on)
    {
        dl.fill(r, on ? p.accentWeak : p.surface2, tk::radiusS);
        dl.stroke(r, on ? p.accent : p.border, on ? 2.0f : 1.0f, tk::radiusS);
        dl.text(r.x + r.w * 0.5f, r.y + r.h * 0.5f, Align::Centre, TextStyleId::BodyStrong, on ? p.text1 : p.text2,
                label);
    }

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

    const char* copyText(int slot, std::string_view text) const
    {
        auto& dst = text_[static_cast<std::size_t>(slot)];
        std::snprintf(dst.data(), dst.size(), "%.*s",
                      static_cast<int>(std::min<std::size_t>(text.size(), dst.size() - 1)), text.data());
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
        if (touchOn && ! touchSent_)
        {
            host_->command({"xyfx.touch", 1});
            touchSent_ = true;
        }
    }

    bool handleTap(float x, float y, const viewmodel::XyFxView& m)
    {
        if (inside(kTargetPill, x, y))
        {
            openTargetPicker(m.targetRack);
            return true;
        }
        if (inside(kPagePerform, x, y) || inside(kPageAdvanced, x, y))
        {
            setAdvanced(inside(kPageAdvanced, x, y));
            return true;
        }
        if (advanced())
            return handleAdvTap(x, y, m);
        if (inside(kFxPrev, x, y) || inside(kFxNext, x, y))
        {
            const int count = std::max(1, m.effectCount);
            const int delta = inside(kFxNext, x, y) ? 1 : -1;
            host_->command({"xyfx.effect", (m.effect + delta + count) % count});
            return true;
        }
        struct ToggleHit
        {
            RectF rect;
            std::string_view id;
            bool cur;
        };
        const std::array<ToggleHit, 4> toggles{{
            {kHoldBtn, "xyfx.hold", m.hold},
            {kLatchBtn, "xyfx.latch", m.latch},
            {kStripBtn, "xyfx.strip", m.strip},
            {kBypassBtn, "xyfx.bypass", m.bypass},
        }};
        for (const auto& t : toggles)
            if (inside(t.rect, x, y))
            {
                host_->command({t.id, t.cur ? 0 : 1});
                return true;
            }
        if (inside(kMixDown, x, y) || inside(kMixUp, x, y))
        {
            const int delta = inside(kMixUp, x, y) ? 5 : -5;
            host_->command({"xyfx.mix", std::clamp(static_cast<int>(std::lround(m.mix * 100.0f)) + delta, 0, 100)});
            return true;
        }
        if (inside(kOutDown, x, y) || inside(kOutUp, x, y))
        {
            host_->command({"xyfx.output", std::clamp(m.output + (inside(kOutUp, x, y) ? 1 : -1), 0, 15)});
            return true;
        }
        if (inside(kPad, x, y))
        {
            sendPad(x, y, true);
            host_->command({"xyfx.touch", 0});
            touchSent_ = false;
            return true;
        }
        return false;
    }

    bool handleAdvTap(float x, float y, const viewmodel::XyFxView& m)
    {
        for (int t = 0; t < base::kTracks; ++t)
            if (inside(trackCell(t), x, y))
            {
                host_->command({"xyfx.tracks", resolvedTracks(m.tracks) ^ (1 << t)});
                return true;
            }
        static constexpr std::array<int, 4> kModeValues{-1, 0xffff, -2, -3};
        for (int i = 0; i < 4; ++i)
            if (inside(trackMode(i), x, y))
            {
                host_->command({"xyfx.tracks", kModeValues[static_cast<std::size_t>(i)]});
                return true;
            }
        for (int row = 0; row < 8; ++row)
        {
            const bool minus = inside(advMinus(row), x, y);
            const bool plus = inside(advPlus(row), x, y);
            const bool value = inside(advValue(row), x, y);
            if (! minus && ! plus && ! value)
                continue;
            const int step = minus ? -1 : 1;
            switch (row)
            {
            case 0:
                host_->command({"xyfx.xParam", std::clamp(m.xParam + step, m.axisOff, m.knobCount - 1)});
                break;
            case 1:
                host_->command({"xyfx.yParam", std::clamp(m.yParam + step, m.axisOff, m.knobCount - 1)});
                break;
            case 2:
                host_->command({"xyfx.release", std::clamp(static_cast<int>(std::lround(m.release)) + step * 10, 0,
                                                           static_cast<int>(m.releaseMax))});
                break;
            case 3:
                if (value && m.optionCount > 1)
                {
                    const int next = (m.optionIndex + 1) % m.optionCount;
                    host_->state().sessionMemory.xyFx.optionIndex = next;
                    host_->command({"xyfx.option", m.optionValues[static_cast<std::size_t>(next)], next});
                }
                else
                    host_->command({"xyfx.option", std::clamp(m.option + step, 0, 127), m.optionIndex});
                break;
            case 4:
                host_->command({"xyfx.reverse", m.reverse ? 0 : 1});
                break;
            case 5:
                host_->command({"xyfx.limiter", m.limiter ? 0 : 1});
                break;
            case 6:
                host_->command({"xyfx.tracks", std::clamp(resolvedTracks(m.tracks) + step, 0, 0xffff)});
                break;
            case 7:
                host_->command({"xyfx.looperSpeed", std::clamp(looperSpeedPct(m) + step, 0, 100)});
                break;
            default:
                break;
            }
            return true;
        }
        return false;
    }

    ScreenHost* host_ = nullptr;
    bool padActive_ = false;
    bool touchSent_ = false;
    mutable std::array<std::array<char, 32>, 6> text_{};
};

} // namespace

std::unique_ptr<Widget> makeXyFx(const ScreenSpec&, const BodyArgs& a)
{
    auto w = std::make_unique<XyFxBody>(a);
    if (a.host != nullptr)
        a.host->bindStrip(a.host->state().sessionMemory.xyFx.advanced ? &kXyAdvStrip : &kXyStrip);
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
