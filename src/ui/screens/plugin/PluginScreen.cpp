// Unified Plugin Host screen (`track.plugin`) and popups (`plugin.select`, `plugin.presets`, `plugin.zss`,
// `plugin.midifx`, `plugin.sidechain`).
//
// Body ownership:
//   - Standard host chrome stays intact: StatusRow (0..40 lpx), ContextBar (40..136 lpx, TrackContext),
//     and 6-column KnobStrip (624..768 lpx).
//   - PluginPanel owns BodyTemplate::Full ({16, 152, 1248, 456} lpx = 780 x 285 physical px at 800 x 480).
//   - Unified CLAP + LV2 + Tier-S Native catalogue (`clap` / `lv2` / `tier_s` / `native-s`) with cpuTier badge,
//     6 encoders with BAR 1..4 pagination (zyn-ui-pages.json / knobBank), .zss snapshot importer, MidiFxSlot[0..2]
//     chain, Sidechain source selector, MagneticDragLock fine-scrub on parameter cards, and
//     ERR_CELL_MACHINE_EXCEEDS_DSP_BUDGET feedback.
#include "engine/EngineApi.h"
#include "services/interop/ZssImporter.h"
#include "services/plugin/ZynCatalog.h"
#include "services/plugin/ZynthianPathResolver.h"
#include "ui/descriptors/ModuleSpec.h"
#include "ui/descriptors/PopupSpec.h"
#include "ui/descriptors/ScreenSpec.h"
#include "ui/screens/effects/FxSlots.h"
#include "ui/screens/home/TrackInfo.h"
#include "ui/screens/plugin/PluginSlots.h"
#include "ui/shell/Layout.h"
#include "ui/shell/PopupFactory.h"
#include "ui/shell/ShellApi.h"
#include "ui/shell/StripOwner.h"
#include "ui/theme/Draw.h"
#include "ui/widgets/Button.h"
#include "ui/widgets/ListPopup.h"
#include "ui/widgets/MagneticDragLock.h"
#include "ui/widgets/Toggle.h"

