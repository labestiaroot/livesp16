#include "gui/screens/utility/SettingsBody.h"

#include "gui/theme/Draw.h"
#include "gui/widgets/Button.h"
#include "gui/widgets/ListRow.h"
#include "gui/widgets/Scrollbar.h"

#include <algorithm>
#include <cmath>

namespace gui::screens::utility
{
namespace
{
bool sameSystemInfo(const viewmodel::SystemInfoTelemetry& a, const viewmodel::SystemInfoTelemetry& b) noexcept
{
    const float aDsp = std::isfinite(a.dspLoadPct) ? a.dspLoadPct : -1.0f;
    const float bDsp = std::isfinite(b.dspLoadPct) ? b.dspLoadPct : -1.0f;
    return a.activeVoices == b.activeVoices && a.maxVoices == b.maxVoices && a.activeChains == b.activeChains &&
           a.maxChains == b.maxChains && std::fabs(aDsp - bDsp) < 0.05f && a.internalFreeBytes == b.internalFreeBytes &&
           a.internalTotalBytes == b.internalTotalBytes && a.usbFreeBytes == b.usbFreeBytes &&
           a.usbTotalBytes == b.usbTotalBytes && a.usbMounted == b.usbMounted && a.ramFreeBytes == b.ramFreeBytes &&
           a.ramTotalBytes == b.ramTotalBytes;
}
} // namespace

bool SettingsBody::dirty(double) const
{
    const auto* v = view();
    if (host_ != nullptr && effectiveDevMode() != devMode_)
        return true;
    if (host_ != nullptr && isChannelMapPage() && currentMidiMapMode() != drawnMidiMapMode_)
        return true;
    if (host_ != nullptr && page_ == "utility.info")
    {
        const auto* sysInfo = host_->viewAs<viewmodel::SystemInfoTelemetry>(viewmodel::kSystemInfoView);
        const bool hasSysInfo = sysInfo != nullptr;
        if (hasSysInfo != drawnHasSysInfo_ || (hasSysInfo && ! sameSystemInfo(*sysInfo, drawnSysInfo_)))
            return true;
    }
    // Interface LATENCY / DRIFT / DROPS change while an external USB interface runs.
    return v != nullptr && formatLiveText(*v).view() != drawnLive_.view();
}

FixedText<256> SettingsBody::formatLiveText(const UtilityView& v) noexcept
{
    FixedText<256> out{};
    out.format("%.*s|%.*s|%.*s|%.*s|%.*s", static_cast<int>(v.interfaceState.size()), v.interfaceState.data(),
               static_cast<int>(v.interfaceLatency.size()), v.interfaceLatency.data(),
               static_cast<int>(v.interfaceDrift.size()), v.interfaceDrift.data(),
               static_cast<int>(v.interfaceDrops.size()), v.interfaceDrops.data(),
               static_cast<int>(v.interfaceRouting.size()), v.interfaceRouting.data());
    return out;
}

void SettingsBody::build(DrawList& dl, const UiContext& ctx) const
{
    const auto& p = ctx.palette;
    const float rad = std::min(ctx.style.cornerRadius, 2.0f);
    if (host_ != nullptr && effectiveDevMode() != devMode_)
        const_cast<SettingsBody*>(this)->refreshForDevMode();
    if (host_ != nullptr && isChannelMapPage() && currentMidiMapMode() != drawnMidiMapMode_)
        const_cast<SettingsBody*>(this)->rebuildRows();
    if (drawSidebar_)
        drawCategorySidebar(dl, ctx, categoryIndexFor(page_));
    if (const auto* v = view())
        drawnLive_ = formatLiveText(*v);
    if (host_ != nullptr && page_ == "utility.info")
    {
        const auto* sysInfo = host_->viewAs<viewmodel::SystemInfoTelemetry>(viewmodel::kSystemInfoView);
        drawnHasSysInfo_ = sysInfo != nullptr;
        if (sysInfo != nullptr)
            drawnSysInfo_ = *sysInfo;
    }
    // Right pane header inside 2-Pane Modal.
    dl.fill(kPaneHeader, p.surface2, rad);
    dl.stroke(kPaneHeader, p.borderStrong, ctx.style.outlineWidth, rad);
    const float hdrCy = kPaneHeader.y + kPaneHeader.h * 0.5f;
    dl.text(kPaneHeader.x + 20, hdrCy, Align::Left, TextStyleId::Title, p.text1, title_);
    if (isCategory(page_))
        note_.format("%d setting%s", settings_, settings_ == 1 ? "" : "s");
    else
        note_.set(pageNote(page_));
    const bool showResetBtn = isChannelMapPage();
    const float noteRight = showResetBtn ? (kPaneResetBtn.x - 16.0f) : (kPaneHeader.right() - 20.0f);
    dl.text(noteRight, hdrCy, Align::Right, TextStyleId::Caption, p.text2, note_.view());
    if (showResetBtn)
        Button::draw(dl, ctx, kPaneResetBtn, {"RESET", ButtonStyle::Plain});
    float y = kListY;
    int shown = 0;
    for (int i = first_; i < static_cast<int>(rows_.size()); ++i)
    {
        const auto& row = rows_[static_cast<std::size_t>(i)];
        const bool head = row.kind == SettingsRow::Kind::Header;
        const float h = head ? kHeaderH : kRowH;
        if (y + h > kListBottom + 0.5f)
            break;
        const RectF r{kX, y, kW, h};
        ListRowModel m;
        m.label = row.label;
        m.header = head;
        m.zebra = zebra_[static_cast<std::size_t>(i)]; // per section, so a row keeps its fill while scrolling
        m.disabled = ! head && ! available(row);
        m.focused = i == focus_ && ! head && ! m.disabled;
        m.opens = row.kind == SettingsRow::Kind::Action && ! row.opens.empty();
        m.labelX = 24;
        m.valueX = kCellX + 8 - kX; // the editing cell starts 8 lpx before this
        const bool editingHere = editing_ && i == focus_;
        char* buf = text_[static_cast<std::size_t>(shown % kMaxShown)];
        int len = 0;
        if (! head)
            len = valueText(row, editingHere ? editValue_ : currentValue(row), buf, kTextN);
        const std::string_view value(buf, static_cast<std::size_t>(std::clamp(len, 0, kTextN - 1)));
        if (editingHere)
        {
            m.editing = true;
            m.value = value;
        }
        ListRow::draw(dl, ctx, r, m);
        if (row.kind == SettingsRow::Kind::Value || row.kind == SettingsRow::Kind::Info)
            if (! editingHere)
                draw::vline(dl, kDividerX, y + 8, y + h - 8, p.border);
        if (! editingHere && ! value.empty())
            dl.text(kValueX, y + h / 2, Align::Left, TextStyleId::Body,
                    m.disabled ? p.text3 : (m.focused ? p.text1 : p.text2), value);
        if (! head && experimental(row, editingHere ? editValue_ : currentValue(row)))
            dl.text(kX + kW - 16, y + h / 2, Align::Right, TextStyleId::Caption, p.warn, "EXPERIMENTAL");
        if (row.track > 0)
            dl.fill({kX + 12, y + 12, 4, 20}, theme::trackColour(row.track), 1);
        y += h;
        ++shown;
    }
    ScrollbarModel sm;
    sm.total = static_cast<float>(rows_.size());
    sm.visible = static_cast<float>(shown);
    sm.first = static_cast<float>(first_);
    Scrollbar::draw(dl, ctx, kScrollbarRect, sm);
}
} // namespace gui::screens::utility
