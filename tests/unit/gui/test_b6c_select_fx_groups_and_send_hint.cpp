// PR-B6C Pass 2 Forensic GUI QA (app::gui — tests_gui):
//   - fx::effectGroupOf classification across all 24 built-in effects and all 5 scopes (Track, Rack, Send A, Send B,
//     Master), zero orphans, preserving capture-media fx.type (registration) and referenceOrder() orderings.
//   - FxSelectPopup: 3 tabs "STOCK (N)" / "STUDIO (N)" / "PLUGIN (N)" with exact counts, auto-selecting the current
//     effect's group on open (defaulting to Stock when NONE), [OFF / NONE] unloading by BOTH touch and rotary (index
//     0), tab filtering across all 5 scopes (touch, SHIFT+Selector, Tab), PLUGIN picker redirect, empty group fallback,
//     original list index preservation, and 4-lpx grid + zero overlap audit over rendered DrawList geometry/text.
//   - KnobStrip / ShellStrip / ShellInput / ParamColumn: holding step(s) + clean tap on locked column cycles
//     STEP -> LATCH (Mixer, allowRing=false) and STEP -> LATCH -> RING (Track FX 1..3 prefixes fx1./fx2./trk2..5.,
//     allowRing=true), draws "LATCH" / "RING" mod pill badge, emits "Lock mode: ..." toast, and refuses to cycle on
//     vertical/horizontal strip drag, unlocked column tap, or tap without a held step.
//   - MixerScreen maybeShowSendHint & stripTurn: Track + Rack Send A/B, strict 4-level priority matrix
//     (1: Rack muted > 2: Send Return 0 > 3: Empty Send FX chain > 4: Post-fader Vol 0), 3000 ms caution toast
//     (glyph::Kind::Caution + pal.warn border/glyph), (bus, reason, rack) anti-spam throttling, and resets on layer
//     switch, screen reopen, send <= 0 (including NaN/-Inf), reason == 0, and missing MixerView.
//
// Headless: no sleeps, no hardware, no static source string checks.
#include "base/Limits.h"
#include "domain/Performer.h"
#include "engine/fx/FxModel.h"
#include "fx/EffectRegistry.h"
#include "fx/EffectRegistryOrder.h"
#include "fx/effects/Plugin.h"
#include "gui/core/Columns.h"
#include "gui/core/Layout.h"
#include "gui/core/Popup.h"
#include "gui/core/ScreenHost.h"
#include "gui/core/Shell.h"
#include "gui/core/Timing.h"
#include "gui/core/Touch.h"
#include "gui/popups/FxSelectView.h"
#include "gui/render/DrawList.h"
#include "gui/screens/Screens.h"
#include "gui/screens/effects/FxView.h"
#include "gui/screens/home/DeviceChainView.h"
#include "gui/screens/mixer/MixerHelpers.h"
#include "gui/screens/mixer/MixerView.h"
#include "gui/screens/utility/SettingsColumns.h"
#include "gui/theme/Glyphs.h"
#include "gui/theme/Theme.h"
#include "gui/widgets/EffectIcon.h"
#include "gui/widgets/ParamColumn.h"
#include "gui/widgets/Toast.h"
#include "hal/Controls.h"
#include "model/Enums.h"
#include "params/Params.h"
#include "viewmodel/DeviceMatrixView.h"
#include "viewmodel/MixerView.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace
{
namespace L = gui::layout;
namespace tk = gui::tokens;
using Kind = hal::ControlEvent::Kind;

float fixedMeasure(gui::TextStyleId style, std::string_view s)
{
    const float charW = style == gui::TextStyleId::Title ? 10.0f : (style == gui::TextStyleId::Caption ? 6.5f : 8.0f);
    return charW * static_cast<float>(s.size());
}

float styleHeight(gui::TextStyleId style) noexcept
{
    switch (style)
    {
    case gui::TextStyleId::Caption:
        return 12.0f;
    case gui::TextStyleId::Label:
        return 14.0f;
    case gui::TextStyleId::Title:
        return 18.0f;
    default:
        return 16.0f;
    }
}

bool rectEq(const gui::RectF& a, const gui::RectF& b) noexcept
{
    return a.x == b.x && a.y == b.y && a.w == b.w && a.h == b.h;
}

bool rectsOverlap(const gui::RectF& a, const gui::RectF& b) noexcept
{
    return a.x < b.right() && b.x < a.right() && a.y < b.bottom() && b.y < a.bottom();
}

gui::RectF textBounds(const gui::DrawList& dl, const gui::DrawCmd& cmd)
{
    const auto text = dl.textOf(cmd);
    const float w = fixedMeasure(cmd.style, text);
    const float h = styleHeight(cmd.style);
    float x0 = cmd.rect.x;
    if (cmd.align == gui::Align::Centre)
        x0 = cmd.rect.x - w * 0.5f;
    else if (cmd.align == gui::Align::Right)
        x0 = cmd.rect.x - w;
    return {x0, cmd.rect.y - h * 0.5f, w, h};
}

const gui::DrawCmd* findTextExact(const gui::DrawList& dl, std::string_view needle)
{
    for (const auto& c : dl.commands())
        if (c.op == gui::DrawCmd::Op::Text && dl.textOf(c) == needle)
            return &c;
    return nullptr;
}

const gui::DrawCmd* findFill(const gui::DrawList& dl, const gui::RectF& r, std::uint32_t argb)
{
    for (const auto& c : dl.commands())
        if (c.op == gui::DrawCmd::Op::Fill && rectEq(c.rect, r) && c.argb == argb)
            return &c;
    return nullptr;
}

const gui::DrawCmd* findStroke(const gui::DrawList& dl, const gui::RectF& r, std::uint32_t argb, float width)
{
    for (const auto& c : dl.commands())
        if (c.op == gui::DrawCmd::Op::Stroke && rectEq(c.rect, r) && c.argb == argb && c.strokeWidth == width)
            return &c;
    return nullptr;
}

std::optional<gui::RectF> findToastPill(const gui::DrawList& dl)
{
    for (const auto& c : dl.commands())
        if (c.op == gui::DrawCmd::Op::Fill && c.rect.y == L::toastY && c.rect.h == L::toastH)
            return c.rect;
    return std::nullopt;
}

int countToastLog(const std::vector<std::string>& log, std::string_view text)
{
    const std::string want = "TOAST " + std::string(text);
    int n = 0;
    for (const auto& line : log)
        if (line == want)
            ++n;
    return n;
}

std::string lastToastLog(const std::vector<std::string>& log)
{
    for (auto it = log.rbegin(); it != log.rend(); ++it)
        if (it->rfind("TOAST ", 0) == 0)
            return it->substr(6);
    return {};
}

// Mirrors app::track::EffectsPart::buildLists() over fx::EffectRegistry::builtin().
struct BuiltSelectCatalog
{
    std::array<std::vector<gui::popups::FxChoice>, 3> choices;
    std::array<std::array<int, 3>, 3> counts{};
    gui::popups::FxSelectView view{};

    BuiltSelectCatalog()
    {
        const auto& reg = fx::EffectRegistry::builtin();
        constexpr std::array<fx::SlotKind, 3> kinds{fx::SlotKind::Insert, fx::SlotKind::Send, fx::SlotKind::Master};
        for (std::size_t k = 0; k < 3; ++k)
        {
            const auto order = fx::referenceOrder(kinds[k]);
            const auto listed = fx::listFor(reg, kinds[k]);
            choices[k].reserve(listed.size() + 1);
            choices[k].push_back({"NONE", "none", false, false, gui::popups::FxGroup::Stock});
            for (const auto* d : listed)
            {
                if (d == nullptr || d->id == "none" || engine::fxbank::effectTypeOf(d->id) == model::EffectType::Off)
                    continue;
                const bool reference = std::find(order.begin(), order.end(), d->id) != order.end();
                const bool plugin = fx::isPluginEffect(*d);
                const auto grp =
                    plugin ? gui::popups::FxGroup::Plugin : static_cast<gui::popups::FxGroup>(fx::effectGroupOf(d->id));
                choices[k].push_back({d->name, gui::iconIdFor(d->id), ! reference, plugin, grp});
                ++counts[k][static_cast<std::size_t>(grp)];
            }
        }
        view.insert = choices[0];
        view.send = choices[1];
        view.master = choices[2];
        view.insertGroupCounts = counts[0];
        view.sendGroupCounts = counts[1];
        view.masterGroupCounts = counts[2];
    }

    int indexOfIcon(std::size_t kindIdx, std::string_view iconId) const
    {
        const auto& vec = choices[kindIdx];
        for (std::size_t i = 0; i < vec.size(); ++i)
            if (vec[i].icon == iconId)
                return static_cast<int>(i);
        return -1;
    }
};

struct CycleCall
{
    std::string key;
    std::uint16_t scope = 0;
    std::uint64_t stepMask = 0;
    bool allowRing = false;
    std::uint8_t outMode = 0;
};

int formatIntSpec(const void*, float v, char* buf, int n) noexcept
{
    return std::snprintf(buf, static_cast<std::size_t>(n > 0 ? n : 0), "%ld", std::lround(v));
}

class B6cParamSource final : public gui::ParamSource
{
public:
    std::vector<CycleCall> cycleCalls;

    B6cParamSource()
    {
        auto makeRackInt = [](std::string_view label)
        {
            return gui::ColumnSpec{
                .label = label,
                .kind = gui::ColumnSpec::Kind::Integer,
                .minValue = 0.0f,
                .maxValue = 127.0f,
                .lockable = false,
                .coarseStep = 1.0f,
                .fineStep = 1.0f,
                .format = &formatIntSpec,
            };
        };
        auto makeRackBool = [](std::string_view label)
        {
            return gui::ColumnSpec{
                .label = label,
                .kind = gui::ColumnSpec::Kind::Bool,
                .minValue = 0.0f,
                .maxValue = 1.0f,
                .lockable = false,
                .coarseStep = 1.0f,
                .fineStep = 1.0f,
            };
        };
        auto makeFxLockable = [](std::string_view label)
        {
            return gui::ColumnSpec{
                .label = label,
                .kind = gui::ColumnSpec::Kind::Integer,
                .minValue = 0.0f,
                .maxValue = 127.0f,
                .lockable = true,
                .coarseStep = 1.0f,
                .fineStep = 1.0f,
                .format = &formatIntSpec,
                .defaultValue = 64.0f,
                .hasDefault = true,
            };
        };
        extraSpecs_["rack.volume"] = makeRackInt("VOLUME");
        extraSpecs_["rack.pan"] = makeRackInt("PAN");
        extraSpecs_["rack.sendA"] = makeRackInt("SEND A");
        extraSpecs_["rack.sendB"] = makeRackInt("SEND B");
        extraSpecs_["rack.sendAPreFader"] = makeRackBool("SEND A PRE");
        extraSpecs_["rack.sendBPreFader"] = makeRackBool("SEND B PRE");
        extraSpecs_["fx1.delay.mix"] = makeFxLockable("FX1 MIX");
        extraSpecs_["fx2.chorus.mix"] = makeFxLockable("FX2 MIX");
        extraSpecs_["trk2.filter.cutoff"] = makeFxLockable("TRK2 CUT");
        extraSpecs_["trk3.delay.mix"] = makeFxLockable("TRK3 MIX");
        extraSpecs_["trk4.delay.mix"] = makeFxLockable("TRK4 MIX");
        extraSpecs_["trk5.delay.mix"] = makeFxLockable("TRK5 MIX");
    }

    const gui::ColumnSpec* spec(std::string_view key) const override
    {
        if (const auto it = extraSpecs_.find(std::string(key)); it != extraSpecs_.end())
            return &it->second;
        if (const auto* c = gui::columns::find(key))
            return c;
        if (const auto* s = gui::screens::utility::findSetting(key))
            return &s->column;
        return nullptr;
    }

    static std::uint16_t normalizeScope(std::string_view key, std::uint16_t scope) noexcept
    {
        if (const auto* p = params::find(key))
            if (p->scope == params::ParamScope::Project)
                return 0u;
        return scope;
    }

    float get(std::string_view key, std::uint16_t scope) const override
    {
        const auto sc = normalizeScope(key, scope);
        if (const auto it = vals_.find({std::string(key), sc}); it != vals_.end())
            return it->second;
        if (const auto* p = params::find(key))
            return static_cast<float>(p->defaultValue);
        if (const auto* s = gui::screens::utility::findSetting(key))
            return s->defaultAt(sc);
        if (const auto it = extraSpecs_.find(std::string(key)); it != extraSpecs_.end())
            return it->second.hasDefault ? it->second.defaultValue : 0.0f;
        return 0.0f;
    }

    void set(std::string_view key, std::uint16_t scope, float value) override
    {
        const auto sc = normalizeScope(key, scope);
        if (const auto* p = params::find(key))
            vals_[{std::string(key), sc}] = static_cast<float>(p->clamp(static_cast<double>(value)));
        else if (const auto* c = spec(key))
            vals_[{std::string(key), sc}] = c->clamp(value);
        else
            vals_[{std::string(key), sc}] = value;
    }

    void setLock(std::string_view key, std::uint16_t scope, int step, float value) override
    {
        if (step < 1 || step > base::kStepsPerPattern)
            return;
        const auto sc = normalizeScope(key, scope);
        if (const auto* c = spec(key))
            value = c->clamp(value);
        auto& slot = locks_[{std::string(key), sc}][static_cast<std::size_t>(step - 1)];
        if (! slot.has_value())
            slot = LockEntry{value, model::LockChange::Revert};
        else
            slot->value = value;
    }

    bool setLockMulti(std::string_view key, std::uint16_t scope, std::uint64_t stepMask, float value) override
    {
        const auto sc = normalizeScope(key, scope);
        if (const auto* c = spec(key))
            value = c->clamp(value);
        auto& slots = locks_[{std::string(key), sc}];
        for (int i = 0; i < base::kStepsPerPattern; ++i)
        {
            if (((stepMask >> i) & std::uint64_t{1}) == 0u)
                continue;
            auto& slot = slots[static_cast<std::size_t>(i)];
            if (! slot.has_value())
                slot = LockEntry{value, model::LockChange::Revert};
            else
                slot->value = value;
        }
        return true;
    }

    bool lockOf(std::string_view key, std::uint16_t scope, int step, float& out) const override
    {
        if (step < 1 || step > base::kStepsPerPattern)
            return false;
        const auto sc = normalizeScope(key, scope);
        const auto it = locks_.find({std::string(key), sc});
        if (it == locks_.end())
            return false;
        const auto& slot = it->second[static_cast<std::size_t>(step - 1)];
        if (! slot.has_value())
            return false;
        out = slot->value;
        return true;
    }

    std::uint8_t lockModeOf(std::string_view key, std::uint16_t scope, int step) const override
    {
        if (step < 1 || step > base::kStepsPerPattern)
            return 0u;
        const auto sc = normalizeScope(key, scope);
        const auto it = locks_.find({std::string(key), sc});
        if (it == locks_.end())
            return 0u;
        const auto& slot = it->second[static_cast<std::size_t>(step - 1)];
        return slot.has_value() ? static_cast<std::uint8_t>(slot->mode) : 0u;
    }

    bool cycleLockMode(std::string_view key, std::uint16_t scope, std::uint64_t stepMask, bool allowRing,
                       std::uint8_t* outMode = nullptr) override
    {
        CycleCall call{};
        call.key = std::string(key);
        call.scope = scope;
        call.stepMask = stepMask;
        call.allowRing = allowRing;

        const auto sc = normalizeScope(key, scope);
        const auto it = locks_.find({std::string(key), sc});
        if (it == locks_.end() || stepMask == 0u)
        {
            cycleCalls.push_back(call);
            return false;
        }
        auto& slots = it->second;
        bool found = false;
        model::LockChange firstMode = model::LockChange::Revert;
        for (int i = 0; i < base::kStepsPerPattern; ++i)
        {
            if (((stepMask >> i) & std::uint64_t{1}) == 0u)
                continue;
            const auto& slot = slots[static_cast<std::size_t>(i)];
            if (! slot.has_value())
                continue;
            if (! found)
            {
                firstMode = slot->mode;
                found = true;
            }
        }
        if (! found)
        {
            cycleCalls.push_back(call);
            return false;
        }
        const model::LockChange next = domain::nextLockChange(firstMode, allowRing);
        for (int i = 0; i < base::kStepsPerPattern; ++i)
        {
            if (((stepMask >> i) & std::uint64_t{1}) == 0u)
                continue;
            auto& slot = slots[static_cast<std::size_t>(i)];
            if (slot.has_value())
                slot->mode = next;
        }
        const auto nextByte = static_cast<std::uint8_t>(next);
        call.outMode = nextByte;
        cycleCalls.push_back(call);
        if (outMode != nullptr)
            *outMode = nextByte;
        return true;
    }

    void clearLocks() { locks_.clear(); }
    void clearCycleLog() { cycleCalls.clear(); }

private:
    struct LockEntry
    {
        float value = 0.0f;
        model::LockChange mode = model::LockChange::Revert;
    };
    using Key = std::pair<std::string, std::uint16_t>;
    using StepLocks = std::array<std::optional<LockEntry>, base::kStepsPerPattern>;
    std::map<std::string, gui::ColumnSpec> extraSpecs_;
    std::map<Key, float> vals_;
    std::map<Key, StepLocks> locks_;
};

class RecordingToastHost final : public gui::ScreenHost
{
public:
    explicit RecordingToastHost(gui::ParamSource& src) : values_(src) {}
    bool open(std::string_view id) override
    {
        page_.id = std::string(id);
        return true;
    }
    void back() override {}
    void home() override {}
    void selectTrack(int t) override { state_.selectedTrack = t; }
    void bindStrip(const gui::StripSpec*) override {}
    using gui::ScreenHost::showToast;
    void showToast(std::string_view text) override
    {
        gui::ToastRequest tr{};
        tr.text = std::string(text);
        toasts.push_back(std::move(tr));
    }
    gui::Toast* showToast(gui::ToastRequest r) override
    {
        toasts.push_back(std::move(r));
        return nullptr;
    }
    void dragColumn(int) override {}
    bool command(const gui::UiCommand&) override { return true; }
    const void* view(std::string_view name) const override
    {
        if (name == "mixer")
            return mixerView;
        return nullptr;
    }
    gui::UiState& state() override { return state_; }
    const gui::EngineFeeds& feeds() const override { return feeds_; }
    gui::ParamSource& values() override { return values_; }
    const gui::ScreenSpec& current() const override { return page_; }

    const gui::screens::MixerView* mixerView = nullptr;
    std::vector<gui::ToastRequest> toasts;

private:
    gui::ParamSource& values_;
    gui::UiState state_{};
    gui::EngineFeeds feeds_{};
    gui::ScreenSpec page_{};
};

struct B6cRig
{
    gui::ScreenRegistry screens;
    gui::BodyRegistry bodies;
    gui::PopupRegistry popups;
    B6cParamSource values;
    std::map<std::string, const void*, std::less<>> views;
    std::vector<gui::UiCommand> cmds;
    std::vector<std::string> log;
    std::unique_ptr<gui::Shell> shell;
    gui::DrawList dl;
    double now = 10000.0;

    B6cRig()
    {
        gui::screens::registerAll(screens, bodies);
        gui::screens::registerPopups(popups);
        screens.add(gui::ScreenSpec{.id = "b6c.insertfx",
                                    .title = "INSERT FX",
                                    .parent = "home",
                                    .body = gui::BodyTemplate::Full,
                                    .contextBar = gui::ContextBarKind::Menu,
                                    .rail = {},
                                    .bodyComponent = {},
                                    .strip = {"INSERT FX",
                                              {"fx1.delay.mix", "fx2.chorus.mix", "trk2.filter.cutoff",
                                               "trk3.delay.mix", "trk4.delay.mix", "trk5.delay.mix"},
                                              0}});
        gui::ShellConfig cfg;
        cfg.screens = &screens;
        cfg.bodies = &bodies;
        cfg.popups = &popups;
        cfg.values = &values;
        cfg.measure = &fixedMeasure;
        cfg.log = [this](const std::string& line) { log.push_back(line); };
        cfg.views = [this](std::string_view name) -> const void*
        {
            const auto it = views.find(name);
            return it == views.end() ? nullptr : it->second;
        };
        cfg.commands = [this](const gui::UiCommand& c)
        {
            cmds.push_back(c);
            if (c.id == "mixer.toggleLayer" && shell)
                shell->state().mixerLayer = (c.a != 0) ? 1 : 0;
            return true;
        };
        shell = std::make_unique<gui::Shell>(std::move(cfg));
    }

    void frame(int count = 1, double dtMs = 16.0)
    {
        for (int i = 0; i < count; ++i)
        {
            now += dtMs;
            dl.clear();
            shell->frame(dl, now);
        }
    }

    void press(hal::Control ctrl, int val = 100)
    {
        shell->dispatch({Kind::Press, ctrl, static_cast<std::int16_t>(val)}, now);
    }

    void release(hal::Control ctrl) { shell->dispatch({Kind::Release, ctrl, 0}, now); }

    void turn(hal::Control ctrl, int detents)
    {
        shell->dispatch({Kind::Turn, ctrl, static_cast<std::int16_t>(detents)}, now);
    }

    void touch(float cx, float cy, std::int16_t phase)
    {
        hal::ControlEvent e{};
        e.kind = Kind::Touch;
        e.control = hal::Control::Screen;
        e.value = phase;
        e.x = static_cast<std::int16_t>(std::lround(cx / gui::touch::kToCanvas));
        e.y = static_cast<std::int16_t>(std::lround(cy / gui::touch::kToCanvas));
        shell->dispatch(e, now);
    }

    void tap(float cx, float cy)
    {
        touch(cx, cy, gui::touch::kDown);
        touch(cx, cy, gui::touch::kUp);
        frame(1, 0.0);
    }

    void tapRect(const gui::RectF& r) { tap(r.x + r.w * 0.5f, r.y + r.h * 0.5f); }
};

gui::RectF selectFxTabRect(int g) noexcept
{
    return {L::gridPopup.x + 24.0f + 308.0f * static_cast<float>(g), L::gridPopup.y + 64.0f, 296.0f, 48.0f};
}

gui::RectF selectFxClearRect() noexcept
{
    return {L::gridPopup.x + 960.0f, L::gridPopup.y + 64.0f, 200.0f, 48.0f};
}

gui::RectF selectFxCellRect(int slot) noexcept
{
    const int c = slot % 5;
    const int r = slot / 5;
    return {L::gridPopup.x + 24.0f + 232.0f * static_cast<float>(c),
            L::gridPopup.y + 124.0f + 164.0f * static_cast<float>(r), 208.0f, 148.0f};
}
} // namespace

