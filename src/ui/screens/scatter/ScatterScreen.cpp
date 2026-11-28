// Scatter Performance screen (`id = "scatter"`, parent `"home"`, accessible from Performance / TrackMenu).
// Phase-locked 16-pad rhythmic/temporal performance matrix matching engine::scatter::ScatterEngine
// (<= 1.75 MiB 2-bar ring, zero RT allocations, all touch targets >= 44 lpx on 1280x768 lpx / 800x480 px).
#include "core/model/ClipSlot.h"
#include "engine/EngineApi.h"
#include "ui/descriptors/ModuleSpec.h"
#include "ui/descriptors/PopupSpec.h"
#include "ui/descriptors/ScreenSpec.h"
#include "ui/screens/home/TrackInfo.h"
#include "ui/shell/Layout.h"
#include "ui/shell/ParamAccess.h"
#include "ui/shell/Popup.h"
#include "ui/shell/ShellApi.h"
#include "ui/theme/Draw.h"
#include "ui/widgets/Button.h"
#include "ui/widgets/MagneticDragLock.h"
#include "ui/widgets/Toggle.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <memory>
#include <string_view>

namespace ui
{
namespace
{
namespace tk = ::theme::tokens;
namespace L = layout;
using Kind = io::ControlEvent::Kind;

constexpr RectF kBody{16, L::contentTop, 1248, L::contentH}; // {16, 152, 1248, 456}
constexpr RectF kBtnPattern{28, 160, 260, 52};
constexpr RectF kSliderDepth{300, 160, 256, 52};
constexpr RectF kBtnHold{568, 160, 136, 52};
constexpr RectF kBtnQuantize{716, 160, 224, 52};
constexpr RectF kBtnBarLen{952, 160, 132, 52};
constexpr RectF kBtnPanic{1096, 160, 152, 52};

constexpr std::array<std::string_view, 16> kPatternNames = {
    "1/8 STUTTER", "1/16 STUTTER", "1/32 STUTTER", "1/16 TRIPLET", "1/8 REVERSE", "1/16 REVERSE",
    "SHUFFLE",     "GATE CHOP",    "TAPE STOP",    "PITCH UP",     "PITCH DOWN",  "FREEZE",
    "ROLL ACCEL",  "SWING STUT",   "HALF TIME",    "DOUBLE TIME",
};

constexpr std::array<std::string_view, 16> kPadShortNames = {
    "1/8 STUT", "1/16 STUT", "1/32 STUT", "1/16 TRIP", "1/8 REV", "1/16 REV", "SHUFFLE",   "GATE",
    "TAPE STP", "PITCH UP",  "PITCH DN",  "FREEZE",    "ROLL",    "SWING",    "HALF TIME", "DBL TIME",
};

constexpr std::array<std::string_view, 5> kQuantizeLabels = {"OFF", "1/16", "BEAT", "1 BAR", "2 BAR"};

constexpr RectF scatterPadRect(int pad0To15) noexcept
{
    const int row = 3 - (pad0To15 / 4); // SP-16 physical pad order: 13..16 top, 1..4 bottom
    const int col = pad0To15 % 4;
    return {28.0f + static_cast<float>(col) * 304.0f, 256.0f + static_cast<float>(row) * 86.0f, 296.0f, 78.0f};
}

class ScatterPanel final : public Widget
{
public:
    explicit ScatterPanel(const WidgetArgs& a) noexcept : shell_(a.shell), state_(a.state)
    {
        if (a.params != nullptr)
        {
            pPattern_ = a.params->find("scatter.pattern");
            pDepth_ = a.params->find("scatter.depth");
            pHold_ = a.params->find("scatter.hold");
            pQuantize_ = a.params->find("scatter.quantize");
            pBarLength_ = a.params->find("scatter.barLength");
            pActivePad_ = a.params->find("scatter.activePad");
        }
    }

    RectF bounds() const noexcept override { return kBody; }

