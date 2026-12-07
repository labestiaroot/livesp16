// PLUGIN FX slots in the engine (engine/fx/FxPlugin.h, FxSlotBank::setPlugin, Engine::setFxPlugin, the bridge's
// InstallKind::FxPlugin): a model slot of type PLUGIN becomes the bank's "plugin" type with its BYPASS moved onto the
// hosted effect (FxModel); the bank gives the current scene's hosted effect to the slot's PLUGIN instance (built, or
// adopted on demand), runs it in FX1 / FX2 / SEND / MASTER, passes inserts and MASTER without one and silences the
// SEND return; a scene switch or an uninstall drops the one the bank stops running, on the audio thread; the bridge
// retires the replaced one.
#include "base/rt/RealtimeContract.h"
#include "engine/Engine.h"
#include "engine/bridge/EngineBridge.h"
#include "engine/fx/FxModel.h"
#include "engine/fx/FxPlugin.h"
#include "fx/EffectRegistry.h"
#include "fx/EffectRegistryOrder.h"
#include "fx/effects/Plugin.h"
#include "model/Project.h"

#include "unit/engine/FxBankTestUtil.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <memory>
#include <thread>
#include <vector>

using engine::fxbank::FxSlotBank;
using engine::fxbank::kMasterSlot;
using engine::fxbank::kSendSlot;
using fx::effects::Plugin;

namespace
{
constexpr int kN = base::kBlockFrames;
constexpr int kTrack = 3;

// A hosted effect that scales the signal by `gain` and records what it was told, and on which thread it was dropped.
struct Scaler final : fx::HostedEffect
{
    float gain = 0.5f, mix = -1.0f;
    bool bypass = false;
    int processed = 0, drops = 0;
    std::thread::id dropThread{};
    void process(const fx::ProcessContext&, float* l, float* r) noexcept override
    {
        ++processed;
        for (int i = 0; i < kN; ++i)
        {
            l[i] *= gain;
            r[i] *= gain;
        }
    }
    void setMix(float v) noexcept override { mix = v; }
    void setBypass(bool on) noexcept override { bypass = on; }
    int latencySamples() const noexcept override { return 0; }
    void drop(const fx::ProcessContext&) noexcept override
    {
        ++drops;
        dropThread = std::this_thread::get_id();
    }
};

struct Block
{
    alignas(16) std::array<float, kN> l{}, r{};
    static Block ramp()
    {
        Block b;
        for (int i = 0; i < kN; ++i)
        {
            b.l[static_cast<std::size_t>(i)] = 0.01f * static_cast<float>(i + 1);
            b.r[static_cast<std::size_t>(i)] = -0.005f * static_cast<float>(i + 1);
        }
        return b;
    }
    bool scaledBy(float g) const
    {
        const Block in = ramp();
        for (std::size_t i = 0; i < l.size(); ++i)
            if (l[i] != Catch::Approx(g * in.l[i]).margin(1e-7) || r[i] != Catch::Approx(g * in.r[i]).margin(1e-7))
                return false;
        return true;
    }
};

model::EffectSlot pluginSlot(bool bypass = false, double mix = 1.0)
{
    model::EffectSlot s;
    s.type = model::EffectType::Plugin;
    s.params[Plugin::kMix] = mix;
    s.bypass = bypass;
    s.plugin.id = "test.gain";
    return s;
}

// Installs `slot` into bank slots `s` (every other slot Off) as the engine's scene snapshot does.
void apply(FxSlotBank& bank, std::initializer_list<int> slots, const model::EffectSlot& slot)
{
    engine::fxbank::FxSlotState st;
    for (int s : slots)
        st.slot[static_cast<std::size_t>(s)] =
            engine::fxbank::settingsOf(slot, FxSlotBank::kindOf(s), bank.types(FxSlotBank::kindOf(s)));
    bank.applyScene(st);
}
void apply(FxSlotBank& bank, int s, const model::EffectSlot& slot)
{
    apply(bank, {s}, slot);
}

// Blocks of the ramp through slot `s`; returns the last.
Block run(FxSlotBank& bank, int s, int blocks = 8)
{
    Block b;
    base::rt::ScopedRealtimeThread rt;
    for (int k = 0; k < blocks; ++k)
    {
        bank.beginBlock(banktest::context(), false);
        b = Block::ramp();
        if (s == kMasterSlot)
            bank.processMaster(b.l.data(), b.r.data());
        else if (s == kSendSlot)
        {
            if (! bank.processSend(b.l.data(), b.r.data()))
                b = Block{};
        }
        else
            bank.processInsert(s / engine::fxbank::kInsertUnits, b.l.data(), b.r.data());
    }
    return b;
}
} // namespace

