// PLUGIN (fx/effects/Plugin.h): the stand-in effect an FX slot of type PLUGIN runs. Without a hosted effect an insert
// or MASTER slot passes its input and a SEND slot returns silence; with one, the hosted effect renders the slot's
// output in place and gets the slot's MIX (k5) and BYPASS (option kBypass), also when it arrives after them. The
// descriptor is listed in every slot kind's SELECT FX list.
#include "fx/EffectRegistry.h"
#include "fx/EffectRegistryOrder.h"
#include "fx/FxProcessor.h"
#include "fx/Knobs.h"
#include "fx/effects/Plugin.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <vector>

using fx::effects::Plugin;

namespace
{
constexpr int kN = base::kBlockFrames;

fx::ProcessContext context()
{
    fx::ProcessContext c{44100.0, 120.0, true, 0u, {}, 0};
    c.triggerOffset.fill(-1);
    return c;
}

// A hosted effect that halves the signal and records what the slot told it.
struct Halver final : fx::HostedEffect
{
    float mix = -1.0f;
    bool bypass = false;
    int processed = 0, drops = 0, latency = 0;
    double ppq = -1.0;
    void process(const fx::ProcessContext& ctx, float* l, float* r) noexcept override
    {
        ++processed;
        ppq = ctx.ppqStart;
        for (int i = 0; i < kN; ++i)
        {
            l[i] *= 0.5f;
            r[i] *= 0.5f;
        }
    }
    void setMix(float v) noexcept override { mix = v; }
    void setBypass(bool on) noexcept override { bypass = on; }
    int latencySamples() const noexcept override { return latency; }
    void drop(const fx::ProcessContext&) noexcept override { ++drops; }
};

struct Block
{
    alignas(16) std::array<float, kN> l{}, r{};
    Block()
    {
        for (int i = 0; i < kN; ++i)
        {
            l[static_cast<std::size_t>(i)] = 0.01f * static_cast<float>(i + 1);
            r[static_cast<std::size_t>(i)] = -0.01f * static_cast<float>(i + 1);
        }
    }
};

bool silent(const Block& b)
{
    for (int i = 0; i < kN; ++i)
        if (b.l[static_cast<std::size_t>(i)] != 0.0f || b.r[static_cast<std::size_t>(i)] != 0.0f)
            return false;
    return true;
}

bool listed(fx::SlotKind kind)
{
    for (const auto* d : fx::listFor(fx::EffectRegistry::builtin(), kind))
        if (d->id == "plugin")
            return fx::isPluginEffect(*d);
    return false;
}
} // namespace

TEST_CASE("fx plugin: SELECT FX lists PLUGIN in every slot kind, MIX 100 % by default", "[fx][plugin]")
{
    CHECK(listed(fx::SlotKind::Insert));
    CHECK(listed(fx::SlotKind::Send));
    CHECK(listed(fx::SlotKind::Master));
    const auto* d = fx::EffectRegistry::builtin().find("plugin");
    REQUIRE(d != nullptr);
    CHECK(d->shell.mixLaw == static_cast<std::uint8_t>(fx::MixLaw::WetOnly)); // the hosted effect mixes
    CHECK(d->params[Plugin::kMix] == "fx.plugin.mix");
    for (std::uint8_t bit : {fx::kSlotInsert, fx::kSlotSend, fx::kSlotMaster})
    {
        const auto* set = fx::effectParams("plugin", bit);
        REQUIRE(set != nullptr);
        const auto* mix = fx::paramByK(*set, Plugin::kMix);
        REQUIRE(mix != nullptr);
        CHECK(fx::defaultFor(*mix, bit) == 1.0f);
        char text[16];
        CHECK(std::string_view(text, static_cast<std::size_t>(mix->format(0.37f, text, sizeof text))) == "37 %");
    }
}

TEST_CASE("fx plugin: no hosted effect: inserts and MASTER pass, SEND returns silence", "[fx][plugin]")
{
    Plugin p;
    p.prepare(44100.0, kN);
    p.setParam(Plugin::kMix, 0.5f);
    const Block in;
    Block b;
    p.process(b.l.data(), b.r.data(), context());
    CHECK(b.l == in.l);
    CHECK(b.r == in.r);
    p.setOption(Plugin::kSend, 1);
    p.process(b.l.data(), b.r.data(), context());
    CHECK(silent(b));
    CHECK(p.latencySamples() == 0);

    // Through the slot processors (the shell's fades included).
    for (auto kind : {fx::SlotKind::Insert, fx::SlotKind::Master, fx::SlotKind::Send})
    {
        INFO("kind " << static_cast<int>(kind));
        fx::FxProcessor proc;
        const auto list = fx::listFor(fx::EffectRegistry::builtin(), kind);
        proc.build(kind, list);
        REQUIRE(proc.prepare(44100.0, kN));
        const int t = fx::typeIndexOf(list, "plugin");
        REQUIRE(t >= 0);
        proc.requestType(t);
        proc.setParam(t, Plugin::kMix, 1.0f);
        proc.setOption(t, Plugin::kSend, kind == fx::SlotKind::Send ? 1 : 0);
        Block out;
        for (int k = 0; k < 16; ++k)
        {
            out = Block();
            proc.process(out.l.data(), out.r.data(), context());
        }
        if (kind == fx::SlotKind::Send)
            CHECK(silent(out));
        else
        {
            CHECK(out.l == in.l);
            CHECK(out.r == in.r);
        }
    }
}

TEST_CASE("fx plugin: the hosted effect renders in place and gets MIX, BYPASS and the transport", "[fx][plugin]")
{
    Plugin p;
    p.prepare(44100.0, kN);
    p.setParam(Plugin::kMix, 0.25f); // before the hosted effect arrives
    p.setOption(Plugin::kBypass, 1);
    Halver h;
    h.latency = 32;
    p.setNode(&h);
    CHECK(h.mix == 0.25f);
    CHECK(h.bypass);
    CHECK(p.latencySamples() == 32);
    p.setOption(Plugin::kBypass, 0);
    CHECK_FALSE(h.bypass);
    p.setParam(Plugin::kMix, 2.0f); // clamped
    CHECK(h.mix == 1.0f);
    p.setParam(0, 0.0f); // not MIX: ignored
    CHECK(h.mix == 1.0f);

    auto ctx = context();
    ctx.ppqStart = 12.5;
    Block b;
    const Block in;
    p.process(b.l.data(), b.r.data(), ctx);
    CHECK(h.processed == 1);
    CHECK(h.ppq == 12.5);
    CHECK(b.l[7] == 0.5f * in.l[7]);
    CHECK(b.r[7] == 0.5f * in.r[7]);

    p.setNode(nullptr); // the bank drops the one it replaces, not the effect
    CHECK(h.drops == 0);
    b = Block();
    p.process(b.l.data(), b.r.data(), ctx);
    CHECK(h.processed == 1);
    CHECK(b.l == in.l);
}