    void build(DrawList& dl, const UiContext& ctx) const override
    {
        const auto& p = ctx.palette;
        const std::uint32_t accent = shell_ != nullptr && state_ != nullptr
                                         ? theme::trackColour(m1::padColour(*shell_, state_->selectedTrack))
                                         : p.accent;

        dl.fill(kBody, p.surface1, tk::radiusM);
        dl.stroke(kBody, active_ ? accent : p.border, active_ ? tk::borderTrackFrame : 1.0f, tk::radiusM);
        draw::hline(dl, kBody.x + 12, kBody.right() - 12, 246.0f, p.border);

        // Header controls (all >= 44 lpx height/width)
        const int pat = currentPattern();
        patBtnBuf_.format("PAT: %.*s", 14, kPatternNames[static_cast<std::size_t>(pat)].data());
        Button::draw(dl, ctx, kBtnPattern, {patBtnBuf_.view(), ButtonStyle::Plain, false, false, false});

        // Depth draggable bar (with MagneticDragLock 0.25x Fine-Scrub)
        const float depth = currentDepth();
        dl.fill(kSliderDepth, p.surface2, tk::radiusS);
        dl.stroke(kSliderDepth, depthDrag_.locked() ? (depthDrag_.fineScrub() ? p.warn : accent) : p.borderStrong,
                  depthDrag_.locked() ? 2.0f : 1.0f, tk::radiusS);
        const float fillW = std::max(6.0f, (kSliderDepth.w - 8.0f) * depth);
        dl.fill({kSliderDepth.x + 4.0f, kSliderDepth.bottom() - 10.0f, fillW, 6.0f}, accent, 3.0f);
        depthBuf_.format("DEPTH %d%%%s", static_cast<int>(std::lround(depth * 100.0f)),
                         depthDrag_.fineScrub() ? " [0.25x]" : "");
        dl.text(kSliderDepth.x + kSliderDepth.w * 0.5f, kSliderDepth.y + 22.0f, Align::Centre, TextStyleId::BodyStrong,
                p.text1, depthBuf_.view());

        const bool hold = currentHold();
        Toggle::draw(dl, ctx, kBtnHold, {"HOLD", hold, false, false, false, p.accent});

        const int q = currentQuantize();
        quantBuf_.format("QNT: %.*s", 8, kQuantizeLabels[static_cast<std::size_t>(q)].data());
        Button::draw(dl, ctx, kBtnQuantize, {quantBuf_.view(), ButtonStyle::Plain, false, false, false});

        const int barLen = currentBarLength();
        barBuf_.format("%d BAR", barLen);
        Button::draw(dl, ctx, kBtnBarLen, {barBuf_.view(), ButtonStyle::Plain, false, false, false});

        Button::draw(dl, ctx, kBtnPanic, {"OFF / PANIC", ButtonStyle::Destructive, ! active_, false, false});

        // Phase-lock telemetry line
        const auto& ph = m1::feedsOf(shell_).playhead();
        const int step = (ph.step & 15) + 1;
        const int beat = ((ph.step >> 2) & 3) + 1;
        phaseBuf_.format("PHASE LOCK: %s · B%d S%02d · %.1f BPM", ph.playing ? "SYNC" : "FREE", beat, step, ph.bpm);
        dl.text(kBody.x + 16, 231.0f, Align::Left, TextStyleId::Caption, ph.playing ? p.play : p.text2,
                phaseBuf_.view());

        if (active_)
            statusBuf_.format("ENGAGED PAD %02d (%.*s)", activePad_ + 1, 14,
                              kPatternNames[static_cast<std::size_t>(pat)].data());
        else
            statusBuf_.set("READY · HOLD OR TAP PAD 1..16");
        dl.text(kBody.right() - 16, 231.0f, Align::Right, TextStyleId::Caption, active_ ? accent : p.text2,
                statusBuf_.view());

        // 16 Performance Trigger Pads (4 x 4)
        for (int pad = 0; pad < 16; ++pad)
        {
            const auto r = scatterPadRect(pad);
            const std::uint32_t padCol = theme::trackColour(pad + 1);
            const bool isEngaged = active_ && activePad_ == pad;
            const bool isSelectedPat = pat == pad;

            dl.fill(r, isEngaged ? theme::withOpacity(padCol, 0.28f) : p.surface2, tk::radiusS);
            dl.stroke(r, isEngaged ? padCol : (isSelectedPat ? p.accent : p.borderStrong),
                      isEngaged ? 2.5f : (isSelectedPat ? 1.5f : 1.0f), tk::radiusS);

            // Top color strip indicator
            dl.fill({r.x + 8.0f, r.y + 6.0f, r.w - 16.0f, 4.0f}, isEngaged ? padCol : theme::withOpacity(padCol, 0.45f),
                    2.0f);

            padNumBuf_.format("%02d", pad + 1);
            dl.text(r.x + 14.0f, r.y + 28.0f, Align::Left, TextStyleId::Caption, isEngaged ? p.text1 : p.text3,
                    padNumBuf_.view());
            dl.text(r.right() - 14.0f, r.y + 28.0f, Align::Right, TextStyleId::Caption, isEngaged ? padCol : p.text3,
                    isEngaged ? "ACTIVE" : (isSelectedPat ? "ARMED" : ""));
            dl.text(r.x + r.w * 0.5f, r.y + 52.0f, Align::Centre, TextStyleId::BodyStrong, p.text1,
                    kPadShortNames[static_cast<std::size_t>(pad)]);
        }
    }

    bool dirty(double) const override { return active_ || m1::feedsOf(shell_).playhead().playing; }