// =====================================================================================================================
// 1. fx::effectGroupOf classification across all built-in effects and all 5 scopes
// =====================================================================================================================

TEST_CASE("B6C FX: effectGroupOf classifies every built-in effect with zero orphans across all 5 scopes",
          "[gui][b6c][fx][groups]")
{
    CHECK(static_cast<std::uint8_t>(fx::EffectGroup::Stock) == static_cast<std::uint8_t>(gui::popups::FxGroup::Stock));
    CHECK(static_cast<std::uint8_t>(fx::EffectGroup::Studio) ==
          static_cast<std::uint8_t>(gui::popups::FxGroup::Studio));
    CHECK(static_cast<std::uint8_t>(fx::EffectGroup::Plugin) ==
          static_cast<std::uint8_t>(gui::popups::FxGroup::Plugin));

    const auto& reg = fx::EffectRegistry::builtin();
    const auto& all = reg.all();
    REQUIRE(all.size() == 24u);

    // capture-media fx.type ordering: exact EffectRegistry::builtin() registration order is preserved unchanged.
    constexpr std::array<std::string_view, 24> expectedRegOrder{{
        "autoFilter", "chorus",        "compressor", "distortion", "ducker",      "flanger",  "gainTest", "delay",
        "lofi",       "masterLimiter", "multiDelay", "filter",     "multiReverb", "none",     "eq2",      "phaser",
        "plugin",     "reverb",        "saturator",  "delayBus",   "studioComp",  "studioEq", "utility",  "vpitch",
    }};
    for (std::size_t i = 0; i < expectedRegOrder.size(); ++i)
        CHECK(all[i].id == expectedRegOrder[i]);

    const std::set<std::string_view> expectedStock{"chorus", "flanger", "eq2",        "filter",
                                                   "delay",  "lofi",    "distortion", "compressor",
                                                   "phaser", "ducker",  "reverb",     "delayBus"};
    const std::set<std::string_view> expectedStudio{"autoFilter",  "masterLimiter", "multiDelay",
                                                    "multiReverb", "saturator",     "studioComp",
                                                    "studioEq",    "utility",       "vpitch"};
    const std::set<std::string_view> expectedTest{"none", "gainTest"};

    std::size_t seenStock = 0, seenStudio = 0, seenPlugin = 0, seenTest = 0;
    for (const auto& d : all)
    {
        if (d.featureFlag == fx::kTestEffectFlag)
        {
            CHECK(expectedTest.contains(d.id));
            CHECK(engine::fxbank::effectTypeOf(d.id) == model::EffectType::Off);
            ++seenTest;
            continue;
        }
        const auto mt = engine::fxbank::effectTypeOf(d.id);
        REQUIRE(mt != model::EffectType::Off);
        CHECK(engine::fxbank::effectIdOf(mt) == d.id);

        const auto g = fx::effectGroupOf(d.id);
        if (d.id == "plugin")
        {
            CHECK(g == fx::EffectGroup::Plugin);
            ++seenPlugin;
        }
        else if (expectedStock.contains(d.id))
        {
            CHECK(g == fx::EffectGroup::Stock);
            ++seenStock;
        }
        else
        {
            CHECK(expectedStudio.contains(d.id));
            CHECK(g == fx::EffectGroup::Studio);
            ++seenStudio;
        }
    }
    CHECK(seenTest == 2u);
    CHECK(seenStock == 12u);
    CHECK(seenStudio == 9u);
    CHECK(seenPlugin == 1u);
    CHECK(seenTest + seenStock + seenStudio + seenPlugin == all.size());
    CHECK(fx::effectGroupOf("customExtension") == fx::EffectGroup::Studio);

    // Zero orphans and preserved referenceOrder() across all 5 scopes.
    struct ScopeExpect
    {
        viewmodel::DeviceScope scope;
        fx::SlotKind kind;
        int stockCount;
        int studioCount;
        int pluginCount;
    };
    constexpr std::array<ScopeExpect, 5> scopes{{
        {viewmodel::DeviceScope::Track, fx::SlotKind::Insert, 11, 9, 1},
        {viewmodel::DeviceScope::Scene, fx::SlotKind::Insert, 11, 9, 1},
        {viewmodel::DeviceScope::SendA, fx::SlotKind::Send, 11, 9, 1},
        {viewmodel::DeviceScope::SendB, fx::SlotKind::Send, 11, 9, 1},
        {viewmodel::DeviceScope::Master, fx::SlotKind::Master, 11, 9, 1},
    }};

    for (const auto& sc : scopes)
    {
        CAPTURE(static_cast<int>(sc.scope));
        const auto listed = fx::listFor(reg, sc.kind);
        const auto ref = fx::referenceOrder(sc.kind);
        std::array<int, 3> counts{};
        std::size_t refIdx = 0;
        std::string_view prevRest{};
        bool inRest = false;
        for (const auto* d : listed)
        {
            REQUIRE(d != nullptr);
            CHECK(d->featureFlag != fx::kTestEffectFlag);
            const auto gIdx = static_cast<std::size_t>(fx::effectGroupOf(d->id));
            REQUIRE(gIdx < counts.size());
            ++counts[gIdx];
            if (! inRest && refIdx < ref.size() && d->id == ref[refIdx])
            {
                ++refIdx;
            }
            else
            {
                inRest = true;
                CHECK(prevRest < d->id);
                prevRest = d->id;
            }
        }
        CHECK(refIdx == ref.size());
        CHECK(counts[0] == sc.stockCount);
        CHECK(counts[1] == sc.studioCount);
        CHECK(counts[2] == sc.pluginCount);
        CHECK(counts[0] + counts[1] + counts[2] == static_cast<int>(listed.size()));
    }
}