#include <juce_core/juce_core.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace ui
{
namespace
{
namespace tk = ::theme::tokens;
namespace L = layout;
using Kind = io::ControlEvent::Kind;

constexpr RectF kBody{16, L::contentTop, 1248, L::contentH}; // {16, 152, 1248, 456} lpx
constexpr RectF kEmptyPickBtn{356, 396, 272, 56};
constexpr RectF kEmptyZssBtn{652, 396, 272, 56};

// Unified header actions inside kBody (all >= 44 lpx touch targets)
constexpr RectF kBtnPrevPage{368, 164, 44, 48};
constexpr RectF kBtnNextPage{648, 164, 44, 48};
constexpr RectF barPageBtn(int bar0) noexcept
{
    return {416.0f + static_cast<float>(bar0) * 58.0f, 164.0f, 54.0f, 48.0f};
}
constexpr RectF kBtnMidiFx{704, 164, 96, 48};
constexpr RectF kBtnSidechain{806, 164, 68, 48};
constexpr RectF kBtnZss{880, 164, 68, 48};
constexpr RectF kBtnPresets{954, 164, 100, 48};
constexpr RectF kBtnSelect{1060, 164, 96, 48};
constexpr RectF kBtnBypass{1162, 164, 90, 48};

constexpr RectF paramCardRect(int col) noexcept
{
    return {32.0f + static_cast<float>(col) * 204.0f, 256.0f, 192.0f, 336.0f};
}

std::string_view backendBadge(std::string_view backend) noexcept
{
    if (backend == "lv2")
        return "LV2";
    if (backend == "tier_s" || backend == "native-s")
        return "TIER S";
    return "CLAP";
}

std::string_view tierBadge(std::string_view tier) noexcept
{
    if (tier == "B")
        return "B";
    if (tier == "A")
        return "A";
    if (tier == "C")
        return "C";
    return "S";
}

std::string_view budgetErrorText(engine::DspBudgetError err) noexcept
{
    const auto code = engine::dspBudgetErrorCode(err);
    return code.empty() ? std::string_view("Could not load plugin") : code;
}

struct PluginListStorage
{
    std::vector<std::string> labels;
    std::vector<plugin::PluginEntry> plugins;
};

ListRequest pluginList(ShellApi& shell, int scene, int track, std::optional<fx::Slot> slot)
{
    auto& access = plugin::environment().pluginAccess();
    const bool dev = shell.state().devMode;
    auto storage = std::make_shared<PluginListStorage>();
    storage->plugins = access.catalogue();

    std::erase_if(storage->plugins,
                  [slot](const auto& e) { return slot ? ! e.effectCompatible : ! e.trackCompatible; });
    const auto current =
        slot ? access.effectPlugin(*slot, scene, track)
             : plugin::EffectPluginView{access.loadedPath(scene, track), access.loadedId(scene, track), {}, false};

    storage->labels.reserve(storage->plugins.size() + 2);
    storage->labels.emplace_back("NONE");
    for (const auto& entry : storage->plugins)
    {
        const std::string baseName = entry.name.empty() ? entry.path : entry.name;
        if (dev)
        {
            const auto b = backendBadge(entry.backend);
            const auto t = tierBadge(entry.cpuTier);
            storage->labels.emplace_back("[" + std::string(b) + " " + std::string(t) + "] " + baseName);
        }
        else
        {
            storage->labels.emplace_back(baseName);
        }
    }

    ListRequest req;
    req.title = dev ? (slot ? "SELECT EFFECT PLUGIN" : "SELECT PLUGIN (CLAP / LV2 / TIER S)")
                    : (slot ? "SELECT EFFECT" : "SELECT INSTRUMENT");
    req.current = 0;
    req.items.push_back({storage->labels[0], {}, {}, -1, true});
    if (storage->plugins.empty())
    {
        storage->labels.emplace_back(slot ? "NO COMPATIBLE EFFECTS FOUND" : "NO INSTRUMENTS FOUND");
        req.items.push_back({storage->labels.back(), {}, {}, -2, false});
    }
    else
    {
        for (std::size_t i = 0; i < storage->plugins.size(); ++i)
        {
            const auto& e = storage->plugins[i];
            const std::string_view tag =
                dev ? std::string_view{}
                    : (e.backend == "tier_s" ? std::string_view("BUILTIN") : backendBadge(e.backend));
            req.items.push_back({storage->labels[i + 1], tag, {}, static_cast<int>(i), true});
            if (e.id == current.id && (current.path.empty() || e.path == current.path))
                req.current = static_cast<int>(i + 1);
        }
    }

    req.onChoose = [storage, &shell, scene, track, slot](int, const ListItem& item)
    {
        auto& acc = plugin::environment().pluginAccess();
        const bool devMode = shell.state().devMode;
        if (item.value < 0)
        {
            if (slot)
            {
                fx::environment().slotAccess().selectEffect(*slot, scene, track, fx::kNone);
                return;
            }
            acc.clearPlugin(scene, track);
            if (track >= 1 && track <= 16)
            {
                auto& s = shell.state().tracks[static_cast<std::size_t>(track - 1)];
                s.hasContent = false;
                s.name = {};
            }
            return;
        }
        const auto idx = static_cast<std::size_t>(item.value);
        if (idx >= storage->plugins.size())
            return;
        const auto& chosen = storage->plugins[idx];
        if (slot)
        {
            if (! acc.selectEffectPlugin(*slot, scene, track, chosen))
            {
                const auto err = acc.lastBudgetError();
                ToastRequest toast;
                if (devMode)
                    toast.text = err != engine::DspBudgetError::Ok ? std::string(budgetErrorText(err))
                                                                   : std::string("Could not load effect");
                else
                    toast.text = err != engine::DspBudgetError::Ok ? std::string("DSP limit reached")
                                                                   : ("Unable to load " + chosen.name);
                shell.showToast(std::move(toast));
            }
            return;
        }
        if (acc.selectPlugin(scene, track, chosen.path, chosen.id))
        {
            if (track >= 1 && track <= 16)
            {
                auto& s = shell.state().tracks[static_cast<std::size_t>(track - 1)];
                s.hasContent = true;
            }
        }
        else
        {
            const auto err = acc.lastBudgetError();
            ToastRequest toast;
            if (devMode)
                toast.text = std::string(budgetErrorText(err));
            else
                toast.text = err != engine::DspBudgetError::Ok ? std::string("DSP limit reached")
                                                               : ("Unable to load " + chosen.name);
            shell.showToast(std::move(toast));
        }
    };
    return req;
}

std::unique_ptr<PopupWidget> makeSelectPlugin(const PopupSpec&, ShellApi& shell)
{
    return std::make_unique<ListPopup>(pluginList(shell, shell.state().scene, shell.state().selectedTrack, {}));
}

struct PresetTarget
{
    int scene, track;
    std::optional<fx::Slot> slot;
    std::string pluginId;

    std::string mountedId() const
    {
        auto& a = plugin::environment().pluginAccess();
        if (! slot)
            return a.loadedId(scene, track);
        const auto fx = a.effectPlugin(*slot, scene, track);
        return fx.loaded ? fx.id : std::string{};
    }
};

void savePreset(ShellApi& shell, const PresetTarget& target, const std::string& name, bool replace)
{
    if (target.mountedId() != target.pluginId)
    {
        shell.showToast({.text = "Plugin selection changed", .onClick = {}});
        return;
    }
    auto result =
        plugin::environment().pluginAccess().savePreset(target.scene, target.track, target.slot, name, replace);
    if (! result || result.value())
    {
        shell.showToast({.text = result ? "Saved " + name : result.error().message, .onClick = {}});
        return;
    }
    MessageRequest confirm;
    confirm.title = "REPLACE PRESET";
    confirm.lines = {"Replace " + name + " on the data drive?"};
    confirm.buttons = {{"CANCEL", ButtonStyle::Plain}, {"REPLACE", ButtonStyle::Primary}};
    confirm.defaultButton = 0;
    confirm.onResult = [&shell, target, name](int button)
    {
        if (button == 1)
            savePreset(shell, target, name, true);
    };
    shell.showMessage(std::move(confirm));
}

ListRequest presetList(ShellApi& shell, int scene, int track, std::optional<fx::Slot> slot)
{
    auto& access = plugin::environment().pluginAccess();
    PresetTarget target{scene, track, slot, {}};
    target.pluginId = target.mountedId();
    ListRequest req;
    req.title = "PRESETS";
    if (target.pluginId.empty())
    {
        req.items.push_back({"NO PLUGIN LOADED", {}, {}, -1, false});
        return req;
    }
    auto entries = std::make_shared<std::vector<plugin::PluginPresetEntry>>(access.presets(scene, track, slot));
    const auto current = access.currentPreset(scene, track, slot);
    req.grouped = true;
    req.items.push_back({"SAVE PRESET...", {}, {}, -1, true});
    for (std::size_t i = 0; i < entries->size(); ++i)
    {
        const auto& entry = (*entries)[i];
        req.items.push_back(
            {entry.name.empty() ? entry.key : entry.name, entry.user ? "USER" : "FACTORY", {}, static_cast<int>(i)});
        if (! entry.user && ! current.empty() && entry.key == current)
            req.current = static_cast<int>(req.items.size()) - 1;
    }
    req.onChoose = [&shell, entries, target](int, const ListItem& item)
    {
        if (target.mountedId() != target.pluginId)
        {
            shell.showToast({.text = "Plugin selection changed", .onClick = {}});
            return;
        }
        if (item.value < 0)
        {
            DialogRequest dialog;
            dialog.title = "SAVE PLUGIN PRESET";
            dialog.prompt = "Preset name";
            dialog.hint = "Available in all projects on this drive";
            dialog.buttons = {{"CANCEL", ButtonStyle::Plain}, {"SAVE", ButtonStyle::Primary}};
            dialog.validate = [](std::string_view text)
            { return plugin::environment().pluginAccess().presetNameError(std::string(text)); };
            dialog.onResult = [&shell, target](int button, std::string_view text)
            {
                if (button == 1)
                    savePreset(shell, target, std::string(text), false);
            };
            shell.showDialog(std::move(dialog));
            return;
        }
        const auto& preset = entries->at(static_cast<std::size_t>(item.value));
        const bool ok =
            plugin::environment().pluginAccess().loadPreset(target.scene, target.track, preset, target.slot);
        shell.showToast({.text = ok ? preset.name : "Could not load preset", .onClick = {}});
    };
    return req;
}

std::unique_ptr<PopupWidget> makePluginPresets(const PopupSpec&, ShellApi& shell)
{
    return std::make_unique<ListPopup>(presetList(shell, shell.state().scene, shell.state().selectedTrack, {}));
}

struct ZssStorage
{
    std::vector<juce::File> files;
    std::vector<std::string> labels;
};

ListRequest zssSnapshotList(ShellApi& shell, int scene, int track)
{
    auto storage = std::make_shared<ZssStorage>();
    const auto resolver = services::plugin::ZynthianPathResolver::fromEnvironment();
    for (const auto& baseDir : {resolver.zynDataDir(), resolver.stateDir()})
    {
        if (baseDir.empty())
            continue;
        const juce::File snapDir = juce::File(baseDir).getChildFile("snapshots");
        if (! snapDir.isDirectory())
            continue;
        auto found = snapDir.findChildFiles(juce::File::findFiles, true, "*.zss");
        for (const auto& f : found)
            storage->files.push_back(f);
    }

    ListRequest req;
    req.title = "IMPORT .ZSS SNAPSHOT";
    if (storage->files.empty())
    {
        req.items.push_back({"NO .ZSS SNAPSHOTS IN zyn-data/snapshots", {}, {}, -1, false});
        return req;
    }

    storage->labels.reserve(storage->files.size());
    for (std::size_t i = 0; i < storage->files.size(); ++i)
    {
        storage->labels.push_back(storage->files[i].getFileName().toStdString());
        req.items.push_back({storage->labels.back(), {}, {}, static_cast<int>(i), true});
    }

    req.onChoose = [storage, &shell, scene, track, resolver](int, const ListItem& item)
    {
        if (item.value < 0 || static_cast<std::size_t>(item.value) >= storage->files.size())
            return;
        services::interop::ZssImporter importer(nullptr, &resolver);
        auto res = importer.importFromFile(storage->files[static_cast<std::size_t>(item.value)]);
        if (! res)
        {
            shell.showToast({.text = "ZSS import failed: " + res.error().message, .onClick = {}});
            return;
        }
        const auto& imported = res.value();
        const services::interop::ZssImportedChain* targetChain = nullptr;
        for (const auto& c : imported.chains)
            if (c.trackIndex == track - 1 && (! c.instrument.uri.empty() || ! c.instrument.pluginId.empty()))
            {
                targetChain = &c;
                break;
            }
        if (targetChain == nullptr)
            for (const auto& c : imported.chains)
                if (! c.instrument.uri.empty() || ! c.instrument.pluginId.empty())
                {
                    targetChain = &c;
                    break;
                }
        if (targetChain == nullptr)
        {
            shell.showToast({.text = "No compatible chain in .zss snapshot", .onClick = {}});
            return;
        }
        auto& acc = plugin::environment().pluginAccess();
        const std::string& pid =
            ! targetChain->instrument.uri.empty() ? targetChain->instrument.uri : targetChain->instrument.pluginId;
        if (! acc.selectPlugin(scene, track, targetChain->instrument.path, pid))
        {
            shell.showToast({.text = std::string(budgetErrorText(acc.lastBudgetError())), .onClick = {}});
            return;
        }
        for (int u = 0; u < engine::kMidiFxSlots; ++u)
            acc.selectMidiFx(scene, track, u, targetChain->instrument.midiFxIds[static_cast<std::size_t>(u)]);
        acc.setSidechainSource(scene, track, targetChain->instrument.sidechainSourceTrack);
        if (track >= 1 && track <= 16)
            shell.state().tracks[static_cast<std::size_t>(track - 1)].hasContent = true;
        shell.showToast({.text = "Imported " + imported.snapshotName, .onClick = {}});
    };
    return req;
}

std::unique_ptr<PopupWidget> makeImportZss(const PopupSpec&, ShellApi& shell)
{
    return std::make_unique<ListPopup>(zssSnapshotList(shell, shell.state().scene, shell.state().selectedTrack));
}

struct MidiFxStorage
{
    std::vector<std::string> labels;
    std::vector<plugin::PluginEntry> plugins;
};

ListRequest midiFxSlotPicker(ShellApi& shell, int scene, int track, int unit)
{
    auto& access = plugin::environment().pluginAccess();
    auto storage = std::make_shared<MidiFxStorage>();
    for (const auto& e : access.catalogue())
        if (e.midiFxCapable)
            storage->plugins.push_back(e);

    const auto cur = access.midiFxId(scene, track, unit);
    storage->labels.reserve(storage->plugins.size() + 2);
    storage->labels.emplace_back("NONE");
    for (const auto& e : storage->plugins)
        storage->labels.emplace_back(e.name.empty() ? e.id : e.name);

    ListRequest req;
    req.title = unit == 0 ? "MIDI FX SLOT 1" : (unit == 1 ? "MIDI FX SLOT 2" : "MIDI FX SLOT 3");
    req.current = 0;
    req.items.push_back({storage->labels[0], {}, {}, -1, true});
    if (storage->plugins.empty())
    {
        storage->labels.emplace_back("NO MIDI FX PLUGINS IN CATALOGUE");
        req.items.push_back({storage->labels.back(), {}, {}, -2, false});
    }
    else
    {
        for (std::size_t i = 0; i < storage->plugins.size(); ++i)
        {
            req.items.push_back({storage->labels[i + 1], {}, {}, static_cast<int>(i), true});
            if (storage->plugins[i].id == cur)
                req.current = static_cast<int>(i + 1);
        }
    }
    req.onChoose = [storage, &shell, scene, track, unit](int, const ListItem& item)
    {
        auto& acc = plugin::environment().pluginAccess();
        if (item.value < 0)
        {
            acc.selectMidiFx(scene, track, unit, {});
            return;
        }
        const auto& chosen = storage->plugins[static_cast<std::size_t>(item.value)];
        if (! acc.selectMidiFx(scene, track, unit, chosen.id))
            shell.showToast({.text = "Could not mount MIDI FX", .onClick = {}});
    };
    return req;
}

ListRequest midiFxChainMenu(ShellApi& shell, int scene, int track)
{
    auto& access = plugin::environment().pluginAccess();
    auto labels = std::make_shared<std::array<std::string, engine::kMidiFxSlots>>();
    ListRequest req;
    req.title = "MIDI FX CHAIN [0..2]";
    for (int u = 0; u < engine::kMidiFxSlots; ++u)
    {
        const auto id = access.midiFxId(scene, track, u);
        (*labels)[static_cast<std::size_t>(u)] =
            "SLOT " + std::to_string(u + 1) + ": " + (id.empty() ? std::string("EMPTY") : id);
        req.items.push_back({(*labels)[static_cast<std::size_t>(u)], {}, {}, u, true});
    }
    req.onChoose = [labels, &shell, scene, track](int, const ListItem& item)
    {
        if (item.value >= 0 && item.value < engine::kMidiFxSlots)
            shell.showList(midiFxSlotPicker(shell, scene, track, item.value));
    };
    return req;
}

std::unique_ptr<PopupWidget> makeMidiFxMenu(const PopupSpec&, ShellApi& shell)
{
    return std::make_unique<ListPopup>(midiFxChainMenu(shell, shell.state().scene, shell.state().selectedTrack));
}

ListRequest sidechainMenu(ShellApi& shell, int scene, int track)
{
    auto& access = plugin::environment().pluginAccess();
    const int cur = access.sidechainSource(scene, track);
    static constexpr std::string_view kTrackLabels[] = {
        "NONE",    "TRACK 1",  "TRACK 2",  "TRACK 3",  "TRACK 4",  "TRACK 5",  "TRACK 6",  "TRACK 7",  "TRACK 8",
        "TRACK 9", "TRACK 10", "TRACK 11", "TRACK 12", "TRACK 13", "TRACK 14", "TRACK 15", "TRACK 16",
    };
    ListRequest req;
    req.title = "SIDECHAIN SOURCE";
    req.current = (cur >= 0 && cur < 16) ? (cur + 1) : 0;
    req.items.push_back({kTrackLabels[0], {}, {}, -1, true});
    for (int t = 0; t < 16; ++t)
        req.items.push_back({kTrackLabels[static_cast<std::size_t>(t + 1)], {}, {}, t, t != (track - 1)});
    req.onChoose = [&shell, scene, track](int, const ListItem& item)
    {
        plugin::environment().pluginAccess().setSidechainSource(scene, track, item.value);
        shell.showToast({.text = item.value < 0 ? std::string("Sidechain OFF")
                                                : ("Sidechain -> TR " + std::to_string(item.value + 1)),
                         .onClick = {}});
    };
    return req;
}

std::unique_ptr<PopupWidget> makeSidechainMenu(const PopupSpec&, ShellApi& shell)
{
    return std::make_unique<ListPopup>(sidechainMenu(shell, shell.state().scene, shell.state().selectedTrack));
}

class PluginPanel final : public Widget, public StripOwner
{
public:
    explicit PluginPanel(const WidgetArgs& a) noexcept : shell_(a.shell), state_(a.state) {}

    RectF bounds() const noexcept override { return kBody; }

    std::string_view stripTab() const noexcept override
    {
        syncBank();
        return bank_.tab.view().empty() ? std::string_view("PLUGIN") : bank_.tab.view();
    }

    void stripColumn(int col, ParamColumnModel& c) const override
    {
        if (col < 0 || col >= 6)
            return;
        if (col == 0)
            syncBank();
        plugin::knobColumn(bank_, col, knobSpecs_[static_cast<std::size_t>(col)], c);
    }

    bool stripTurnUnbound(int col, int detents, bool fine) override
    {
        if (state_ == nullptr || col < 0 || col >= 6 || detents == 0)
            return false;
        auto& access = plugin::environment().pluginAccess();
        const bool ok = access.turnKnob(state_->scene, state_->selectedTrack, col, detents, fine);
        if (ok)
        {
            bankDirty_ = true;
            syncBank();
        }
        return ok;
    }

    void build(DrawList& dl, const UiContext& ctx) const override
    {
        if (shell_ == nullptr || state_ == nullptr)
            return;
        const auto& p = ctx.palette;
        auto& access = plugin::environment().pluginAccess();
        const int scene = state_->scene;
        const int track = state_->selectedTrack;
        const auto colour = theme::trackColour(m1::padColour(*shell_, track));
        lastChanges_ = access.changes();
        syncBank();

        const bool dev = state_->devMode;
        if (! access.hasLoaded(scene, track))
        {
            dl.fill(kBody, p.surface1, tk::radiusM);
            dl.stroke(kBody, colour, tk::borderTrackFrame, tk::radiusM);
            dl.text(kBody.x + kBody.w * 0.5f, 276.0f, Align::Centre, TextStyleId::Display, p.text2, "NO PLUGIN LOADED");
            dl.text(kBody.x + kBody.w * 0.5f, 326.0f, Align::Centre, TextStyleId::Body, p.text3,
                    dev ? "Unified CLAP + LV2 + Tier-S Native Host. Select a plugin or import a .zss snapshot."
                        : "Choose an instrument or effect for this track.");
            if (access.lastBudgetError() != engine::DspBudgetError::Ok)
            {
                dl.fill({300.0f, 348.0f, 680.0f, 32.0f}, theme::withOpacity(p.warn, 0.18f), tk::radiusS);
                dl.text(kBody.x + kBody.w * 0.5f, 364.0f, Align::Centre, TextStyleId::Label, p.warn,
                        dev ? budgetErrorText(access.lastBudgetError()) : std::string_view("DSP limit reached"));
            }
            Button::draw(dl, ctx, kEmptyPickBtn, {"SELECT PLUGIN", ButtonStyle::Primary, false, false, true});
            Button::draw(dl, ctx, kEmptyZssBtn, {"IMPORT .ZSS", ButtonStyle::Plain, false, false, false});
            return;
        }

        const bool bypassed = access.bypass(scene, track);
        if (access.hasCustomScreen(scene, track))
        {
            const auto nowMs = static_cast<std::uint32_t>(std::max(0.0, ctx.nowMs));
            const auto frame = access.screenRender(scene, track, nowMs);
            if (frame.argb != nullptr && frame.width > 0 && frame.height > 0)
            {
                if constexpr (requires {
                                  dl.blit(kBody, frame.argb, frame.width, frame.height, frame.stride, frame.serial);
                              })
                {
                    dl.blit(kBody, frame.argb, frame.width, frame.height, frame.stride, frame.serial);
                    if (bypassed)
                    {
                        dl.fill(kBody, theme::withOpacity(p.bg, 0.55f));
                        dl.fill({kBody.right() - 128, kBody.y + 16, 112, 32}, p.warn, tk::radiusS);
                        dl.text(kBody.right() - 72, kBody.y + 32, Align::Centre, TextStyleId::Label, p.onAccent,
                                "BYPASSED");
                    }
                    return;
                }
            }
        }

        // Unified host panel (CLAP + LV2 + Tier-S Native)
        dl.fill(kBody, p.surface1, tk::radiusM);
        dl.stroke(kBody, colour, tk::borderTrackFrame, tk::radiusM);
        draw::hline(dl, kBody.x + 16, kBody.right() - 16, 246.0f, p.border);

        const auto preset = access.currentPreset(scene, track);
        dl.text(kBody.x + 16, 178.0f, Align::Left, TextStyleId::Title, p.text1,
                nameBuf_.view().empty() ? std::string_view("PLUGIN") : nameBuf_.view());

        if (dev)
        {
            // Backend + cpuTier badges (Developer Mode only)
            const RectF rBackend{kBody.x + 16, 198.0f, 64.0f, 22.0f};
            dl.fill(rBackend, p.surface3, tk::radiusXs);
            dl.text(rBackend.x + rBackend.w * 0.5f, rBackend.y + 11.0f, Align::Centre, TextStyleId::Caption, p.text1,
                    backendBadge(backendBuf_.view()));

            const RectF rTier{rBackend.right() + 6.0f, 198.0f, 64.0f, 22.0f};
            const std::uint32_t tierCol = tierChar_ == 'B' ? p.warn : (tierChar_ == 'A' ? p.accent : p.play);
            dl.fill(rTier, theme::withOpacity(tierCol, 0.22f), tk::radiusXs);
            dl.stroke(rTier, tierCol, 1.0f, tk::radiusXs);
            dl.text(rTier.x + rTier.w * 0.5f, rTier.y + 11.0f, Align::Centre, TextStyleId::Caption, tierCol,
                    tierBuf_.view());

            subtitle_.format("%.*s%s%.*s", static_cast<int>(vendorBuf_.length), vendorBuf_.text,
                             (! vendorBuf_.view().empty() && ! preset.empty()) ? " \xC2\xB7 " : "",
                             static_cast<int>(preset.size()), preset.data());
            if (! subtitle_.view().empty())
                dl.text(rTier.right() + 10.0f, 209.0f, Align::Left, TextStyleId::Caption, p.text2, subtitle_.view());
        }
        else if (! preset.empty())
        {
            subtitle_.format("%.*s", static_cast<int>(preset.size()), preset.data());
            dl.text(kBody.x + 16, 209.0f, Align::Left, TextStyleId::Caption, p.text2, subtitle_.view());
        }

        // BAR 1..4 pagination + < / >
        const int pages = std::max(1, access.pageCount(scene, track));
        const int page = std::clamp(access.currentPage(scene, track), 0, pages - 1);
        Button::draw(dl, ctx, kBtnPrevPage, {"<", ButtonStyle::Plain, page <= 0, false, false});
        for (int b = 0; b < 4; ++b)
        {
            barLbl_[static_cast<std::size_t>(b)].format("BAR%d", b + 1);
            const bool validBar = b < pages;
            const bool activeBar = b == page;
            Button::draw(dl, ctx, barPageBtn(b),
                         {barLbl_[static_cast<std::size_t>(b)].view(),
                          activeBar ? ButtonStyle::Primary : ButtonStyle::Plain, ! validBar, false, activeBar});
        }
        Button::draw(dl, ctx, kBtnNextPage, {">", ButtonStyle::Plain, page + 1 >= pages, false, false});

        // Right action buttons
        midiBtnBuf_.format("MFX (%d)", cachedMidiCount_);
        Button::draw(dl, ctx, kBtnMidiFx, {midiBtnBuf_.view(), ButtonStyle::Plain, false, false, false});

        Button::draw(
            dl, ctx, kBtnSidechain,
            {scBtnBuf_.view(), cachedSc_ >= 0 ? ButtonStyle::Primary : ButtonStyle::Plain, false, false, false});

        Button::draw(dl, ctx, kBtnZss, {".ZSS", ButtonStyle::Plain, false, false, false});
        Button::draw(dl, ctx, kBtnPresets, {"PRESETS", ButtonStyle::Plain, false, false, false});
        Button::draw(dl, ctx, kBtnSelect, {"SELECT", ButtonStyle::Plain, false, false, false});
        Toggle::draw(dl, ctx, kBtnBypass, {"BYPASS", bypassed, false, false, false, p.warn});

        // Sub-header status line: active page bank + lock telemetry or budget warning
        pageText_.format("PG %d/%d \xC2\xB7 %.*s", page + 1, pages, 20,
                         bank_.tab.view().empty() ? "CONTROLS" : bank_.tab.text);
        dl.text(kBody.x + 16, 234.0f, Align::Left, TextStyleId::Caption, p.text2, pageText_.view());

        if (dragLock_.locked())
        {
            const int col = dragLock_.lockedId();
            if (col >= 0 && col < 6)
            {
                const auto& kv = bank_.columns[static_cast<std::size_t>(col)];
                MagneticDragLock::drawHeaderBadge(dl, ctx, {704.0f, 216.0f, 548.0f, 26.0f}, colour, kv.label.view(),
                                                  kv.valueText.view(), dragLock_.fineScrub());
            }
        }
        else if (access.lastBudgetError() != engine::DspBudgetError::Ok)
        {
            dl.text(kBody.right() - 16, 234.0f, Align::Right, TextStyleId::Caption, p.warn,
                    dev ? budgetErrorText(access.lastBudgetError()) : std::string_view("DSP limit reached"));
        }

        // 6 Encoder cards (with MagneticDragLock support)
        for (int col = 0; col < 6; ++col)
        {
            const auto r = paramCardRect(col);
            const auto& k = bank_.columns[static_cast<std::size_t>(col)];
            if (! k.active)
            {
                dl.fill(r, p.bg, tk::radiusM);
                dl.stroke(r, p.border, 1.0f, tk::radiusM);
                dl.text(r.x + r.w * 0.5f, r.y + r.h * 0.5f, Align::Centre, TextStyleId::Caption, p.text3, "--");
                continue;
            }
            dl.fill(r, p.surface2, tk::radiusM);
            dl.stroke(r, p.borderStrong, 1.0f, tk::radiusM);
            if (dragLock_.locked() && dragLock_.lockedId() == col)
                MagneticDragLock::drawLockOverlay(dl, ctx, r, colour, dragLock_.fineScrub());

            knobNum_[static_cast<std::size_t>(col)].format("ENC %d", col + 1);
            dl.text(r.x + 14, r.y + 22, Align::Left, TextStyleId::Caption, colour,
                    knobNum_[static_cast<std::size_t>(col)].view());
            dl.text(r.x + r.w * 0.5f, r.y + 72, Align::Centre, TextStyleId::Label, p.text2, k.label.view());
            dl.text(r.x + r.w * 0.5f, r.y + 156, Align::Centre, TextStyleId::ValueL, bypassed ? p.text3 : p.text1,
                    k.valueText.view());

            const RectF bar{r.x + 20, r.y + 224, r.w - 40, 10};
            dl.fill(bar, p.surface1, 5.0f);
            const float norm = std::clamp(k.norm, 0.0f, 1.0f);
            if (k.bipolar)
            {
                const float mid = bar.x + bar.w * 0.5f;
                const float pos = bar.x + bar.w * norm;
                const float a = std::min(mid, pos), b = std::max(mid, pos);
                dl.fill({a, bar.y, std::max(4.0f, b - a), bar.h}, bypassed ? p.text3 : colour, 5.0f);
            }
            else
                dl.fill({bar.x, bar.y, std::max(4.0f, bar.w * norm), bar.h}, bypassed ? p.text3 : colour, 5.0f);

            dl.text(r.x + r.w * 0.5f, r.y + 286, Align::Centre, TextStyleId::Caption, p.text3,
                    dragLock_.locked() && dragLock_.lockedId() == col && dragLock_.fineScrub() ? "FINE" : "DRAG / ENC");
        }
    }

    bool dirty(double) const override
    {
        if (state_ == nullptr)
            return false;
        const auto& access = plugin::environment().pluginAccess();
        if (access.changes() != lastChanges_)
            return true;
        return access.hasLoaded(state_->scene, state_->selectedTrack) &&
               access.hasCustomScreen(state_->scene, state_->selectedTrack);
    }

    bool handle(const io::ControlEvent& e, UiContext&) override
    {
        if (shell_ == nullptr || state_ == nullptr)
            return false;
        auto& access = plugin::environment().pluginAccess();
        const int scene = state_->scene;
        const int track = state_->selectedTrack;

        if (! access.hasLoaded(scene, track))
        {
            if (e.control == io::Control::SelectorPush && e.kind == Kind::Press)
            {
                shell_->open("plugin.select");
                return true;
            }
            if (touch::isTouch(e) && e.value == touch::kDown)
            {
                const float x = touch::x(e), y = touch::y(e);
                if (contains(kEmptyPickBtn, x, y))
                {
                    shell_->open("plugin.select");
                    return true;
                }
                if (contains(kEmptyZssBtn, x, y))
                {
                    shell_->open("plugin.zss");
                    return true;
                }
            }
            return false;
        }

        if (access.hasCustomScreen(scene, track))
        {
            if (e.control == io::Control::Selector && e.kind == Kind::Turn)
            {
                const bool ok = access.screenSelectorTurn(scene, track, e.value);
                bankDirty_ = true;
                return ok;
            }
            if (e.control == io::Control::SelectorPush && e.kind == Kind::Press)
            {
                const bool ok = access.screenSelectorPush(scene, track);
                bankDirty_ = true;
                return ok;
            }
            if (touch::isTouch(e))
            {
                const float cx = touch::x(e), cy = touch::y(e);
                const bool inside = contains(kBody, cx, cy);
                if (e.value == touch::kDown && ! inside)
                    return false;
                if (e.value == touch::kDown)
                    touchActive_ = true;
                if (! touchActive_)
                    return false;
                const int px = std::clamp(static_cast<int>(std::lround((cx - kBody.x) / touch::kToCanvas)), 0,
                                          plugin::kScreenWidth - 1);
                const int py = std::clamp(static_cast<int>(std::lround((cy - kBody.y) / touch::kToCanvas)), 0,
                                          plugin::kScreenHeight - 1);
                const int phase = e.value == touch::kDown ? 0 : (e.value == touch::kDrag ? 1 : 2);
                if (phase == 2)
                    touchActive_ = false;
                const bool ok = access.screenTouch(scene, track, phase, px, py);
                bankDirty_ = true;
                return ok || inside;
            }
            return false;
        }

        // Physical BAR 1..4 buttons select encoder banks 0..3
        if (e.kind == Kind::Press && e.control >= io::Control::Bar1 && e.control <= io::Control::Bar4)
        {
            const int bar = static_cast<int>(e.control) - static_cast<int>(io::Control::Bar1);
            const int pages = std::max(1, access.pageCount(scene, track));
            if (bar < pages)
            {
                access.setPage(scene, track, bar);
                bankDirty_ = true;
                return true;
            }
            return false;
        }

        // Generic / LV2 / Tier-S paged encoder UI
        if (e.control == io::Control::Selector && e.kind == Kind::Turn)
        {
            const int pages = std::max(1, access.pageCount(scene, track));
            const int next = std::clamp(access.currentPage(scene, track) + (e.value > 0 ? 1 : -1), 0, pages - 1);
            access.setPage(scene, track, next);
            bankDirty_ = true;
            return true;
        }

        if (touch::isTouch(e))
        {
            const float x = touch::x(e), y = touch::y(e);
            if (e.value == touch::kDrag && dragLock_.locked())
            {
                const float prev = dragLock_.value01();
                dragLock_.drag(x, y, state_->shift);
                const int col = dragLock_.lockedId();
                const float delta = dragLock_.value01() - prev;
                const int detents = static_cast<int>(std::lround(delta * 40.0f));
                if (detents != 0)
                {
                    access.turnKnob(scene, track, col, detents, dragLock_.fineScrub() || state_->shift);
                    bankDirty_ = true;
                }
                return true;
            }
            if (e.value == touch::kUp)
            {
                if (dragLock_.locked())
                {
                    dragLock_.end(x, y);
                    return true;
                }
                return false;
            }
            if (e.value == touch::kDown)
            {
                if (contains(kBtnPresets, x, y))
                {
                    shell_->open("plugin.presets");
                    return true;
                }
                if (contains(kBtnSelect, x, y))
                {
                    shell_->open("plugin.select");
                    return true;
                }
                if (contains(kBtnZss, x, y))
                {
                    shell_->open("plugin.zss");
                    return true;
                }
                if (contains(kBtnMidiFx, x, y))
                {
                    shell_->open("plugin.midifx");
                    return true;
                }
                if (contains(kBtnSidechain, x, y))
                {
                    shell_->open("plugin.sidechain");
                    return true;
                }
                if (contains(kBtnBypass, x, y))
                {
                    access.setBypass(scene, track, ! access.bypass(scene, track));
                    return true;
                }
                if (contains(kBtnPrevPage, x, y))
                {
                    access.setPage(scene, track, std::max(0, access.currentPage(scene, track) - 1));
                    bankDirty_ = true;
                    return true;
                }
                if (contains(kBtnNextPage, x, y))
                {
                    const int pages = std::max(1, access.pageCount(scene, track));
                    access.setPage(scene, track, std::min(pages - 1, access.currentPage(scene, track) + 1));
                    bankDirty_ = true;
                    return true;
                }
                const int pages = std::max(1, access.pageCount(scene, track));
                for (int b = 0; b < 4; ++b)
                {
                    if (b < pages && contains(barPageBtn(b), x, y))
                    {
                        access.setPage(scene, track, b);
                        bankDirty_ = true;
                        return true;
                    }
                }
                for (int col = 0; col < 6; ++col)
                {
                    const auto card = paramCardRect(col);
                    if (contains(card, x, y) && bank_.columns[static_cast<std::size_t>(col)].active)
                    {
                        dragLock_.begin(col, DragAxis::Vertical, x, y,
                                        bank_.columns[static_cast<std::size_t>(col)].norm, 220.0f);
                        return true;
                    }
                }
                return contains(kBody, x, y);
            }
        }
        return false;
    }

private:
    void syncBank() const noexcept
    {
        if (state_ == nullptr)
            return;
        auto& access = plugin::environment().pluginAccess();
        const int s = state_->scene, t = state_->selectedTrack;
        const std::uint32_t ch = access.changes();
        if (! bankDirty_ && s == bankScene_ && t == bankTrack_ && ch == bankChanges_ && ! access.hasCustomScreen(s, t))
            return;
        access.readKnobs(s, t, bank_);
        if (access.hasLoaded(s, t))
        {
            nameBuf_.set(access.loadedName(s, t));
            vendorBuf_.set(access.loadedVendor(s, t));
            backendBuf_.set(access.loadedBackend(s, t));
            const auto tier = access.loadedCpuTier(s, t);
            const auto tb = tierBadge(tier);
            tierChar_ = tb.empty() ? 'S' : tb[0];
            tierBuf_.format("TIER %c", tierChar_);
            int midiCount = 0;
            for (int u = 0; u < engine::kMidiFxSlots; ++u)
                if (! access.midiFxId(s, t, u).empty())
                    ++midiCount;
            cachedMidiCount_ = midiCount;
            cachedSc_ = access.sidechainSource(s, t);
            if (cachedSc_ >= 0 && cachedSc_ < 16)
                scBtnBuf_.format("SC T%d", cachedSc_ + 1);
            else
                scBtnBuf_.set("SC OFF");
        }
        else
        {
            nameBuf_.set({});
            vendorBuf_.set({});
            backendBuf_.set({});
            tierChar_ = 'S';
            tierBuf_.set("TIER S");
            cachedMidiCount_ = 0;
            cachedSc_ = -1;
            scBtnBuf_.set("SC OFF");
        }
        bankScene_ = s;
        bankTrack_ = t;
        bankChanges_ = ch;
        bankDirty_ = false;
    }

    ShellApi* shell_;
    UiState* state_;
    mutable plugin::PluginKnobBank bank_{};
    mutable std::array<core::ParamSpec, 6> knobSpecs_{};
    mutable int bankScene_ = -1, bankTrack_ = -1;
    mutable std::uint32_t bankChanges_ = 0xFFFFFFFFu;
    mutable std::uint32_t lastChanges_ = 0xFFFFFFFFu;
    mutable bool bankDirty_ = true;
    mutable FixedText<48> nameBuf_{};
    mutable FixedText<48> vendorBuf_{};
    mutable FixedText<16> backendBuf_{};
    mutable FixedText<16> tierBuf_{};
    mutable char tierChar_ = 'S';
    mutable int cachedMidiCount_ = 0;
    mutable int cachedSc_ = -1;
    mutable FixedText<64> subtitle_{};
    mutable FixedText<48> pageText_{};
    mutable FixedText<16> midiBtnBuf_{};
    mutable FixedText<16> scBtnBuf_{};
    mutable std::array<FixedText<8>, 4> barLbl_{};
    mutable std::array<FixedText<8>, 6> knobNum_{};
    MagneticDragLock dragLock_{};
    bool touchActive_ = false;
};

std::unique_ptr<Widget> makePluginPanel(const ScreenSpec&, const WidgetArgs& a)
{
    return std::make_unique<PluginPanel>(a);
}

constexpr ModuleSpec kPluginModule{"plugin", "PLUGIN", "PluginThumb", "plugin.strip", "track.plugin", 0xFF};
} // namespace

void plugin::showEffectPresets(ShellApi& shell, fx::Slot slot, int scene, int track)
{
    shell.showList(presetList(shell, scene, track, slot));
}

void plugin::showEffectPicker(ShellApi& shell, fx::Slot slot, int scene, int track)
{
    shell.showList(pluginList(shell, scene, track, slot));
}
} // namespace ui