    bool handle(const io::ControlEvent& e, UiContext&) override
    {
        if (shell_ == nullptr)
            return false;

        // Physical Pads 1..16 engage/release Scatter patterns directly
        if (io::isPad(e.control) && (e.kind == Kind::Press || e.kind == Kind::Release))
        {
            const int pad0 = io::indexOf(e.control) - 1;
            if (pad0 < 0 || pad0 >= 16)
                return false;
            if (e.kind == Kind::Press)
            {
                triggerPad(pad0);
                return true;
            }
            if (! currentHold() && active_ && activePad_ == pad0)
            {
                releaseScatter();
                return true;
            }
            return false;
        }

        // Physical BAR 1..4 select output quantization presets
        if (e.kind == Kind::Press && e.control >= io::Control::Bar1 && e.control <= io::Control::Bar4)
        {
            const int q = static_cast<int>(e.control) - static_cast<int>(io::Control::Bar1);
            setQuantize(q);
            return true;
        }

        if (e.control == io::Control::Selector && e.kind == Kind::Turn)
        {
            const int next = std::clamp(currentPattern() + (e.value > 0 ? 1 : -1), 0, 15);
            setPattern(next);
            return true;
        }
        if (e.control == io::Control::SelectorPush && e.kind == Kind::Press)
        {
            if (active_)
                releaseScatter();
            else
                setHold(! currentHold());
            return true;
        }

        if (touch::isTouch(e))
        {
            const float x = touch::x(e), y = touch::y(e);
            if (e.value == touch::kDrag && depthDrag_.locked())
            {
                depthDrag_.drag(x, y, state_ != nullptr && state_->shift);
                setDepth(depthDrag_.value01());
                return true;
            }
            if (e.value == touch::kUp)
            {
                if (depthDrag_.locked())
                {
                    depthDrag_.end(x, y);
                    return true;
                }
                if (touchPad_ >= 0)
                {
                    if (! currentHold() && active_ && activePad_ == touchPad_)
                        releaseScatter();
                    touchPad_ = -1;
                    return true;
                }
                return false;
            }
            if (e.value == touch::kDown)
            {
                if (contains(kBtnPattern, x, y))
                {
                    openPatternPicker();
                    return true;
                }
                if (contains(kSliderDepth, x, y))
                {
                    depthDrag_.begin(0, DragAxis::Horizontal, x, y, currentDepth(), kSliderDepth.w - 16.0f);
                    return true;
                }
                if (contains(kBtnHold, x, y))
                {
                    setHold(! currentHold());
                    return true;
                }
                if (contains(kBtnQuantize, x, y))
                {
                    openQuantizePicker();
                    return true;
                }
                if (contains(kBtnBarLen, x, y))
                {
                    setBarLength(currentBarLength() == 1 ? 2 : 1);
                    return true;
                }
                if (contains(kBtnPanic, x, y))
                {
                    releaseScatter();
                    return true;
                }
                for (int pad = 0; pad < 16; ++pad)
                {
                    if (contains(scatterPadRect(pad), x, y))
                    {
                        touchPad_ = pad;
                        if (currentHold() && active_ && activePad_ == pad)
                            releaseScatter();
                        else
                            triggerPad(pad);
                        return true;
                    }
                }
                return contains(kBody, x, y);
            }
        }
        return false;
    }

private:
    int currentPattern() const noexcept
    {
        if (pPattern_ != nullptr && shell_ != nullptr)
            return std::clamp(static_cast<int>(std::lround(shell_->values().get(*pPattern_, sceneScope()))), 0, 15);
        return pattern_;
    }
    void setPattern(int p) noexcept
    {
        pattern_ = std::clamp(p, 0, 15);
        if (pPattern_ != nullptr && shell_ != nullptr)
            shell_->values().set(*pPattern_, sceneScope(), static_cast<float>(pattern_));
    }
    float currentDepth() const noexcept
    {
        if (pDepth_ != nullptr && shell_ != nullptr)
            return std::clamp(shell_->values().get(*pDepth_, sceneScope()) / 100.0f, 0.0f, 1.0f);
        return depth_;
    }
    void setDepth(float d) noexcept
    {
        depth_ = std::clamp(d, 0.0f, 1.0f);
        if (pDepth_ != nullptr && shell_ != nullptr)
            shell_->values().set(*pDepth_, sceneScope(), std::round(depth_ * 100.0f));
    }
    bool currentHold() const noexcept
    {
        if (pHold_ != nullptr && shell_ != nullptr)
            return shell_->values().get(*pHold_, sceneScope()) >= 0.5f;
        return hold_;
    }
    void setHold(bool on) noexcept
    {
        hold_ = on;
        if (pHold_ != nullptr && shell_ != nullptr)
            shell_->values().set(*pHold_, sceneScope(), on ? 1.0f : 0.0f);
    }
    int currentQuantize() const noexcept
    {
        if (pQuantize_ != nullptr && shell_ != nullptr)
            return std::clamp(static_cast<int>(std::lround(shell_->values().get(*pQuantize_, sceneScope()))), 0, 4);
        return quantize_;
    }
    void setQuantize(int q) noexcept
    {
        quantize_ = std::clamp(q, 0, 4);
        if (pQuantize_ != nullptr && shell_ != nullptr)
            shell_->values().set(*pQuantize_, sceneScope(), static_cast<float>(quantize_));
    }
    int currentBarLength() const noexcept
    {
        if (pBarLength_ != nullptr && shell_ != nullptr)
            return std::clamp(static_cast<int>(std::lround(shell_->values().get(*pBarLength_, sceneScope()))), 1, 2);
        return barLength_;
    }
    void setBarLength(int bars) noexcept
    {
        barLength_ = bars == 1 ? 1 : 2;
        if (pBarLength_ != nullptr && shell_ != nullptr)
            shell_->values().set(*pBarLength_, sceneScope(), static_cast<float>(barLength_));
    }
    void triggerPad(int pad0) noexcept
    {
        activePad_ = std::clamp(pad0, 0, 15);
        active_ = true;
        setPattern(activePad_);
        if (pActivePad_ != nullptr && shell_ != nullptr)
            shell_->values().set(*pActivePad_, sceneScope(), static_cast<float>(activePad_));
    }
    void releaseScatter() noexcept
    {
        active_ = false;
        activePad_ = -1;
        if (pActivePad_ != nullptr && shell_ != nullptr)
            shell_->values().set(*pActivePad_, sceneScope(), -1.0f);
    }
    std::uint16_t sceneScope() const noexcept
    {
        return state_ != nullptr ? static_cast<std::uint16_t>((state_->scene - 1) & 15) : 0;
    }