// =====================================================================================================================
// 2. FxSelectPopup tabs, counts, auto-selection, [OFF / NONE] touch+rotary, picker & empty group
// =====================================================================================================================

TEST_CASE("B6C SELECT FX: 3 tabs with counts, auto-select current group, and [OFF / NONE] via touch & rotary",
          "[gui][b6c][fxselect]")
{
    const auto& pal = gui::theme::palette();
    BuiltSelectCatalog cat;
    const int chorusIdx = cat.indexOfIcon(0, "chorus");
    const int multiReverbIdx = cat.indexOfIcon(0, "multiReverb");
    const int pluginIdx = cat.indexOfIcon(0, "plugin");
    REQUIRE(chorusIdx > 0);
    REQUIRE(multiReverbIdx > 0);
    REQUIRE(pluginIdx > 0);

    // 1. NONE current -> defaults to STOCK tab active, focus_ == 0 on [OFF / NONE], Check glyph on clear button.
    {
        B6cRig rig;
        gui::screens::DeviceSlotView dv{};
        dv.scope = static_cast<int>(viewmodel::DeviceScope::Track);
        dv.bus = 0;
        dv.unit = 0;
        dv.slot.effect = "";
        rig.views["fx.select"] = &cat.view;
        rig.views["fx.deviceSlot"] = &dv;
        REQUIRE(rig.shell->open("device.matrix"));
        rig.frame(1, 0.0);
        REQUIRE(rig.shell->open("fx.select"));
        rig.frame(1, 300.0);

        CHECK(findTextExact(rig.dl, "STOCK (11)") != nullptr);
        CHECK(findTextExact(rig.dl, "STUDIO (9)") != nullptr);
        CHECK(findTextExact(rig.dl, "PLUGIN (1)") != nullptr);
        CHECK(findTextExact(rig.dl, "OFF / NONE") != nullptr);
        CHECK(findFill(rig.dl, selectFxTabRect(0), pal.accent) != nullptr);
        CHECK(findFill(rig.dl, selectFxTabRect(1), pal.surface2) != nullptr);
        CHECK(findFill(rig.dl, selectFxTabRect(2), pal.surface2) != nullptr);
        CHECK(findStroke(rig.dl, selectFxClearRect(), pal.accent, static_cast<float>(tk::borderFocus)) != nullptr);
        CHECK(findTextExact(rig.dl, "CHORUS") != nullptr);
        CHECK(findTextExact(rig.dl, "MULTI REVERB") == nullptr);

        // Immediate rotary push on focus_ == 0 unloads (index 0).
        rig.cmds.clear();
        rig.press(hal::Control::SelectorPush);
        rig.frame(1, 0.0);
        CHECK_FALSE(rig.shell->popupDepth() > 0);
        REQUIRE(rig.cmds.size() == 1u);
        CHECK(rig.cmds[0].id == "device.select");
        CHECK(rig.cmds[0].a == static_cast<int>(viewmodel::DeviceScope::Track));
        CHECK(rig.cmds[0].b == 0);
        CHECK(rig.cmds[0].c == 0);
    }

    // 2. Current effect in STUDIO -> auto-selects STUDIO tab on open, rotary wraps to focus_ == 0 ([OFF / NONE]).
    {
        B6cRig rig;
        gui::screens::DeviceSlotView dv{};
        dv.scope = static_cast<int>(viewmodel::DeviceScope::Track);
        dv.bus = 2;
        dv.unit = 1;
        dv.slot.effect = "multiReverb";
        rig.views["fx.select"] = &cat.view;
        rig.views["fx.deviceSlot"] = &dv;
        REQUIRE(rig.shell->open("device.matrix"));
        rig.frame(1, 0.0);
        REQUIRE(rig.shell->open("fx.select"));
        rig.frame(1, 300.0);

        CHECK(findFill(rig.dl, selectFxTabRect(1), pal.accent) != nullptr);
        CHECK(findFill(rig.dl, selectFxTabRect(0), pal.surface2) != nullptr);
        CHECK(findTextExact(rig.dl, "MULTI REVERB") != nullptr);
        CHECK(findTextExact(rig.dl, "CHORUS") == nullptr);

        // Find multiReverb's 1-based position inside Studio so turning backwards lands exactly on focus_ == 0.
        int studioPos = 0;
        for (std::size_t i = 1; i < cat.choices[0].size(); ++i)
        {
            if (cat.choices[0][i].group != gui::popups::FxGroup::Studio)
                continue;
            ++studioPos;
            if (cat.choices[0][i].icon == "multiReverb")
                break;
        }
        REQUIRE(studioPos > 0);
        rig.turn(hal::Control::Selector, -studioPos);
        rig.cmds.clear();
        rig.press(hal::Control::SelectorPush);
        rig.frame(1, 0.0);
        CHECK_FALSE(rig.shell->popupDepth() > 0);
        REQUIRE(rig.cmds.size() == 1u);
        CHECK(rig.cmds[0].id == "device.select");
        CHECK(rig.cmds[0].a == static_cast<int>(viewmodel::DeviceScope::Track));
        CHECK(rig.cmds[0].b == 1);
        CHECK(rig.cmds[0].c == 0);
    }

    // 3. Touch [OFF / NONE] unloads (index 0) and current effect in PLUGIN auto-selects PLUGIN tab.
    {
        B6cRig rig;
        gui::screens::DeviceSlotView dv{};
        dv.scope = static_cast<int>(viewmodel::DeviceScope::Scene);
        dv.rack = 3;
        dv.unit = 2;
        dv.slot.effect = "plugin";
        rig.views["fx.select"] = &cat.view;
        rig.views["fx.deviceSlot"] = &dv;
        REQUIRE(rig.shell->open("device.matrix"));
        rig.frame(1, 0.0);
        REQUIRE(rig.shell->open("fx.select"));
        rig.frame(1, 300.0);

        CHECK(findFill(rig.dl, selectFxTabRect(2), pal.accent) != nullptr);
        CHECK(findTextExact(rig.dl, "PLUGIN") != nullptr);
        CHECK(findTextExact(rig.dl, "CHORUS") == nullptr);

        rig.cmds.clear();
        rig.tapRect(selectFxClearRect());
        CHECK_FALSE(rig.shell->popupDepth() > 0);
        REQUIRE(rig.cmds.size() == 1u);
        CHECK(rig.cmds[0].id == "device.select");
        CHECK(rig.cmds[0].a == static_cast<int>(viewmodel::DeviceScope::Scene));
        CHECK(rig.cmds[0].b == 2);
        CHECK(rig.cmds[0].c == 0);
    }

    // 4. Tapping PLUGIN cell opens fx.pluginSelect rather than emitting device.select.
    {
        B6cRig rig;
        gui::screens::DeviceSlotView dv{};
        dv.scope = static_cast<int>(viewmodel::DeviceScope::Track);
        dv.unit = 0;
        rig.views["fx.select"] = &cat.view;
        rig.views["fx.deviceSlot"] = &dv;
        REQUIRE(rig.shell->open("device.matrix"));
        rig.frame(1, 0.0);
        REQUIRE(rig.shell->open("fx.select"));
        rig.frame(1, 0.0);

        rig.tapRect(selectFxTabRect(2));
        CHECK(findTextExact(rig.dl, "PLUGIN") != nullptr);
        rig.cmds.clear();
        rig.tapRect(selectFxCellRect(0));
        CHECK(rig.cmds.empty());
        CHECK(rig.shell->popupDepth() > 0);
        CHECK(findTextExact(rig.dl, "SELECT EFFECT PLUGIN") != nullptr);
    }

    // 5. Fallback group auto-count when view groupCounts are all zeros, plus empty group message & fx.select legacy
    //    original index preservation.
    {
        B6cRig rig;
        gui::popups::FxSelectView zeroCountView{};
        zeroCountView.insert = cat.choices[0];
        zeroCountView.current = {0, 0, 0, 0};
        rig.views["fx.select"] = &zeroCountView;
        REQUIRE(rig.shell->open("home"));
        rig.frame(1, 0.0);
        REQUIRE(rig.shell->open("fx.select"));
        rig.frame(1, 0.0);
        CHECK(findTextExact(rig.dl, "STOCK (11)") != nullptr);
        CHECK(findTextExact(rig.dl, "STUDIO (9)") != nullptr);
        CHECK(findTextExact(rig.dl, "PLUGIN (1)") != nullptr);

        // Switch to STUDIO and tap multiReverb's cell -> command carries original insert list index.
        rig.tapRect(selectFxTabRect(1));
        int studioSlot = -1;
        int cur = 0;
        for (std::size_t i = 1; i < cat.choices[0].size(); ++i)
        {
            if (cat.choices[0][i].group != gui::popups::FxGroup::Studio)
                continue;
            if (cat.choices[0][i].icon == "multiReverb")
            {
                studioSlot = cur;
                break;
            }
            ++cur;
        }
        REQUIRE(studioSlot >= 0);
        rig.cmds.clear();
        rig.tapRect(selectFxCellRect(studioSlot));
        REQUIRE(rig.cmds.size() == 1u);
        CHECK(rig.cmds[0].id == "fx.select");
        CHECK(rig.cmds[0].c == multiReverbIdx);
    }

    // 6. Empty group shows "No effects in this group" and SelectorPush chooses NONE (0).
    {
        B6cRig rig;
        static constexpr std::array<gui::popups::FxChoice, 2> stockOnly{{
            {"NONE", "none", false, false, gui::popups::FxGroup::Stock},
            {"CHORUS", "chorus", false, false, gui::popups::FxGroup::Stock},
        }};
        gui::popups::FxSelectView emptyView{stockOnly, {}, {}, {0, 0, 0, 0}};
        rig.views["fx.select"] = &emptyView;
        REQUIRE(rig.shell->open("home"));
        rig.frame(1, 0.0);
        REQUIRE(rig.shell->open("fx.select"));
        rig.frame(1, 0.0);
        rig.tapRect(selectFxTabRect(1));
        CHECK(findTextExact(rig.dl, "No effects in this group") != nullptr);
        rig.cmds.clear();
        rig.press(hal::Control::SelectorPush);
        rig.frame(1, 0.0);
        REQUIRE(rig.cmds.size() == 1u);
        CHECK(rig.cmds[0].id == "fx.select");
        CHECK(rig.cmds[0].c == 0);
    }
}