TEST_CASE("fx plugin slots: the model's PLUGIN slot as bank settings", "[engine][fx][plugin]")
{
    FxSlotBank bank;
    banktest::build(bank);
    for (int s : {engine::fxbank::insertSlot(kTrack, 0), kSendSlot, kMasterSlot})
    {
        const auto kind = FxSlotBank::kindOf(s);
        const auto st = engine::fxbank::settingsOf(pluginSlot(true, 0.5), kind, bank.types(kind));
        CHECK(st.type == fx::typeIndexOf(bank.types(kind), "plugin"));
        CHECK(st.bypass == 0); // the hosted effect bypasses, against its latency-aligned dry path
        CHECK(st.options[Plugin::kBypass] == 1);
        CHECK(st.options[Plugin::kSend] == (s == kSendSlot ? 1 : 0));
        CHECK(st.optionMask == 3);
        CHECK(st.params[Plugin::kMix] == 0.5f);
    }
    CHECK(engine::fxbank::effectIdOf(model::EffectType::Plugin) == "plugin");
    CHECK(engine::fxbank::effectTypeOf("plugin") == model::EffectType::Plugin);
}

TEST_CASE("fx plugin slots: the bank runs the hosted effect in every slot kind; without one inserts and MASTER pass, "
          "SEND is silent",
          "[engine][fx][plugin]")
{
    FxSlotBank bank;
    banktest::build(bank);
    const int fx1 = engine::fxbank::insertSlot(kTrack, 0), fx2 = engine::fxbank::insertSlot(kTrack, 1);
    for (int s : {fx1, fx2, kSendSlot, kMasterSlot})
    {
        INFO("slot " << s);
        apply(bank, s, pluginSlot());
        CHECK_FALSE(bank.slot(s).bypassed());
        if (s == kSendSlot)
            CHECK(run(bank, s).scaledBy(0.0f));
        else
            CHECK(run(bank, s).scaledBy(1.0f));

        Scaler h;
        bank.setPlugin(s, &h);
        CHECK(bank.plugin(s) == &h);
        CHECK(h.mix == 1.0f);
        CHECK(run(bank, s).scaledBy(0.5f));
        CHECK(h.processed >= 8);

        apply(bank, s, pluginSlot(true, 0.25)); // BYPASS and MIX reach it
        CHECK(h.bypass);
        CHECK(h.mix == 0.25f);
        CHECK_FALSE(bank.slot(s).bypassed()); // not the processor's own

        bank.setPlugin(s, nullptr);
        CHECK(h.drops == 1);
        apply(bank, s, {}); // Off again
        run(bank, s);
    }
    // FX1 and FX2 in series.
    Scaler a, b;
    a.gain = 0.5f;
    b.gain = 0.25f;
    apply(bank, {fx1, fx2}, pluginSlot());
    bank.setPlugin(fx1, &a);
    bank.setPlugin(fx2, &b);
    CHECK(run(bank, fx1).scaledBy(0.125f));
}

TEST_CASE("fx plugin slots: a replaced hosted effect is dropped; an on-demand PLUGIN instance gets the slot's",
          "[engine][fx][plugin]")
{
    {
        FxSlotBank bank;
        banktest::build(bank);
        apply(bank, kMasterSlot, pluginSlot());
        Scaler a, b;
        bank.setPlugin(kMasterSlot, &a);
        bank.setPlugin(kMasterSlot, &a); // the same: nothing happens
        CHECK(a.drops == 0);
        bank.setPlugin(kMasterSlot, &b);
        CHECK(a.drops == 1);
        CHECK(b.drops == 0);
        CHECK(run(bank, kMasterSlot).scaledBy(0.5f));
        CHECK(a.processed == 0);
        bank.clearPlugins(); // the teardown: nothing is called
        CHECK(b.drops == 0);
        CHECK(bank.plugin(kMasterSlot) == nullptr);
    }
    {
        FxSlotBank bank;
        bank.build(fx::EffectRegistry::builtin(), banktest::kTestFlags, fx::Instances::OnDemand);
        REQUIRE(bank.prepare(44100.0, kN));
        Scaler h;
        bank.setPlugin(kMasterSlot, &h); // before any instance exists
        apply(bank, kMasterSlot, pluginSlot());
        const int t = fx::typeIndexOf(bank.types(fx::SlotKind::Master), "plugin");
        CHECK(bank.slot(kMasterSlot).missing() == t);
        auto inst = bank.slot(kMasterSlot).makeInstance(t);
        REQUIRE(bank.adopt(kMasterSlot, t, inst.release()) == nullptr);
        CHECK(run(bank, kMasterSlot).scaledBy(0.5f));
        CHECK(h.mix == 1.0f);
    }
}

