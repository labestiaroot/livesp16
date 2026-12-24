#include "gui/widgets/Toast.h"

#include "gui/core/Layout.h"
#include "gui/core/Timing.h"

#include <algorithm>

namespace gui
{
namespace
{
namespace tk = ::gui::tokens;
namespace L = layout;

double holdDurationMs(const ToastRequest& req) noexcept
{
    return req.durationMs > 0.0 ? req.durationMs : timing::toastMs;
}

float textWidth(const TextMeasure& m, std::string_view s)
{
    return m ? m(TextStyleId::Label, s) : 8.0f * static_cast<float>(s.size());
}

std::string truncateWithEllipsis(std::string_view text, float maxW, const TextMeasure& m)
{
    if (textWidth(m, text) <= maxW)
        return std::string(text);
    constexpr std::string_view kDots = "...";
    const float dotsW = textWidth(m, kDots);
    if (maxW < dotsW)
        return {};
    std::size_t bestLen = 0;
    std::size_t i = 0;
    while (i < text.size())
    {
        (void)nextCodepoint(text, i);
        if (textWidth(m, text.substr(0, i)) + dotsW <= maxW)
            bestLen = i;
        else
            break;
    }
    std::string out;
    out.reserve(bestLen + kDots.size());
    out.append(text.data(), bestLen);
    out.append(kDots);
    return out;
}
} // namespace

Toast::Toast(ToastRequest request)
    : PopupWidget(PopupSpec::Kind::Toast), req_(std::move(request)), displayText_(req_.text)
{
}

void Toast::tick(double nowMs, const TextMeasure& m, float availLeft, float availRight)
{
    const bool dynamic = availLeft >= 0.0f && availRight >= 0.0f;
    const float leftLimit = dynamic ? (availLeft + L::toastMinPad) : L::toastX;
    const float rightLimit = dynamic ? (availRight - L::toastMinPad) : (L::toastX + L::toastMaxW);
    if (rect_.w == 0 || leftLimit != lastLeft_ || rightLimit != lastRight_)
    {
        lastLeft_ = leftLimit;
        lastRight_ = rightLimit;
        const float padLeft = req_.hasGlyph ? 36.0f : static_cast<float>(tk::space[4]);
        const float padRight = static_cast<float>(tk::space[4]);
        const float padTotal = padLeft + padRight;
        const float fullW = textWidth(m, req_.text) + padTotal;
        const float availW = std::max(0.0f, rightLimit - leftLimit);
        if (availW <= 0.0f)
        {
            rect_ = {leftLimit, L::toastY, 0.0f, L::toastH};
            displayText_.clear();
        }
        else if (dynamic)
        {
            const float w = std::min(availW, fullW);
            float x0 = L::toastX;
            if (x0 < leftLimit)
                x0 = leftLimit;
            if (x0 + w > rightLimit)
                x0 = std::max(leftLimit, rightLimit - w);
            rect_ = {x0, L::toastY, w, L::toastH};
            displayText_ = fullW > availW ? truncateWithEllipsis(req_.text, std::max(0.0f, availW - padTotal), m)
                                          : std::string(req_.text);
        }
        else
        {
            const float w = std::min(L::toastMaxW, fullW);
            rect_ = {L::toastX, L::toastY, w, L::toastH};
            displayText_ = fullW > L::toastMaxW
                               ? truncateWithEllipsis(req_.text, std::max(0.0f, L::toastMaxW - padTotal), m)
                               : std::string(req_.text);
        }
    }
    if (req_.progress >= 0 && req_.progress < 1)
        return; // a running job keeps its toast
    if (doneAtMs_ < 0)
        doneAtMs_ = req_.progress >= 1 ? nowMs : openedMs;
    if (nowMs - doneAtMs_ >= holdDurationMs(req_) + tk::motionFastMs)
        closed = true;
}

float Toast::opacity(double nowMs) const noexcept
{
    if (doneAtMs_ < 0)
        return 1.0f;
    const double fadeStart = doneAtMs_ + holdDurationMs(req_);
    return nowMs < fadeStart ? 1.0f : 1.0f - theme::progress(nowMs, fadeStart, tk::motionFastMs);
}

bool Toast::dirty(double nowMs) const
{
    return doneAtMs_ >= 0 && nowMs >= doneAtMs_ + holdDurationMs(req_);
}

bool Toast::handle(const hal::ControlEvent& e, UiContext&)
{
    if (! touch::isTouch(e) || e.value != touch::kDown || ! hitTest(touch::x(e), touch::y(e)))
        return false; // never takes focus: everything else passes through
    closed = true;
    if (req_.onClick)
        req_.onClick();
    return true;
}

void Toast::build(DrawList& dl, const UiContext& ctx) const
{
    if (rect_.w <= 0.0f)
        return;
    const auto p = theme::faded(ctx.palette, opacity(ctx.nowMs));
    const float rad = std::clamp(ctx.style.cornerRadius, 0.0f, static_cast<float>(tk::radiusM));
    const auto& r = rect_;
    dl.fill(r, p.surface3, rad);
    const auto borderCol = req_.hasGlyph && req_.glyph == glyph::Kind::Caution ? p.warn : p.borderStrong;
    dl.stroke(r, borderCol, ctx.style.outlineWidth, rad);
    float tx = r.x + tk::space[4];
    if (req_.hasGlyph)
    {
        const auto ink =
            req_.glyph == glyph::Kind::Check ? p.play : (req_.glyph == glyph::Kind::Caution ? p.warn : p.text2);
        glyph::draw(dl, req_.glyph, r.x + 12, r.y + (r.h - tk::sizeIconS) / 2, tk::sizeIconS, ink);
        tx = r.x + 36;
    }
    dl.text(tx, r.y + r.h / 2, Align::Left, TextStyleId::Label, p.text1, displayText_);
    if (req_.progress >= 0)
    {
        dl.fill({r.x + 16, r.y + r.h - 4, r.w - 32, 2}, p.border, 0);
        dl.fill({r.x + 16, r.y + r.h - 4, (r.w - 32) * std::clamp(req_.progress, 0.0f, 1.0f), 2}, p.accent, 0);
    }
}

float Toast::drawCautionChip(DrawList& dl, const UiContext& ctx, float right, std::string_view text)
{
    const auto& p = ctx.palette;
    const float rad = std::clamp(ctx.style.cornerRadius, 0.0f, static_cast<float>(tk::radiusM));
    const float w =
        (ctx.measure ? ctx.measure(TextStyleId::Caption, text) : 7.5f * static_cast<float>(text.size())) + 48;
    const RectF r{right - w, L::chipY, w, L::chipH};
    dl.fill(r, p.surface2, rad);
    dl.stroke(r, p.warn, ctx.style.outlineWidth, rad);
    glyph::draw(dl, glyph::Kind::Caution, r.x + 10, r.y + (r.h - tk::sizeIconS) / 2, tk::sizeIconS, p.warn);
    dl.text(r.x + 32, r.y + r.h / 2, Align::Left, TextStyleId::Caption, p.text1, text);
    return r.x;
}
} // namespace gui