// =====================================================================================================================
// 3. FxSelectPopup tab filtering across ALL 5 scopes
// =====================================================================================================================

TEST_CASE("B6C SELECT FX: tab switching filters choices cleanly across all 5 scopes", "[gui][b6c][fxselect][scopes]")
{
    const auto& pal = gui::theme::palette();
    BuiltSelectCatalog cat;

    struct ScopeCase
    {
        viewmodel::DeviceScope scope;
        int rack;
        int bus;
        int unit;
        std::size_t kindIdx;
        std::string_view expectedNote;
        std::string_view expectedStockCount;
        std::string_view scopeOnlyStock;
        std::string_view studioPickIcon;
        std::string_view studioPickLabel;
    };
    constexpr std::array<ScopeCase, 5> cases{{
        {viewmodel::DeviceScope::Track, 0, 2, 1, 0, "R01 T03 \xC2\xB7 SLOT 2", "STOCK (11)", "DUCKER", "saturator",
         "SATURATOR"},
        {viewmodel::DeviceScope::Scene, 3, 0, 0, 0, "RACK 04 \xC2\xB7 SLOT 1", "STOCK (11)", "DELAY", "studioEq",
         "STUDIO EQ"},
        {viewmodel::DeviceScope::SendA, 0, 0, 0, 1, "SEND A \xC2\xB7 SLOT 1", "STOCK (11)", "DELAY", "multiDelay",
         "MULTI DELAY"},
        {viewmodel::DeviceScope::SendB, 0, 1, 1, 1, "SEND B \xC2\xB7 SLOT 2", "STOCK (11)", "DELAY", "vpitch",
         "VINTAGE PITCH"},
        {viewmodel::DeviceScope::Master, 0, 0, 2, 2, "MASTER \xC2\xB7 SLOT 3", "STOCK (11)", "DELAY", "masterLimiter",
         "MASTER LIMITER"},
    }};

    for (const auto& sc : cases)
    {
        CAPTURE(static_cast<int>(sc.scope));
        B6cRig rig;
        gui::screens::DeviceSlotView dv{};
        dv.scope = static_cast<int>(sc.scope);
        dv.rack = sc.rack;
        dv.bus = sc.bus;
        dv.unit = sc.unit;
        dv.slot.effect = "";
        rig.views["fx.select"] = &cat.view;
        rig.views["fx.deviceSlot"] = &dv;
        REQUIRE(rig.shell->open("device.matrix"));
        rig.frame(1, 0.0);
        REQUIRE(rig.shell->open("fx.select"));
        rig.frame(1, 0.0);

        CHECK(findTextExact(rig.dl, sc.expectedNote) != nullptr);
        CHECK(findTextExact(rig.dl, sc.expectedStockCount) != nullptr);
        CHECK(findTextExact(rig.dl, "STUDIO (9)") != nullptr);
        CHECK(findTextExact(rig.dl, "PLUGIN (1)") != nullptr);
        CHECK(findTextExact(rig.dl, sc.scopeOnlyStock) != nullptr);
        CHECK(findTextExact(rig.dl, "DUCKER") != nullptr);
        CHECK(findTextExact(rig.dl, sc.studioPickLabel) == nullptr);

        // SHIFT + Selector forward -> STUDIO tab.
        rig.press(hal::Control::Shift);
        rig.turn(hal::Control::Selector, 1);
        rig.release(hal::Control::Shift);
        rig.frame(1, 0.0);
        CHECK(findFill(rig.dl, selectFxTabRect(1), pal.accent) != nullptr);
        CHECK(findTextExact(rig.dl, sc.studioPickLabel) != nullptr);
        CHECK(findTextExact(rig.dl, sc.scopeOnlyStock) == nullptr);

        // TextKey::Tab -> PLUGIN tab.
        REQUIRE(rig.shell->textKey(gui::TextKey::Tab));
        rig.frame(1, 0.0);
        CHECK(findFill(rig.dl, selectFxTabRect(2), pal.accent) != nullptr);
        CHECK(findTextExact(rig.dl, "PLUGIN") != nullptr);
        CHECK(findTextExact(rig.dl, sc.studioPickLabel) == nullptr);

        // Touch tab 1 (STUDIO) and select sc.studioPickIcon, asserting original index preserved.
        rig.tapRect(selectFxTabRect(1));
        const int wantOrigIdx = cat.indexOfIcon(sc.kindIdx, sc.studioPickIcon);
        REQUIRE(wantOrigIdx > 0);
        int slot = -1;
        int pos = 0;
        const auto& list = cat.choices[sc.kindIdx];
        for (std::size_t i = 1; i < list.size(); ++i)
        {
            if (list[i].group != gui::popups::FxGroup::Studio)
                continue;
            if (static_cast<int>(i) == wantOrigIdx)
            {
                slot = pos;
                break;
            }
            ++pos;
        }
        REQUIRE(slot >= 0);
        rig.cmds.clear();
        rig.tapRect(selectFxCellRect(slot));
        REQUIRE(rig.cmds.size() == 1u);
        CHECK(rig.cmds[0].id == "device.select");
        CHECK(rig.cmds[0].a == static_cast<int>(sc.scope));
        CHECK(rig.cmds[0].b == sc.unit);
        CHECK(rig.cmds[0].c == wantOrigIdx);
    }
}