namespace
{
int gReleased = 0;
void countRelease(const void*) noexcept
{
    ++gReleased;
}

std::unique_ptr<engine::Engine> makeEngine()
{
    auto e = std::make_unique<engine::Engine>();
    e->prepare(engine::EngineConfig{});
    return e;
}

void blocks(engine::Engine& e, int n)
{
    std::vector<std::vector<float>> bufs(engine::Engine::kOutputs, std::vector<float>(kN));
    std::array<float*, engine::Engine::kOutputs> out{};
    for (int c = 0; c < engine::Engine::kOutputs; ++c)
        out[static_cast<std::size_t>(c)] = bufs[static_cast<std::size_t>(c)].data();
    for (int k = 0; k < n; ++k)
    {
        engine::AudioIO io;
        io.out = out.data();
        io.numOut = engine::Engine::kOutputs;
        io.frames = kN;
        base::rt::ScopedRealtimeThread rt;
        e.process(io);
    }
}
} // namespace

TEST_CASE("fx plugin slots: per-rack Track FX stay live across scene switches; replaced or uninstalled ones drop on the "
          "audio thread and retire",
          "[engine][fx][plugin][bridge]")
{
    gReleased = 0;
    auto e = makeEngine();
    auto bridge = std::make_unique<engine::bridge::EngineBridge>(*e);
    const int kTrackSlot = engine::fxbank::insertSlot(kTrack, 0);
    Scaler s0, s1, s1b;
    const auto install = [&](int scene, int slot, Scaler* h)
    {
        REQUIRE(bridge->installRaw(engine::bridge::InstallKind::FxPlugin, scene, slot,
                                   static_cast<const engine::fxbank::FxPlugin*>(h),
                                   h != nullptr ? &countRelease : nullptr));
    };
    install(0, kTrackSlot, &s0);
    install(1, kTrackSlot, &s1);
    CHECK(bridge->installRaw(engine::bridge::InstallKind::FxPlugin, 0, engine::fxbank::kFxSlots, nullptr,
                             nullptr)); // out of range: taken and ignored
    blocks(*e, 1);
    CHECK(e->fxPlugin(0, kTrackSlot) == &s0);
    CHECK(e->fxPlugin(1, kTrackSlot) == &s1);
    CHECK(e->fx().plugin(kTrackSlot) == &s0); // focused Rack 0 points to s0
    CHECK(s0.drops == 0);
    CHECK(s1.drops == 0);

    // Multi-Rack concurrent lifecycle: switching scene 0 -> 1 updates focus without dropping s0!
    REQUIRE(bridge->post(engine::bridge::SwitchMsg{engine::bridge::SwitchOp::Request, 1, 0}));
    for (int k = 0; k < 8 && e->currentScene() != 1; ++k)
        blocks(*e, 1);
    REQUIRE(e->currentScene() == 1);
    CHECK(e->fx().plugin(kTrackSlot) == &s1);
    CHECK(s0.drops == 0);

    // Replacing (1, kTrackSlot) drops s1 on the audio thread and retires it.
    install(1, kTrackSlot, &s1b);
    blocks(*e, 1);
    CHECK(s1.drops == 1);
    CHECK(s1.dropThread == std::this_thread::get_id());
    CHECK(e->fx().plugin(kTrackSlot) == &s1b);
    blocks(*e, 4);
    bridge->collect();
    CHECK(gReleased == 1);

    // Uninstalling (1, kTrackSlot) drops s1b on the audio thread and retires it.
    install(1, kTrackSlot, nullptr);
    blocks(*e, 5);
    bridge->collect();
    CHECK(s1b.drops == 1);
    CHECK(gReleased == 2);
    CHECK(e->fx().plugin(kTrackSlot) == nullptr);

    // Project-global Master slot: replacement drops the prior global plugin on the audio thread.
    Scaler m0, m1;
    install(0, kMasterSlot, &m0);
    blocks(*e, 1);
    CHECK(e->fx().plugin(kMasterSlot) == &m0);
    install(0, kMasterSlot, &m1);
    blocks(*e, 1);
    CHECK(m0.drops == 1);
    CHECK(e->fx().plugin(kMasterSlot) == &m1);
    blocks(*e, 4);
    bridge->collect();
    CHECK(gReleased == 3);

    bridge.reset(); // the teardown releases what is held, calling nothing
    CHECK(gReleased == 5);
    CHECK(s0.drops == 0);
    CHECK(m1.drops == 0);
}
