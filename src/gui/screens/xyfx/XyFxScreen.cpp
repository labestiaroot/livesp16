#include "gui/screens/xyfx/XyFxScreenInternal.h"

namespace gui::screens::xyfx
{
namespace detail
{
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

void XyFxBody::build(DrawList& dl, const UiContext& ctx) const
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
    dl.text(kPad.x + kPad.w - 16.0f, kPad.y + 20.0f, Align::Right, TextStyleId::Caption, m.active ? p.play : p.text3,
            m.active ? "ACTIVE" : "IDLE");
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
    dl.text(kFxName.x + kFxName.w * 0.5f, kFxName.y + kFxName.h * 0.5f, Align::Centre, TextStyleId::BodyStrong, p.text1,
            eff);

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

const ColumnSpec* XyFxBody::stripSpec(std::string_view key) const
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

void XyFxBody::stripColumn(int column0, ParamColumnModel& c) const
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

void XyFxBody::buildAdvanced(DrawList& dl, const tk::Palette& p, const viewmodel::XyFxView& m) const
{
    dl.fill(kPad, p.surface2, tk::radiusM);
    dl.stroke(kPad, p.border, 1.0f, tk::radiusM);
    char inHdr[32];
    if (m.targetRack >= 0)
        std::snprintf(inHdr, sizeof(inHdr), "INPUT TRACKS (R%02d)", std::clamp(m.targetRack, 0, base::kRacks - 1) + 1);
    else
        std::snprintf(inHdr, sizeof(inHdr), "INPUT TRACKS");
    dl.text(kPad.x + 16.0f, kPad.y + 24.0f, Align::Left, TextStyleId::Caption, p.text2, inHdr);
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
        {
            const auto tn = tracksName(m.tracks, tracksBuf, sizeof(tracksBuf));
            if (m.targetRack >= 0)
                std::snprintf(text, sizeof(text), "TRACKS (R%02d)  %.*s",
                              std::clamp(m.targetRack, 0, base::kRacks - 1) + 1, static_cast<int>(tn.size()),
                              tn.data());
            else
                std::snprintf(text, sizeof(text), "TRACKS  %.*s", static_cast<int>(tn.size()), tn.data());
            break;
        }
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

void XyFxBody::drawTargetPill(DrawList& dl, const tk::Palette& p, int targetRack)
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

void XyFxBody::drawPageTabs(DrawList& dl, const tk::Palette& p) const
{
    const bool adv = advanced();
    drawTab(dl, p, kPagePerform, "PERFORM", ! adv);
    drawTab(dl, p, kPageAdvanced, "ADVANCED", adv);
}

void XyFxBody::drawTab(DrawList& dl, const tk::Palette& p, const RectF& r, std::string_view label, bool on)
{
    dl.fill(r, on ? p.accentWeak : p.surface2, tk::radiusS);
    dl.stroke(r, on ? p.accent : p.border, on ? 2.0f : 1.0f, tk::radiusS);
    dl.text(r.x + r.w * 0.5f, r.y + r.h * 0.5f, Align::Centre, TextStyleId::BodyStrong, on ? p.text1 : p.text2, label);
}

void XyFxBody::drawButton(DrawList& dl, const tk::Palette& p, const RectF& r, std::string_view label)
{
    dl.fill(r, p.surface3, tk::radiusS);
    dl.stroke(r, p.border, 1.0f, tk::radiusS);
    dl.text(r.x + r.w * 0.5f, r.y + r.h * 0.5f, Align::Centre, TextStyleId::BodyStrong, p.text1, label);
}

void XyFxBody::drawToggle(DrawList& dl, const tk::Palette& p, const RectF& r, std::string_view label, bool on,
                          bool warn)
{
    const auto bg = on ? (warn ? p.warn : p.accentWeak) : p.surface2;
    const auto fg = on ? p.text1 : p.text2;
    dl.fill(r, bg, tk::radiusS);
    dl.stroke(r, on ? (warn ? p.warn : p.accent) : p.border, on ? 2.0f : 1.0f, tk::radiusS);
    dl.text(r.x + r.w * 0.5f, r.y + r.h * 0.5f, Align::Centre, TextStyleId::BodyStrong, fg, label);
}

const char* XyFxBody::copyText(int slot, std::string_view text) const
{
    auto& dst = text_[static_cast<std::size_t>(slot)];
    std::snprintf(dst.data(), dst.size(), "%.*s", static_cast<int>(std::min<std::size_t>(text.size(), dst.size() - 1)),
                  text.data());
    return dst.data();
}
} // namespace detail

std::unique_ptr<Widget> makeXyFx(const ScreenSpec&, const BodyArgs& a)
{
    auto w = std::make_unique<detail::XyFxBody>(a);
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