// =====================================================================================================================
// 4. FxSelectPopup 4-lpx layout grid & zero text/rect overlap audit
// =====================================================================================================================

TEST_CASE("B6C SELECT FX: 4-lpx geometry and zero overlap across tabs, [OFF / NONE], cells and footer",
          "[gui][b6c][fxselect][layout]")
{
    const auto& pal = gui::theme::palette();
    BuiltSelectCatalog cat;

    CHECK(L::onGrid(L::gridPopup));
    const gui::RectF tab0 = selectFxTabRect(0);
    const gui::RectF tab1 = selectFxTabRect(1);
    const gui::RectF tab2 = selectFxTabRect(2);
    const gui::RectF clr = selectFxClearRect();
    const std::array<gui::RectF, 4> headerBtns{{tab0, tab1, tab2, clr}};
    for (std::size_t i = 0; i < headerBtns.size(); ++i)
    {
        CHECK(L::onGrid(headerBtns[i]));
        CHECK(L::inside(L::gridPopup, headerBtns[i]));
        CHECK(headerBtns[i].y >= L::gridPopup.y + L::gridTitleH);
        for (std::size_t j = i + 1; j < headerBtns.size(); ++j)
            CHECK_FALSE(rectsOverlap(headerBtns[i], headerBtns[j]));
    }

    std::vector<gui::RectF> cells;
    cells.reserve(15);
    for (int s = 0; s < 15; ++s)
    {
        const auto cr = selectFxCellRect(s);
        CHECK(L::onGrid(cr));
        CHECK(L::inside(L::gridPopup, cr));
        CHECK(cr.y >= tab0.bottom());
        CHECK(cr.bottom() < L::gridPopup.y + 636.0f - 12.0f);
        for (const auto& prev : cells)
            CHECK_FALSE(rectsOverlap(prev, cr));
        for (const auto& hb : headerBtns)
            CHECK_FALSE(rectsOverlap(hb, cr));
        cells.push_back(cr);
    }

    // Rendered DrawList overlap audit: State A (current=0, Check on OFF/NONE) & State B (current=multiReverb + EXT).
    auto auditRenderedPopup = [&](std::string_view currentIcon, gui::popups::FxGroup expectedTab, bool expectExt)
    {
        B6cRig rig;
        gui::screens::DeviceSlotView dv{};
        dv.scope = static_cast<int>(viewmodel::DeviceScope::Track);
        dv.bus = 0;
        dv.unit = 0;
        dv.slot.effect = currentIcon;
        rig.views["fx.select"] = &cat.view;
        rig.views["fx.deviceSlot"] = &dv;
        REQUIRE(rig.shell->open("device.matrix"));
        rig.frame(1, 0.0);
        REQUIRE(rig.shell->open("fx.select"));
        rig.frame(1, 300.0);

        const auto* titleCmd = findTextExact(rig.dl, "SELECT FX");
        const auto* noteCmd = findTextExact(rig.dl, "R01 T01 \xC2\xB7 SLOT 1");
        REQUIRE(titleCmd != nullptr);
        REQUIRE(noteCmd != nullptr);
        CHECK_FALSE(rectsOverlap(textBounds(rig.dl, *titleCmd), textBounds(rig.dl, *noteCmd)));

        const auto* offCmd = findTextExact(rig.dl, "OFF / NONE");
        REQUIRE(offCmd != nullptr);
        const auto offBox = textBounds(rig.dl, *offCmd);
        CHECK(L::inside(clr, offBox));
        if (currentIcon.empty())
        {
            const gui::RectF checkRect{clr.x + clr.w - 28.0f, clr.y + 14.0f, 20.0f, 20.0f};
            CHECK_FALSE(rectsOverlap(offBox, checkRect));
        }

        const std::array<std::string_view, 3> tabLabels{{"STOCK (11)", "STUDIO (9)", "PLUGIN (1)"}};
        for (int g = 0; g < 3; ++g)
        {
            const auto* tCmd = findTextExact(rig.dl, tabLabels[static_cast<std::size_t>(g)]);
            REQUIRE(tCmd != nullptr);
            CHECK(L::inside(headerBtns[static_cast<std::size_t>(g)], textBounds(rig.dl, *tCmd)));
        }

        CHECK(findFill(rig.dl, headerBtns[static_cast<std::size_t>(expectedTab)], pal.accent) != nullptr);
        if (expectExt)
        {
            const auto* extCmd = findTextExact(rig.dl, "EXT");
            REQUIRE(extCmd != nullptr);
            const gui::RectF cell0 = selectFxCellRect(0);
            const gui::RectF extBadge{cell0.x + 12.0f, cell0.y + 10.0f, 40.0f, 22.0f};
            const gui::RectF iconBox{cell0.x + 80.0f, cell0.y + 20.0f, 48.0f, 48.0f};
            const gui::RectF checkBox{cell0.x + 178.0f, cell0.y + 10.0f, 20.0f, 20.0f};
            CHECK_FALSE(rectsOverlap(extBadge, iconBox));
            CHECK_FALSE(rectsOverlap(extBadge, checkBox));
            CHECK_FALSE(rectsOverlap(iconBox, checkBox));
        }
    };

    auditRenderedPopup("", gui::popups::FxGroup::Stock, false);
    auditRenderedPopup("autoFilter", gui::popups::FxGroup::Studio, true);

    // State C: > 15 items in Stock -> pager dots/arrows/count do not overlap footer hint text or cells.
    {
        std::vector<gui::popups::FxChoice> many;
        many.reserve(18);
        many.push_back({"NONE", "none", false, false, gui::popups::FxGroup::Stock});
        static constexpr std::array<std::string_view, 17> labels{{
            "FX 01",
            "FX 02",
            "FX 03",
            "FX 04",
            "FX 05",
            "FX 06",
            "FX 07",
            "FX 08",
            "FX 09",
            "FX 10",
            "FX 11",
            "FX 12",
            "FX 13",
            "FX 14",
            "FX 15",
            "FX 16",
            "FX 17",
        }};
        for (const auto lbl : labels)
            many.push_back({lbl, "chorus", false, false, gui::popups::FxGroup::Stock});

        B6cRig rig;
        gui::popups::FxSelectView pagedView{many, {}, {}, {0, 0, 0, 0}};
        rig.views["fx.select"] = &pagedView;
        REQUIRE(rig.shell->open("home"));
        rig.frame(1, 0.0);
        REQUIRE(rig.shell->open("fx.select"));
        rig.frame(1, 0.0);

        const auto* hintCmd = findTextExact(
            rig.dl, "Turn: move \xC2\xB7 SHIFT+turn: group \xC2\xB7 push/tap: select \xC2\xB7 BACK: cancel");
        const auto* prevCmd = findTextExact(rig.dl, "\xE2\x80\xB9");
        const auto* countCmd = findTextExact(rig.dl, "1 / 2");
        REQUIRE(hintCmd != nullptr);
        REQUIRE(prevCmd != nullptr);
        REQUIRE(countCmd != nullptr);
        CHECK_FALSE(rectsOverlap(textBounds(rig.dl, *hintCmd), textBounds(rig.dl, *prevCmd)));
        CHECK_FALSE(rectsOverlap(textBounds(rig.dl, *prevCmd), textBounds(rig.dl, *countCmd)));
    }
}