    void openPatternPicker()
    {
        ListRequest req;
        req.title = "SCATTER PATTERN";
        req.current = currentPattern();
        for (int i = 0; i < 16; ++i)
            req.items.push_back({kPatternNames[static_cast<std::size_t>(i)], {}, {}, i, true});
        req.onChoose = [this](int, const ListItem& item) { setPattern(item.value); };
        shell_->showList(std::move(req));
    }

    void openQuantizePicker()
    {
        ListRequest req;
        req.title = "OUTPUT QUANTIZE";
        req.current = currentQuantize();
        for (int i = 0; i < static_cast<int>(kQuantizeLabels.size()); ++i)
            req.items.push_back({kQuantizeLabels[static_cast<std::size_t>(i)], {}, {}, i, true});
        req.onChoose = [this](int, const ListItem& item) { setQuantize(item.value); };
        shell_->showList(std::move(req));
    }

    ShellApi* shell_ = nullptr;
    UiState* state_ = nullptr;
    const core::ParamSpec* pPattern_ = nullptr;
    const core::ParamSpec* pDepth_ = nullptr;
    const core::ParamSpec* pHold_ = nullptr;
    const core::ParamSpec* pQuantize_ = nullptr;
    const core::ParamSpec* pBarLength_ = nullptr;
    const core::ParamSpec* pActivePad_ = nullptr;

    int pattern_ = 1; // Stutter16th default
    float depth_ = 1.0f;
    bool hold_ = false;
    int quantize_ = 3;  // 1 BAR phase-locked return default
    int barLength_ = 2; // 2 BAR max ring (<= 1.75 MiB)
    bool active_ = false;
    int activePad_ = -1;
    int touchPad_ = -1;
    MagneticDragLock depthDrag_{};

    mutable FixedText<32> patBtnBuf_{};
    mutable FixedText<24> depthBuf_{};
    mutable FixedText<16> quantBuf_{};
    mutable FixedText<16> barBuf_{};
    mutable FixedText<48> phaseBuf_{};
    mutable FixedText<48> statusBuf_{};
    mutable FixedText<8> padNumBuf_{};
};

std::unique_ptr<Widget> makeScatterPanel(const ScreenSpec&, const WidgetArgs& a)
{
    return std::make_unique<ScatterPanel>(a);
}

constexpr ModuleSpec kScatterModule{"scatter", "SCATTER", "EffectIcon", "scatter.strip", "scatter", 0xFF};
} // namespace
} // namespace ui

APP_REGISTER_WIDGET("ScatterPanel", &ui::makeScatterPanel)
APP_REGISTER_MODULE((ui::kScatterModule))
APP_REGISTER_SCREEN((ui::ScreenSpec{.id = "scatter",
                                    .title = "SCATTER",
                                    .parent = "home",
                                    .body = ui::BodyTemplate::Full,
                                    .contextBar = ui::ContextBarKind::Menu,
                                    .rail = {},
                                    .bodyComponent = "ScatterPanel",
                                    .strip = {"SCATTER", {}}}))
