#include "app/views/track/PluginFx.h"

#include "app/PluginHost.h"
#include "app/UiRouter.h"
#include "app/views/track/TrackShared.h"

#include "base/os/Time.h"
#include "domain/FxEdits.h"
#include "model/Project.h"
#include "plugin/clap/PluginScreen.h"
#include "plugin/clap/RemoteControls.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <functional>

namespace app::track
{
namespace
{
constexpr int kControls = 6;
constexpr int kAllSlots = 24;
constexpr int kFineDetents = plugin::clap::RemoteControls::kDetentsPerRange * plugin::clap::RemoteControls::kFineFactor;

struct PluginSlotDef
{
    std::string_view prefix;
    domain::ChainTarget target;
    int busIndex;
    int unitIndex;
};

constexpr PluginSlotDef kSlotDefs[kAllSlots] = {
    {"fx1", domain::ChainTarget::Track, 0, 0},     {"fx2", domain::ChainTarget::Track, 0, 1},
    {"send", domain::ChainTarget::Send, 0, 0},     {"master", domain::ChainTarget::Master, 0, 0},
    {"trk2", domain::ChainTarget::Track, 0, 2},    {"trk3", domain::ChainTarget::Track, 0, 3},
    {"trk4", domain::ChainTarget::Track, 0, 4},    {"trk5", domain::ChainTarget::Track, 0, 5},
    {"rack0", domain::ChainTarget::Rack, 0, 0},    {"rack1", domain::ChainTarget::Rack, 0, 1},
    {"rack2", domain::ChainTarget::Rack, 0, 2},    {"rack3", domain::ChainTarget::Rack, 0, 3},
    {"senda1", domain::ChainTarget::Send, 0, 1},   {"senda2", domain::ChainTarget::Send, 0, 2},
    {"senda3", domain::ChainTarget::Send, 0, 3},   {"sendb0", domain::ChainTarget::Send, 1, 0},
    {"sendb1", domain::ChainTarget::Send, 1, 1},   {"sendb2", domain::ChainTarget::Send, 1, 2},
    {"sendb3", domain::ChainTarget::Send, 1, 3},   {"mst1", domain::ChainTarget::Master, 0, 1},
    {"mst2", domain::ChainTarget::Master, 0, 2},   {"mst3", domain::ChainTarget::Master, 0, 3},
    {"mst4", domain::ChainTarget::Master, 0, 4},   {"mst5", domain::ChainTarget::Master, 0, 5},
};

int canonicalScene(int scene, int engineSlot) noexcept
{
    if (engineSlot >= engine::fxbank::kSendASlotBase)
        return 0;
    if (engineSlot >= engine::fxbank::kRackSlotBase)
        return (engineSlot - engine::fxbank::kRackSlotBase) / engine::fxbank::kRackUnits;
    return scene & (base::kScenes - 1);
}

// The keys, built once ("fx1.plugin.c1" …): the views columns() hands out.
const std::array<std::array<std::string, kControls>, kAllSlots>& keyNames()
{
    static const auto names = []
    {
        std::array<std::array<std::string, kControls>, kAllSlots> n;
        for (std::size_t s = 0; s < kAllSlots; ++s)
            for (std::size_t c = 0; c < kControls; ++c)
                n[s][c] = std::string(kSlotDefs[s].prefix) + ".plugin.c" + std::to_string(c + 1);
        return n;
    }(); // rt-ok: message-thread constant table, built at first use
    return names;
}

bool lessNoCase(const std::string& a, const std::string& b)
{
    return std::lexicographical_compare(a.begin(), a.end(), b.begin(), b.end(), [](unsigned char x, unsigned char y)
                                        { return std::tolower(x) < std::tolower(y); });
}

bool declaresEffect(const std::vector<std::string>& features)
{
    return std::find(features.begin(), features.end(), "audio-effect") != features.end(); // CLAP's feature name
}

std::uint32_t mix(std::uint32_t h, std::uint64_t v) noexcept
{
    return (h ^ static_cast<std::uint32_t>(v ^ (v >> 32))) * 16777619u;
}

std::uint32_t nowMs() noexcept
{
    return static_cast<std::uint32_t>(static_cast<std::uint64_t>(base::os::monotonicNs() / 1000000));
}

void sceneTrackOf(int scope, int& scene, int& track) noexcept
{
    scene = (scope >> 4) & (base::kScenes - 1);
    track = scope & (base::kTracks - 1);
}
} // namespace

PluginFx::PluginFx(Shared& shared) : sh_(shared) {}

int PluginFx::slotIndexFor(const domain::ChainAddress& addr) noexcept
{
    const int wantedBus = (addr.target == domain::ChainTarget::Send) ? (addr.busIndex & 1) : 0;
    for (int i = 0; i < kAllSlots; ++i)
        if (kSlotDefs[i].target == addr.target && kSlotDefs[i].busIndex == wantedBus &&
            kSlotDefs[i].unitIndex == static_cast<int>(addr.unitIndex))
            return i;
    return -1;
}

bool PluginFx::parse(std::string_view key, int& slot, int& control) noexcept
{
    for (int s = 0; s < kAllSlots; ++s)
    {
        const auto p = kSlotDefs[s].prefix;
        constexpr std::string_view kMid = ".plugin.c";
        if (key.size() == p.size() + kMid.size() + 1 && key.substr(0, p.size()) == p &&
            key.substr(p.size(), kMid.size()) == kMid)
        {
            const char d = key.back();
            if (d < '1' || d > '0' + kControls)
                return false;
            slot = s;
            control = d - '1';
            return true;
        }
    }
    return false;
}

PluginFx::Live PluginFx::liveEngineSlot(int scene, int engineSlot) const
{
    Live l;
    auto* host = sh_.ctx.plugins;
    if (host == nullptr || engineSlot < 0 || engineSlot >= engine::fxbank::kFxSlots)
        return l;
    const int sc = canonicalScene(scene, engineSlot);
    auto& fx = host->fx();
    if (! fx.live(sc, engineSlot))
        return l;
    l.controls = fx.controls(sc, engineSlot);
    l.screen = fx.screen(sc, engineSlot);
    l.instance = &fx.node(sc, engineSlot)->instance();
    l.generation = fx.generation(sc, engineSlot);
    return l;
}

PluginFx::Live PluginFx::live(int slot, int scene, int track) const
{
    if (slot < 0 || slot >= kAllSlots)
        return {};
    const auto& def = kSlotDefs[slot];
    const int bus = def.target == domain::ChainTarget::Track ? (track & (base::kTracks - 1))
                    : def.target == domain::ChainTarget::Rack ? (scene & (base::kScenes - 1))
                    : def.target == domain::ChainTarget::Send ? (def.busIndex & 1)
                                                              : 0;
    const domain::ChainAddress addr {def.target, static_cast<std::uint8_t>(bus),
                                     static_cast<std::uint8_t>(def.unitIndex)};
    return liveEngineSlot(scene, domain::toGlobalFxSlot(addr));
}

PluginFx::Live PluginFx::liveForKey(int slotIndex) const
{
    if (deviceContext_)
    {
        const bool onDevice = sh_.ctx.host != nullptr &&
                          (sh_.ctx.host->current().id == "device.fx" || sh_.ctx.host->current().id == "device.matrix");
        if (slotIndex >= 4 || onDevice)
        {
            const auto ctx = deviceContext_();
            if (ctx.valid && slotIndexFor(ctx.addr) == slotIndex)
                return liveEngineSlot(ctx.scene, domain::toGlobalFxSlot(ctx.addr));
        }
    }
    return live(slotIndex, sh_.scene(), sh_.track());
}

bool PluginFx::editorOfEngine(int scene, int engineSlot) const
{
    return editorOpen() && editor_.engineSlot == engineSlot &&
           editor_.scene == canonicalScene(scene, engineSlot);
}

bool PluginFx::editorOf(int slot, int scene, int track) const
{
    return editorOfEngine(scene, domain::fxEngineSlot(slot, track));
}

void PluginFx::columns(int slot, std::string_view mixKey, std::array<std::string_view, 6>& out) const
{
    const bool open = editorOf(slot, sh_.scene(), sh_.track());
    const auto& names = keyNames()[static_cast<std::size_t>(slot & 3)];
    for (int c = 0; c < kControls; ++c)
        out[static_cast<std::size_t>(c)] = names[static_cast<std::size_t>(c)];
    if (! open)
        out[kControls - 1] = mixKey;
}

void PluginFx::chainColumns(const domain::ChainAddress& addr, int scene, std::string_view mixKey,
                            std::array<std::string_view, 6>& out) const
{
    const int idx = slotIndexFor(addr);
    if (idx < 0)
        return;
    const bool open = editorOfEngine(scene, domain::toGlobalFxSlot(addr));
    const auto& names = keyNames()[static_cast<std::size_t>(idx)];
    for (int c = 0; c < kControls; ++c)
        out[static_cast<std::size_t>(c)] = names[static_cast<std::size_t>(c)];
    if (! open)
        out[kControls - 1] = mixKey;
}

std::uint32_t PluginFx::chainChanges(const domain::ChainAddress& addr, int scene) const
{
    const int e = domain::toGlobalFxSlot(addr);
    const auto l = liveEngineSlot(scene, e);
    std::uint32_t h = 2166136261u;
    h = mix(h, l.generation);
    if (l.controls != nullptr)
    {
        h = mix(h, static_cast<std::uint64_t>(l.controls->pageIndex()));
        h = mix(h, static_cast<std::uint64_t>(l.controls->pageCount()));
        if (const auto* p = l.controls->page())
            for (auto id : p->params)
                h = mix(h, id);
    }
    h = mix(h, editorOfEngine(scene, e) ? 1u : 0u);
    return h;
}

std::uint32_t PluginFx::changes(int slot) const
{
    const auto l = live(slot, sh_.scene(), sh_.track());
    std::uint32_t h = 2166136261u;
    h = mix(h, l.generation);
    if (l.controls != nullptr)
    {
        h = mix(h, static_cast<std::uint64_t>(l.controls->pageIndex()));
        h = mix(h, static_cast<std::uint64_t>(l.controls->pageCount()));
        if (const auto* p = l.controls->page())
            for (auto id : p->params)
                h = mix(h, id);
    }
    h = mix(h, editorOf(slot, sh_.scene(), sh_.track()) ? 1u : 0u);
    return h;
}

// ---- the knob keys ----

int PluginFx::formatControl(const void* ctx, float v, char* buf, int size) noexcept
{
    if (buf == nullptr || size <= 0)
        return 0;
    buf[0] = '\0';
    const auto& k = *static_cast<const Key*>(ctx);
    const auto l = k.owner->liveForKey(k.slot);
    const auto* p = l.controls != nullptr ? l.controls->paramFor(k.control, false) : nullptr;
    if (p == nullptr)
        return 0;
    try
    {
        const auto text = l.instance->valueText(p->id, static_cast<double>(v));
        const int n = std::snprintf(buf, static_cast<std::size_t>(size), "%s", text.c_str());
        return n < 0 ? 0 : (n < size ? n : size - 1);
    }
    catch (...)
    {
        return 0;
    }
}

const gui::ColumnSpec* PluginFx::spec(std::string_view key) const
{
    int slot = 0, control = 0;
    if (! parse(key, slot, control))
        return nullptr;
    const auto l = liveForKey(slot);
    const auto* p = l.controls != nullptr ? l.controls->paramFor(control, false) : nullptr;
    if (p == nullptr)
        return nullptr; // an empty slot of the page: an empty column
    auto it = keys_.find(key);
    if (it == keys_.end())
        it = keys_.emplace(std::string(key), Key{}).first;
    auto& k = it->second;
    k.owner = this;
    k.slot = slot;
    k.control = control;
    k.label = p->name.empty() ? "PARAM " + std::to_string(control + 1) : p->name;
    auto& s = k.spec;
    s = gui::ColumnSpec{};
    s.label = k.label;
    s.kind = p->stepped() ? gui::ColumnSpec::Kind::Integer : gui::ColumnSpec::Kind::Continuous;
    s.minValue = static_cast<float>(p->minValue);
    s.maxValue = static_cast<float>(p->maxValue);
    const double range = p->maxValue - p->minValue;
    s.coarseStep = p->stepped() ? 1.0f : static_cast<float>(range / plugin::clap::RemoteControls::kDetentsPerRange);
    s.fineStep = p->stepped() ? 1.0f : static_cast<float>(range / kFineDetents);
    s.format = &formatControl;
    s.ctx = &k;
    return &s;
}

float PluginFx::get(std::string_view key, std::uint16_t scope) const
{
    int slot = 0, control = 0, scene = 0, track = 0;
    if (! parse(key, slot, control))
        return 0.0f;
    sceneTrackOf(scope, scene, track);
    const auto l = live(slot, scene, track);
    const auto* p = l.controls != nullptr ? l.controls->paramFor(control, false) : nullptr;
    return p != nullptr ? static_cast<float>(l.instance->value(p->id)) : 0.0f;
}

void PluginFx::set(std::string_view key, std::uint16_t scope, float value)
{
    int slot = 0, control = 0, scene = 0, track = 0;
    if (! parse(key, slot, control))
        return;
    sceneTrackOf(scope, scene, track);
    const auto l = live(slot, scene, track);
    const auto* p = l.controls != nullptr ? l.controls->paramFor(control, false) : nullptr;
    if (p == nullptr || p->readOnly())
        return;
    // The encoder's turn of the difference: one gesture (RemoteControls ends it after a pause), in fine detents.
    const double now = l.instance->value(p->id), range = p->maxValue - p->minValue;
    if (p->stepped())
        l.controls->turn(control, false, static_cast<int>(std::lround(static_cast<double>(value) - now)), nowMs());
    else if (range > 0.0)
        l.controls->turn(control, false,
                         static_cast<int>(std::lround((static_cast<double>(value) - now) * kFineDetents / range)),
                         nowMs(), true);
}

// ---- SELECT EFFECT PLUGIN ----

const gui::popups::FxPluginSelectView* PluginFx::fillSelect()
{
    auto* host = sh_.ctx.plugins;
    if (host == nullptr)
        return nullptr;
    host->requestScan();
    if (host->scanGeneration() != generation_)
    {
        generation_ = host->scanGeneration();
        owned_.clear();
        if (const auto* scanner = host->scanner())
            for (const auto& f : scanner->files())
            {
                if (! f.blocked.empty())
                    continue;
                for (const auto& p : f.plugins)
                {
                    if (! p.usable() || ! p.info.effect || ! declaresEffect(p.info.features))
                        continue;
                    if (std::any_of(owned_.begin(), owned_.end(), [&](const Owned& o) { return o.id == p.info.id; }))
                        continue; // the first binary that has it, as the scanner's plugin() lookup
                    owned_.push_back({p.info.id, p.info.name.empty() ? p.info.id : p.info.name, p.info.vendor, f.path});
                }
            }
        std::stable_sort(owned_.begin(), owned_.end(),
                         [](const Owned& a, const Owned& b) { return lessNoCase(a.name, b.name); });
        choices_.clear();
        for (const auto& o : owned_)
            choices_.push_back({o.id, o.name, o.vendor});
    }
    select_.plugins = choices_;
    select_.scanning = host->scanning();
    select_.folder = host->installFolder();
    auto matchIndex = [&](const std::string& id) -> int {
        for (std::size_t i = 0; i < owned_.size(); ++i)
            if (owned_[i].id == id)
                return static_cast<int>(i);
        return -1;
    };
    for (int s = 0; s < 4; ++s)
    {
        const auto& fx = domain::fxSlotOf(sh_.project(), s, sh_.scene(), sh_.track());
        select_.current[static_cast<std::size_t>(s)] =
            fx.type == model::EffectType::Plugin ? matchIndex(fx.plugin.id) : -1;
    }
    constexpr domain::ChainAddress sendBAddr {domain::ChainTarget::Send, 1, 0};
    const auto& sbfx = domain::chainSlotOf(sh_.project(), sh_.scene(), sendBAddr);
    select_.sendBCurrent = sbfx.type == model::EffectType::Plugin ? matchIndex(sbfx.plugin.id) : -1;
    select_.deviceCurrent = -1;
    if (deviceContext_)
    {
        const auto ctx = deviceContext_();
        if (ctx.valid)
        {
            const auto& dfx = domain::chainSlotOf(sh_.project(), ctx.scene, ctx.addr);
            if (dfx.type == model::EffectType::Plugin)
                select_.deviceCurrent = matchIndex(dfx.plugin.id);
        }
    }
    return &select_;
}

bool PluginFx::chooseChain(int scene, const domain::ChainAddress& addr, int pluginIndex)
{
    if (pluginIndex >= static_cast<int>(owned_.size()))
        return false;
    const std::string id = pluginIndex < 0 ? std::string{} : owned_[static_cast<std::size_t>(pluginIndex)].id;
    if (auto* host = sh_.ctx.plugins;
        host != nullptr && domain::chainSlotOf(sh_.project(), scene, addr).plugin.id != id)
        host->keepChainFxState(scene, addr);
    std::string err;
    bool ok = false;
    if (pluginIndex < 0)
        ok = domain::selectChainFxPlugin(sh_.bus(), scene, addr, {}, {}, {}, &err);
    else
    {
        const auto& o = owned_[static_cast<std::size_t>(pluginIndex)];
        ok = domain::selectChainFxPlugin(sh_.bus(), scene, addr, o.id, o.name, o.path, &err);
    }
    if (! ok && ! err.empty())
    {
        sh_.toast(err);
        if (sh_.ctx.host != nullptr)
            sh_.ctx.host->state().notice.set(err);
    }
    return ok;
}

bool PluginFx::choose(const gui::UiCommand& c)
{
    const int slot = c.a & 3;
    int scene = 0, track = 0;
    sceneTrackOf(c.b, scene, track);
    if (c.c >= static_cast<int>(owned_.size()))
        return false;
    const std::string id = c.c < 0 ? std::string{} : owned_[static_cast<std::size_t>(c.c)].id;
    if (auto* host = sh_.ctx.plugins;
        host != nullptr && domain::fxSlotOf(sh_.project(), slot, scene, track).plugin.id != id)
        host->keepFxState(scene, slot, track); // the one leaving: its turns go into the step undo brings back
    std::string err;
    bool ok = false;
    if (c.c < 0)
        ok = domain::selectFxPlugin(sh_.bus(), slot, scene, track, {}, {}, {}, &err);
    else
    {
        const auto& o = owned_[static_cast<std::size_t>(c.c)];
        ok = domain::selectFxPlugin(sh_.bus(), slot, scene, track, o.id, o.name, o.path, &err);
    }
    if (! ok && ! err.empty())
    {
        sh_.toast(err);
        if (sh_.ctx.host != nullptr)
            sh_.ctx.host->state().notice.set(err);
    }
    return ok;
}

// ---- fx.plugin ----

bool PluginFx::editorOpen() const
{
    if (editor_.scene < 0 || editor_.engineSlot < 0)
        return false;
    const auto l = liveEngineSlot(editor_.scene, editor_.engineSlot);
    return l.screen != nullptr && l.generation == editor_.generation && l.screen->isOpen();
}

void PluginFx::closeEditor()
{
    if (editor_.scene >= 0 && editor_.engineSlot >= 0)
    {
        if (const auto l = liveEngineSlot(editor_.scene, editor_.engineSlot);
            l.screen != nullptr && l.generation == editor_.generation && l.screen->isOpen())
            l.screen->close();
    }
    editor_ = {};
}

gui::PresetSource* PluginFx::presets(int s)
{
    auto* host = sh_.ctx.plugins;
    if (host == nullptr || s < 0 || s >= 4)
        return nullptr;
    auto& p = presets_[static_cast<std::size_t>(s)];
    if (p == nullptr)
        p = std::make_unique<PresetSource>(host->presets(),
                                           [this, host, s] { return host->presetFxSlot(sh_.scene(), s, sh_.track()); });
    return p.get();
}

gui::PresetSource* PluginFx::devicePresets()
{
    auto* host = sh_.ctx.plugins;
    if (host == nullptr || ! deviceContext_)
        return nullptr;
    if (devicePreset_ == nullptr)
        devicePreset_ = std::make_unique<PresetSource>(host->presets(), [this, host]() -> std::unique_ptr<PresetSlot> {
            const auto ctx = deviceContext_();
            return ctx.valid ? host->presetChainFxSlot(ctx.scene, ctx.addr) : nullptr;
        });
    return devicePreset_.get();
}

const gui::screens::FxPluginView* PluginFx::fillView()
{
    if (sh_.ctx.plugins == nullptr)
        return nullptr;
    const int scene = sh_.scene(), track = sh_.track();
    for (int s = 0; s < 4; ++s) // PRESETS: each slot's source names the slot of the selection when it lists
        presets(s);
    (void) devicePresets();
    std::uint32_t h = 2166136261u;
    view_.pixels = nullptr;
    view_.width = view_.height = view_.stride = 0;
    view_.serial = 0;
    view_.image = {};
    auto fillSlotView = [&](gui::screens::FxPluginSlotView& v, std::string& nameBuf, std::string& pageBuf,
                            gui::PresetSource* presetSrc, const model::EffectSlot& fx, int sc, int engineSlot) {
        v = {};
        v.presets.source = presetSrc;
        if (fx.type != model::EffectType::Plugin || fx.plugin.id.empty())
            return;
        const auto l = liveEngineSlot(sc, engineSlot);
        nameBuf =
            l.instance != nullptr ? l.instance->info().name : (fx.plugin.name.empty() ? fx.plugin.id : fx.plugin.name);
        v.name = nameBuf;
        v.loaded = l.instance != nullptr;
        v.screen = l.screen != nullptr && l.screen->available();
        v.editor = editorOfEngine(sc, engineSlot);
        if (l.controls != nullptr && l.controls->page() != nullptr)
        {
            pageBuf = l.controls->page()->name;
            v.page = pageBuf;
            v.pageIndex = l.controls->pageIndex();
            v.pageCount = l.controls->pageCount();
        }
        if (v.editor && l.screen != nullptr)
        {
            view_.pixels = l.screen->pixels();
            view_.width = l.screen->width();
            view_.height = l.screen->height();
            view_.stride = l.screen->stride();
            view_.serial = l.screen->serial();
            view_.image.pixels = l.screen->pixels();
            view_.image.width = l.screen->width();
            view_.image.height = l.screen->height();
            view_.image.stride = l.screen->stride();
            view_.image.serial = imageSerial_;
            view_.image.dirty = imageDirty_;
        }
        h = mix(h, std::hash<std::string>{}(nameBuf));
        h = mix(h, static_cast<std::uint64_t>(v.loaded) | static_cast<std::uint64_t>(v.screen) << 1 |
                       static_cast<std::uint64_t>(v.editor) << 2);
        h = mix(h, std::hash<std::string>{}(pageBuf));
        h = mix(h, static_cast<std::uint64_t>(v.pageIndex) << 16 | static_cast<std::uint64_t>(v.pageCount));
    };
    for (int s = 0; s < 4; ++s)
    {
        const auto& fx = domain::fxSlotOf(sh_.project(), s, scene, track);
        fillSlotView(view_.slots[static_cast<std::size_t>(s)], names_[static_cast<std::size_t>(s)],
                     pages_[static_cast<std::size_t>(s)], presets_[static_cast<std::size_t>(s)].get(), fx, scene,
                     domain::fxEngineSlot(s, track));
        if (fx.type == model::EffectType::Plugin && ! fx.plugin.id.empty())
            h = mix(h, changes(s));
    }
    view_.device = {};
    if (deviceContext_)
    {
        const auto ctx = deviceContext_();
        if (ctx.valid)
        {
            const auto& dfx = domain::chainSlotOf(sh_.project(), ctx.scene, ctx.addr);
            fillSlotView(view_.device, deviceName_, devicePage_, devicePreset_.get(), dfx, ctx.scene,
                         domain::toGlobalFxSlot(ctx.addr));
            if (dfx.type == model::EffectType::Plugin && ! dfx.plugin.id.empty())
                h = mix(h, chainChanges(ctx.addr, ctx.scene));
            h = mix(h, static_cast<std::uint64_t>(domain::toGlobalFxSlot(ctx.addr)) << 8 |
                           static_cast<std::uint64_t>(ctx.scene));
        }
    }
    view_.changes = mix(h, static_cast<std::uint64_t>(scene << 4 | track));
    return &view_;
}

bool PluginFx::editor(const gui::UiCommand& c)
{
    const int slot = c.a & 3;
    int scene = 0, track = 0;
    sceneTrackOf(c.b, scene, track);
    const int engineSlot = domain::fxEngineSlot(slot, track);
    if (c.c == 0)
    {
        if (editorOfEngine(scene, engineSlot))
            closeEditor();
        return true;
    }
    closeEditor(); // one at a time
    const auto l = liveEngineSlot(scene, engineSlot);
    if (l.screen == nullptr || ! l.screen->available() || ! l.screen->open())
        return false;
    editor_ = {canonicalScene(scene, engineSlot), track, slot, engineSlot, l.generation};
    imageSerial_ += 2; // what shows next is drawn and uploaded whole
    imageDirty_.clear();
    return true;
}

bool PluginFx::deviceEditor(const gui::UiCommand& c)
{
    const int engineSlot = c.a;
    if (engineSlot < 0 || engineSlot >= engine::fxbank::kFxSlots)
        return false;
    const int scene = (c.b >= 0 && c.b < base::kRacks) ? c.b : sh_.scene();
    if (c.c == 0)
    {
        if (editorOfEngine(scene, engineSlot))
            closeEditor();
        return true;
    }
    closeEditor();
    const auto l = liveEngineSlot(scene, engineSlot);
    if (l.screen == nullptr || ! l.screen->available() || ! l.screen->open())
        return false;
    const auto addr = domain::fromGlobalFxSlot(engineSlot);
    const int slotIdx = slotIndexFor(addr);
    editor_ = {canonicalScene(scene, engineSlot),
               addr.target == domain::ChainTarget::Track ? static_cast<int>(addr.busIndex) : sh_.track(),
               slotIdx >= 0 ? slotIdx : 0, engineSlot, l.generation};
    imageSerial_ += 2;
    imageDirty_.clear();
    return true;
}

bool PluginFx::page(const gui::UiCommand& c)
{
    int scene = 0, track = 0;
    sceneTrackOf(c.b, scene, track);
    const auto l = live(c.a & 3, scene, track);
    if (l.controls == nullptr || l.controls->pageCount() == 0)
        return false;
    const int n = l.controls->pageCount();
    return l.controls->selectPage(((l.controls->pageIndex() + c.c) % n + n) % n);
}

bool PluginFx::devicePage(const gui::UiCommand& c)
{
    const int engineSlot = c.a;
    if (engineSlot < 0 || engineSlot >= engine::fxbank::kFxSlots)
        return false;
    const int scene = (c.b >= 0 && c.b < base::kRacks) ? c.b : sh_.scene();
    const auto l = liveEngineSlot(scene, engineSlot);
    if (l.controls == nullptr || l.controls->pageCount() == 0)
        return false;
    const int n = l.controls->pageCount();
    return l.controls->selectPage(((l.controls->pageIndex() + c.c) % n + n) % n);
}

bool PluginFx::touch(const gui::UiCommand& c)
{
    if (! editorOpen())
        return false;
    const auto l = liveEngineSlot(editor_.scene, editor_.engineSlot);
    if (l.screen == nullptr)
        return false;
    const bool used = l.screen->touch(c.a, c.b, c.c);
    if (l.controls != nullptr)
        l.controls->syncScreenBank(); // a /1 plug-in may name other knobs after an input
    return used;
}

bool PluginFx::selector(const gui::UiCommand& c)
{
    if (! editorOpen())
        return false;
    const auto l = liveEngineSlot(editor_.scene, editor_.engineSlot);
    if (l.screen == nullptr)
        return false;
    const bool used = c.a == 0 ? l.screen->selectorTurn(c.b) : l.screen->selectorPush();
    if (l.controls != nullptr)
        l.controls->syncScreenBank();
    return used;
}

void PluginFx::frame(double now)
{
    if (editor_.scene < 0 || editor_.engineSlot < 0)
        return;
    if (! editorOpen())
    {
        // A preset load put a new instance in the slot: its screen opens in the old one's place. Else the slot was
        // taken down (its scene left the window, unmounted): nothing to close.
        const auto l = liveEngineSlot(editor_.scene, editor_.engineSlot);
        if (l.screen == nullptr || l.generation == editor_.generation || ! l.screen->available() || ! l.screen->open())
        {
            editor_ = {};
            return;
        }
        editor_.generation = l.generation;
        imageSerial_ += 2; // drawn and uploaded whole
        imageDirty_.clear();
    }
    // Shown no more: no effect page on screen, or another scene or track selected (an insert's: SEND and MASTER belong
    // to no track, editorOf()).
    const auto* host = sh_.ctx.host;
    const auto page = host != nullptr ? host->current().id : std::string_view{};
    const bool fxPage = page == "track.fx1" || page == "track.fx2" || page == "mixer.busFx" || page == "device.fx";
    if (host != nullptr && ! fxPage)
    {
        closeEditor();
        return;
    }
    if (page == "device.fx" && deviceContext_)
    {
        const auto ctx = deviceContext_();
        const int curEngine = ctx.valid ? domain::toGlobalFxSlot(ctx.addr) : -1;
        if (! ctx.valid || editor_.engineSlot != curEngine ||
            editor_.scene != canonicalScene(ctx.scene, curEngine))
        {
            closeEditor();
            return;
        }
    }
    else if (editor_.scene != sh_.scene() ||
             (editor_.engineSlot < domain::kRackChainBase &&
              domain::fromGlobalFxSlot(editor_.engineSlot).busIndex != sh_.track()))
    {
        closeEditor();
        return;
    }
    if (sh_.screenBlank())
        return; // the screen saver: rendered when the screen wakes
    const auto l = liveEngineSlot(editor_.scene, editor_.engineSlot);
    if (l.screen == nullptr)
    {
        editor_ = {};
        return;
    }
    const auto d = l.screen->frame(static_cast<std::uint32_t>(now));
    if (d.empty())
        return;
    imageDirty_.clear(); // what this render changed: the image's next serial uploads only these
    for (const auto& r : d)
        imageDirty_.push_back({static_cast<std::uint16_t>(r.x), static_cast<std::uint16_t>(r.y), r.width, r.height});
    ++imageSerial_;
}

void PluginFx::registerWith(UiRouter& r)
{
    r.addValues(this);
    r.addView(params::RouteId::FxPluginSelect, [this] { return static_cast<const void*>(fillSelect()); });
    r.addView(params::RouteId::FxPlugin, [this] { return static_cast<const void*>(fillView()); });
    r.addCommand("fx.pluginSelect", [this](const gui::UiCommand& c) { return choose(c); });
    r.addCommand("fx.plugin.editor", [this](const gui::UiCommand& c) { return editor(c); });
    r.addCommand("device.plugin.editor", [this](const gui::UiCommand& c) { return deviceEditor(c); });
    r.addCommand("fx.plugin.page", [this](const gui::UiCommand& c) { return page(c); });
    r.addCommand("device.plugin.page", [this](const gui::UiCommand& c) { return devicePage(c); });
    r.addCommand("fx.plugin.touch", [this](const gui::UiCommand& c) { return touch(c); });
    r.addCommand("fx.plugin.selector", [this](const gui::UiCommand& c) { return selector(c); });
    r.addFrame([this](double now) { frame(now); });
}
} // namespace app::track