// =====================================================================================================================
// 5. KnobStrip / ShellStrip / ShellInput / ParamColumn lock-mode cycling, badge, toast & drag/unlocked guards
// =====================================================================================================================

TEST_CASE("B6C Lock Mode: step-held tap cycles STEP->LATCH (Mixer) and STEP->LATCH->RING (Insert FX), renders badge & "
          "toast, suppresses drag and unlocked taps",
          "[gui][b6c][lockmode]")
{
    const auto& pal = gui::theme::palette();

    // Part A: Direct ParamColumn::draw badge rendering (pill only when locked).
    {
        gui::FocusState focus;
        const gui::TextMeasure meas = &fixedMeasure;
        gui::UiContext ctx{pal, meas, 1000.0, focus, gui::theme::defaultStyle()};
        const auto* volSpec = gui::columns::find("track.volume");
        REQUIRE(volSpec != nullptr);

        gui::ParamColumnModel latchCol{};
        latchCol.spec = volSpec;
        latchCol.value = 90.0f;
        latchCol.locked = true;
        latchCol.subReadout = "LATCH";
        gui::DrawList dlLatch;
        gui::ParamColumn::draw(dlLatch, ctx, 0, latchCol);
        const auto* latchTxt = findTextExact(dlLatch, "LATCH");
        REQUIRE(latchTxt != nullptr);
        CHECK(latchTxt->argb == pal.mod);
        const float cx0 = L::columnX(0) + L::columnW * 0.5f;
        const float pillW =
            std::clamp(fixedMeasure(gui::TextStyleId::Caption, "LATCH") + 12.0f, 44.0f, L::columnW - 24.0f);
        const gui::RectF pill0{cx0 - pillW * 0.5f, L::columnSubY - 7.0f, pillW, 14.0f};
        CHECK(findFill(dlLatch, pill0, gui::theme::withOpacity(pal.mod, 0.22f)) != nullptr);
        CHECK(findStroke(dlLatch, pill0, pal.mod, 1.0f) != nullptr);

        gui::ParamColumnModel ringCol = latchCol;
        ringCol.subReadout = "RING";
        gui::DrawList dlRing;
        gui::ParamColumn::draw(dlRing, ctx, 1, ringCol);
        const auto* ringTxt = findTextExact(dlRing, "RING");
        REQUIRE(ringTxt != nullptr);
        CHECK(ringTxt->argb == pal.mod);

        gui::ParamColumnModel unlockedCol = latchCol;
        unlockedCol.locked = false;
        unlockedCol.subReadout = "INFO";
        gui::DrawList dlPlain;
        gui::ParamColumn::draw(dlPlain, ctx, 0, unlockedCol);
        const auto* infoTxt = findTextExact(dlPlain, "INFO");
        REQUIRE(infoTxt != nullptr);
        CHECK(infoTxt->argb == pal.text2);
        CHECK(findFill(dlPlain, pill0, gui::theme::withOpacity(pal.mod, 0.22f)) == nullptr);
    }

    // Part B: Mixer layer (allowRing == false) multi-step chord cycles STEP -> LATCH -> STEP, emits toast & badge.
    {
        B6cRig rig;
        REQUIRE(rig.shell->open("mixer"));
        rig.frame(1, 0.0);
        rig.tap(260.0f, 150.0f); // switch to TRACKS layer (track.volume on column 0)
        REQUIRE(rig.shell->state().mixerLayer == 1);
        rig.shell->state().shownBar = 2; // barOffset = 32
        const auto scope = rig.shell->state().trackScope();

        rig.press(hal::Control::Step1);
        rig.press(hal::Control::Step5);
        rig.turn(hal::Control::Knob1, 2); // creates STEP (0) locks on pattern steps 33 & 37
        rig.frame(1, 0.0);
        REQUIRE(rig.values.lockModeOf("track.volume", scope, 33) == 0u);
        REQUIRE(rig.values.lockModeOf("track.volume", scope, 37) == 0u);
        CHECK(findTextExact(rig.dl, "LATCH") == nullptr);
        CHECK(findTextExact(rig.dl, "RING") == nullptr);

        // Tap 1: STEP (0) -> LATCH (1), allowRing == false.
        rig.values.clearCycleLog();
        rig.tapRect(L::column(0));
        REQUIRE(rig.values.cycleCalls.size() == 1u);
        CHECK(rig.values.cycleCalls[0].key == "track.volume");
        CHECK(rig.values.cycleCalls[0].allowRing == false);
        CHECK(rig.values.cycleCalls[0].stepMask == (std::uint64_t{0x11u} << 32));
        CHECK(rig.values.lockModeOf("track.volume", scope, 33) == 1u);
        CHECK(rig.values.lockModeOf("track.volume", scope, 37) == 1u);
        CHECK(findTextExact(rig.dl, "LATCH") != nullptr);
        CHECK(lastToastLog(rig.log) == "Lock mode: LATCH");

        // Tap 2: LATCH (1) -> STEP (0), skips RING because allowRing == false.
        rig.values.clearCycleLog();
        rig.tapRect(L::column(0));
        REQUIRE(rig.values.cycleCalls.size() == 1u);
        CHECK(rig.values.cycleCalls[0].allowRing == false);
        CHECK(rig.values.lockModeOf("track.volume", scope, 33) == 0u);
        CHECK(rig.values.lockModeOf("track.volume", scope, 37) == 0u);
        CHECK(findTextExact(rig.dl, "LATCH") == nullptr);
        CHECK(findTextExact(rig.dl, "RING") == nullptr);
        CHECK(lastToastLog(rig.log) == "Lock mode: STEP");

        rig.release(hal::Control::Step5);
        rig.release(hal::Control::Step1);
    }

    // Part C: Track FX 1..3 prefixes (fx1., fx2., trk2., trk3., trk4., trk5.) pass allowRing == true and cycle
    // STEP -> LATCH -> RING -> STEP.
    {
        B6cRig rig;
        REQUIRE(rig.shell->open("b6c.insertfx"));
        rig.frame(1, 0.0);
        const auto scope = rig.shell->state().trackScope();

        rig.press(hal::Control::Step2);
        for (int col = 0; col < 6; ++col)
            rig.turn(static_cast<hal::Control>(static_cast<int>(hal::Control::Knob1) + col), 1);
        rig.frame(1, 0.0);

        // Full 3-state cycle on column 0 (fx1.delay.mix) with badge and toast verification.
        rig.tapRect(L::column(0));
        CHECK(rig.values.lockModeOf("fx1.delay.mix", scope, 2) == 1u);
        CHECK(findTextExact(rig.dl, "LATCH") != nullptr);
        CHECK(lastToastLog(rig.log) == "Lock mode: LATCH");

        rig.tapRect(L::column(0));
        CHECK(rig.values.lockModeOf("fx1.delay.mix", scope, 2) == 3u);
        CHECK(findTextExact(rig.dl, "RING") != nullptr);
        CHECK(lastToastLog(rig.log) == "Lock mode: RING");

        rig.tapRect(L::column(0));
        CHECK(rig.values.lockModeOf("fx1.delay.mix", scope, 2) == 0u);
        CHECK(findTextExact(rig.dl, "LATCH") == nullptr);
        CHECK(findTextExact(rig.dl, "RING") == nullptr);
        CHECK(lastToastLog(rig.log) == "Lock mode: STEP");

        // All remaining insert FX prefixes (fx2., trk2., trk3., trk4., trk5.) also pass allowRing == true.
        constexpr std::array<std::string_view, 5> otherKeys{
            {"fx2.chorus.mix", "trk2.filter.cutoff", "trk3.delay.mix", "trk4.delay.mix", "trk5.delay.mix"}};
        for (int col = 1; col < 6; ++col)
        {
            rig.values.clearCycleLog();
            rig.tapRect(L::column(col)); // STEP -> LATCH
            rig.tapRect(L::column(col)); // LATCH -> RING
            REQUIRE(rig.values.cycleCalls.size() == 2u);
            CHECK(rig.values.cycleCalls[0].allowRing == true);
            CHECK(rig.values.cycleCalls[1].allowRing == true);
            CHECK(rig.values.lockModeOf(otherKeys[static_cast<std::size_t>(col - 1)], scope, 2) == 3u);
        }

        // Part D: Vertical drag on locked column adjusts value and does NOT cycle lock mode.
        float beforeVal = 0.0f;
        REQUIRE(rig.values.lockOf("fx1.delay.mix", scope, 2, beforeVal));
        const int beforeToasts = countToastLog(rig.log, "Lock mode: LATCH");
        rig.values.clearCycleLog();
        const auto c0 = L::column(0);
        const float cx = c0.x + c0.w * 0.5f;
        const float cy = c0.y + c0.h * 0.5f;
        rig.touch(cx, cy, gui::touch::kDown);
        rig.touch(cx, cy - 24.0f, gui::touch::kDrag); // 24 lpx > kDragThresholdLpx (10) & 3 detents
        rig.touch(cx, cy - 24.0f, gui::touch::kUp);
        rig.frame(1, 0.0);
        CHECK(rig.values.cycleCalls.empty());
        CHECK(rig.values.lockModeOf("fx1.delay.mix", scope, 2) == 0u);
        CHECK(countToastLog(rig.log, "Lock mode: LATCH") == beforeToasts);
        float afterVal = 0.0f;
        REQUIRE(rig.values.lockOf("fx1.delay.mix", scope, 2, afterVal));
        CHECK(afterVal > beforeVal);

        // Horizontal jitter >= drag threshold also suppresses cycling.
        rig.values.clearCycleLog();
        rig.touch(cx, cy, gui::touch::kDown);
        rig.touch(cx + 16.0f, cy, gui::touch::kDrag);
        rig.touch(cx + 16.0f, cy, gui::touch::kUp);
        rig.frame(1, 0.0);
        CHECK(rig.values.cycleCalls.empty());
        CHECK(rig.values.lockModeOf("fx1.delay.mix", scope, 2) == 0u);

        rig.release(hal::Control::Step2);

        // Part E: Tap with NO step held does NOT cycle lock mode.
        rig.values.clearCycleLog();
        const int toastCountBeforeNoHold = static_cast<int>(rig.log.size());
        rig.tapRect(L::column(0));
        CHECK(rig.values.cycleCalls.empty());
        CHECK(countToastLog(rig.log, "Lock mode: LATCH") == beforeToasts);
        CHECK(static_cast<int>(rig.log.size()) >= toastCountBeforeNoHold);

        // Part F: Tap on unlocked column with Step3 held does NOT cycle or emit toast.
        rig.press(hal::Control::Step3);
        rig.frame(1, 0.0);
        const int latchBefore = countToastLog(rig.log, "Lock mode: LATCH");
        const int ringBefore = countToastLog(rig.log, "Lock mode: RING");
        const int stepBefore = countToastLog(rig.log, "Lock mode: STEP");
        rig.values.clearCycleLog();
        rig.tapRect(L::column(0));
        REQUIRE(rig.values.cycleCalls.size() == 1u);
        CHECK(rig.values.lockModeOf("fx1.delay.mix", scope, 3) == 0u);
        CHECK(countToastLog(rig.log, "Lock mode: LATCH") == latchBefore);
        CHECK(countToastLog(rig.log, "Lock mode: RING") == ringBefore);
        CHECK(countToastLog(rig.log, "Lock mode: STEP") == stepBefore);
        CHECK(findTextExact(rig.dl, "LATCH") == nullptr);
        CHECK(findTextExact(rig.dl, "RING") == nullptr);
        rig.release(hal::Control::Step3);
    }
}