APP_REGISTER_WIDGET("PluginPanel", &ui::makePluginPanel)
APP_REGISTER_MODULE((ui::kPluginModule))
APP_REGISTER_POPUP((ui::PopupSpec{.kind = ui::PopupSpec::Kind::List, .id = "plugin.select", .title = "SELECT PLUGIN"}))
APP_REGISTER_POPUP((ui::PopupSpec{.kind = ui::PopupSpec::Kind::List, .id = "plugin.presets", .title = "PRESETS"}))
APP_REGISTER_POPUP((ui::PopupSpec{.kind = ui::PopupSpec::Kind::List, .id = "plugin.zss", .title = "IMPORT .ZSS"}))
APP_REGISTER_POPUP((ui::PopupSpec{.kind = ui::PopupSpec::Kind::List, .id = "plugin.midifx", .title = "MIDI FX CHAIN"}))
APP_REGISTER_POPUP((ui::PopupSpec{.kind = ui::PopupSpec::Kind::List, .id = "plugin.sidechain", .title = "SIDECHAIN"}))
APP_REGISTER_POPUP_FACTORY("plugin.select", &ui::makeSelectPlugin)
APP_REGISTER_POPUP_FACTORY("plugin.presets", &ui::makePluginPresets)
APP_REGISTER_POPUP_FACTORY("plugin.zss", &ui::makeImportZss)
APP_REGISTER_POPUP_FACTORY("plugin.midifx", &ui::makeMidiFxMenu)
APP_REGISTER_POPUP_FACTORY("plugin.sidechain", &ui::makeSidechainMenu)
APP_REGISTER_SCREEN((ui::ScreenSpec{.id = "track.plugin",
                                    .title = "PLUGIN",
                                    .parent = "track.menu",
                                    .body = ui::BodyTemplate::Full,
                                    .contextBar = ui::ContextBarKind::TrackContext,
                                    .rail = {},
                                    .bodyComponent = "PluginPanel",
                                    .strip = {"PLUGIN", {}}}))