// =====================================================================================================================
// 6. MixerScreen maybeShowSendHint & stripTurn (Track + Rack Send A/B, 4 priorities, 3000ms caution, throttle, resets)
// =====================================================================================================================

TEST_CASE("B6C SEND HINT: strict 4-level priority matrix, Track/Rack Send A/B, 3000ms caution toast & throttling",
          "[gui][b6c][sendhint]")
{
    // Part A: Direct maybeShowSendHint priority precedence, styling, Track vs Rack volZero, and edge resets.
    {
        B6cParamSource src;
        RecordingToastHost host(src);
        gui::screens::MixerView mv{};
        host.mixerView = &mv;
        gui::screens::SendHintState st{};

        // All 4 conditions set simultaneously -> Priority 1 (BOMB #1 Rack muted) wins!
        mv.rackMuted[1] = true;
        mv.sendReturnZero[0] = true;
        mv.sendChainEmpty[0] = true;
        mv.trackVolZero[2] = true;
        mv.rackVolZero[1] = true;
        REQUIRE(gui::screens::maybeShowSendHint(&host, false, 1, 2, 0, false, 40.0f, 100.0, st));
        REQUIRE(host.toasts.size() == 1u);
        CHECK(host.toasts.back().text == "Send muted: Rack R02 is muted");
        CHECK(host.toasts.back().hasGlyph);
        CHECK(host.toasts.back().glyph == gui::glyph::Kind::Caution);
        CHECK(host.toasts.back().durationMs == Catch::Approx(3000.0));

        // Same (bus=0, reason=1, rack=1) -> throttled!
        CHECK_FALSE(gui::screens::maybeShowSendHint(&host, false, 1, 2, 0, false, 60.0f, 200.0, st));
        CHECK(host.toasts.size() == 1u);

        // Changing bus (0 -> 1) emits again.
        mv.sendReturnZero[1] = true;
        REQUIRE(gui::screens::maybeShowSendHint(&host, false, 1, 2, 1, false, 60.0f, 300.0, st));
        CHECK(host.toasts.back().text == "Send muted: Rack R02 is muted");

        // Changing rack (1 -> 2) emits again (and on R03 unmuted, Priority 2 Send Return 0 beats Empty + Vol 0!).
        mv.sendChainEmpty[1] = true;
        REQUIRE(gui::screens::maybeShowSendHint(&host, false, 2, 2, 1, false, 60.0f, 400.0, st));
        CHECK(host.toasts.back().text == "Send B return is 0");
        CHECK(host.toasts.back().durationMs == Catch::Approx(3000.0));
        CHECK(host.toasts.back().glyph == gui::glyph::Kind::Caution);

        // Clear Return 0 on Send A -> Priority 3 (Empty Send FX chain) beats Post-fader Vol 0!
        mv.rackMuted[1] = false;
        mv.sendReturnZero[0] = false;
        REQUIRE(gui::screens::maybeShowSendHint(&host, false, 1, 2, 0, false, 60.0f, 500.0, st));
        CHECK(host.toasts.back().text == "No FX loaded on Send A");

        // Clear Empty Chain on Send A -> Priority 4 (Post-fader Vol 0) fires on Track layer when trackVolZero is set.
        mv.sendChainEmpty[0] = false;
        mv.rackVolZero[1] = false;
        mv.trackVolZero[2] = true;
        REQUIRE(gui::screens::maybeShowSendHint(&host, false, 1, 2, 0, false, 60.0f, 600.0, st));
        CHECK(host.toasts.back().text == "Send A is Post-fader (Vol is 0)");
        CHECK(host.toasts.back().durationMs == Catch::Approx(3000.0));
        CHECK(host.toasts.back().glyph == gui::glyph::Kind::Caution);

        // Pre-fader suppresses Priority 4 and resets state.
        CHECK_FALSE(gui::screens::maybeShowSendHint(&host, false, 1, 2, 0, true, 60.0f, 700.0, st));
        // Switching back to Post-fader fires again because reason==0 reset state.
        REQUIRE(gui::screens::maybeShowSendHint(&host, false, 1, 2, 0, false, 60.0f, 800.0, st));

        // Rack layer checks rackVolZero[rack], ignoring trackVolZero[track].
        mv.rackVolZero[1] = false;
        mv.trackVolZero[2] = true;
        CHECK_FALSE(gui::screens::maybeShowSendHint(&host, true, 1, 2, 0, false, 60.0f, 900.0, st));
        mv.rackVolZero[1] = true;
        mv.trackVolZero[2] = false;
        REQUIRE(gui::screens::maybeShowSendHint(&host, true, 1, 2, 0, false, 60.0f, 1000.0, st));
        CHECK(host.toasts.back().text == "Send A is Post-fader (Vol is 0)");

        // Send B Post-fader Vol 0 (clear higher-priority Send B conditions first).
        mv.sendReturnZero[1] = false;
        mv.sendChainEmpty[1] = false;
        REQUIRE(gui::screens::maybeShowSendHint(&host, true, 1, 2, 1, false, 60.0f, 1100.0, st));
        CHECK(host.toasts.back().text == "Send B is Post-fader (Vol is 0)");

        // sendValue <= 0 / NaN / -Inf reset state without emitting; next > 0 re-emits.
        CHECK_FALSE(gui::screens::maybeShowSendHint(&host, true, 1, 2, 1, false, 0.0f, 1200.0, st));
        REQUIRE(gui::screens::maybeShowSendHint(&host, true, 1, 2, 1, false, 10.0f, 1300.0, st));
        CHECK_FALSE(gui::screens::maybeShowSendHint(&host, true, 1, 2, 1, false,
                                                    std::numeric_limits<float>::quiet_NaN(), 1400.0, st));
        REQUIRE(gui::screens::maybeShowSendHint(&host, true, 1, 2, 1, false, 10.0f, 1500.0, st));
        CHECK_FALSE(gui::screens::maybeShowSendHint(&host, true, 1, 2, 1, false,
                                                    -std::numeric_limits<float>::infinity(), 1600.0, st));
        REQUIRE(gui::screens::maybeShowSendHint(&host, true, 1, 2, 1, false, 10.0f, 1700.0, st));

        // Missing MixerView resets state cleanly.
        host.mixerView = nullptr;
        CHECK_FALSE(gui::screens::maybeShowSendHint(&host, true, 1, 2, 1, false, 10.0f, 1800.0, st));
        host.mixerView = &mv;
        REQUIRE(gui::screens::maybeShowSendHint(&host, true, 1, 2, 1, false, 10.0f, 1900.0, st));
    }

    // Part B: End-to-end MixerScreen + Shell + Toast (Rack Send A/B, Track Send A/B, 3000 ms duration, warn border,
    // throttle, and reset on send<=0, layer switch, screen reopen, and step-held bypass).
    {
        const auto& pal = gui::theme::palette();
        B6cRig rig;
        gui::screens::MixerView mv{};
        mv.rackMuted[0] = true;
        mv.sendReturnZero[0] = true;
        mv.sendReturnZero[1] = true;
        mv.sendChainEmpty[0] = true;
        mv.sendChainEmpty[1] = true;
        mv.trackVolZero[0] = true;
        mv.rackVolZero[0] = true;
        rig.views["mixer"] = &mv;

        REQUIRE(rig.shell->open("mixer"));
        rig.frame(1, 0.0);
        REQUIRE(rig.shell->state().mixerLayer == 0); // RACKS layer

        // Turn Knob3 (Rack Send A) -> Priority 1 caution toast with pal.warn stroke, stays past 2000ms up to 3000ms.
        rig.turn(hal::Control::Knob3, 5);
        rig.frame(1, 0.0);
        CHECK(countToastLog(rig.log, "Send muted: Rack R01 is muted") == 1);
        const auto pill = findToastPill(rig.dl);
        REQUIRE(pill.has_value());
        CHECK(findStroke(rig.dl, *pill, pal.warn, gui::theme::defaultStyle().outlineWidth) != nullptr);
        CHECK(findTextExact(rig.dl, "Send muted: Rack R01 is muted") != nullptr);

        // Still visible at 2100 ms (past default timing::toastMs = 2000 ms) and 2900 ms; gone after 3000 +
        // motionFastMs.
        rig.frame(1, gui::timing::toastMs + 100.0);
        CHECK(findTextExact(rig.dl, "Send muted: Rack R01 is muted") != nullptr);
        rig.frame(1, 800.0);
        CHECK(findTextExact(rig.dl, "Send muted: Rack R01 is muted") != nullptr);
        rig.frame(1, 100.0 + tk::motionFastMs + 10.0);
        CHECK(findTextExact(rig.dl, "Send muted: Rack R01 is muted") == nullptr);

        // Continuous turn on Knob3 (same bus/reason/rack) is throttled.
        rig.turn(hal::Control::Knob3, 3);
        rig.frame(1, 0.0);
        CHECK(countToastLog(rig.log, "Send muted: Rack R01 is muted") == 1);

        // Rack Send B (Knob4) fires separately.
        rig.turn(hal::Control::Knob4, 4);
        rig.frame(1, 0.0);
        CHECK(countToastLog(rig.log, "Send muted: Rack R01 is muted") == 2);

        // Turn Rack Send A down to 0, then back up -> resets and fires again.
        rig.turn(hal::Control::Knob3, -20);
        rig.frame(1, 0.0);
        rig.turn(hal::Control::Knob3, 2);
        rig.frame(1, 0.0);
        CHECK(countToastLog(rig.log, "Send muted: Rack R01 is muted") == 3);

        // Layer switch RACKS -> TRACKS resets sendHint_ even when (bus, reason, rack) is identical.
        rig.tap(260.0f, 150.0f); // TRACKS tab
        REQUIRE(rig.shell->state().mixerLayer == 1);
        rig.turn(hal::Control::Knob3, 2); // Track Send A with same (bus=0, reason=1, rack=0)
        rig.frame(1, 0.0);
        CHECK(countToastLog(rig.log, "Send muted: Rack R01 is muted") == 4);

        // Clear higher priorities to test Priority 4 (Post-fader Vol 0) on Track Send A and Send B.
        mv.rackMuted[0] = false;
        mv.sendReturnZero[0] = false;
        mv.sendReturnZero[1] = false;
        mv.sendChainEmpty[0] = false;
        mv.sendChainEmpty[1] = false;
        rig.turn(hal::Control::Knob3, 2); // Track Send A, Post-fader Vol 0
        rig.frame(1, 0.0);
        CHECK(countToastLog(rig.log, "Send A is Post-fader (Vol is 0)") == 1);

        // Continuous turn on Track Send A stays throttled (same (bus=0, reason=4, rack=0)).
        rig.turn(hal::Control::Knob3, 2);
        rig.frame(1, 0.0);
        CHECK(countToastLog(rig.log, "Send A is Post-fader (Vol is 0)") == 1);

        rig.turn(hal::Control::Knob4, 4); // Track Send B, Post-fader Vol 0
        rig.frame(1, 0.0);
        CHECK(countToastLog(rig.log, "Send B is Post-fader (Vol is 0)") == 1);

        // Reopen mixer resets sendHint_ -> turning Track Send A emits again.
        REQUIRE(rig.shell->open("home"));
        rig.frame(1, 0.0);
        REQUIRE(rig.shell->open("mixer"));
        rig.frame(1, 0.0);
        rig.turn(hal::Control::Knob3, 2);
        rig.frame(1, 0.0);
        CHECK(countToastLog(rig.log, "Send A is Post-fader (Vol is 0)") == 2);

        // Step-held turn on Knob3 bypasses stripTurn (no SendHint toast emitted).
        rig.press(hal::Control::Step1);
        rig.turn(hal::Control::Knob3, 2);
        rig.release(hal::Control::Step1);
        rig.frame(1, 0.0);
        CHECK(countToastLog(rig.log, "Send A is Post-fader (Vol is 0)") == 2);
    }
}
