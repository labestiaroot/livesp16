// FxProcessor and FxSlotBank behaviour (spec effect-shell.md FX-023…050, parameters.md FX-056/076…094, README.md
// FX-002…009) with the built-in test effects (GainTest, None; flag "fx.test") and a probe effect, and the model →
// bank translation (FxModel.h). Every block runs under base::rt::ScopedRealtimeThread: an allocation on the audio path
// aborts the test (APP_RT_CHECKS).
#include "unit/engine/FxBankTestUtil.h"

#include "base/rt/RealtimeContract.h"
#include "base/rt/SeqLock.h"
#include "dsp/GainLaw.h"
#include "fx/FxShell.h"
#include "fx/effects/InsertDelay.h"
#include "fx/effects/SendDelay.h"
#include "model/Project.h"

#include <catch_amalgamated.hpp>

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <memory>
#include <string>
#include <string_view>
#include <thread>

using namespace ::fx;
using namespace engine::fxbank;

namespace
{
constexpr int N = base::kBlockFrames;
struct Block
{
    alignas(16) float l[N];
    alignas(16) float r[N];
    void fill(float a, float b)
    {
        for (int i = 0; i < N; ++i)
        {
            l[i] = a * std::sin(0.05f * static_cast<float>(i + 1));
            r[i] = b * std::cos(0.03f * static_cast<float>(i + 1));
        }
    }
};
bool equal(const Block& a, const Block& b)
{
    return std::memcmp(&a, &b, sizeof(Block)) == 0;
}
bool silent(const Block& a)
{
    for (int i = 0; i < N; ++i)
        if (a.l[i] != 0.0f || a.r[i] != 0.0f)
            return false;
    return true;
}
int gainTestType(const FxSlotBank& bank)
{
    return typeIndexOf(bank.types(SlotKind::Insert), "gainTest");
}
int noneType(const FxSlotBank& bank)
{
    return typeIndexOf(bank.types(SlotKind::Insert), "none");
}
} // namespace

TEST_CASE("fx.bank: Off slots are idle and leave the buses as they are (FX-023/043)", "[fx][bank]")
{
    FxSlotBank bank;
    banktest::build(bank);

    Block in, b;
    in.fill(0.5f, -0.4f);
    base::rt::ScopedRealtimeThread rt;
    for (int k = 0; k < 4; ++k)
    {
        b = in;
        CHECK(bank.insertIdle(3));
        bank.processInsert(3, b.l, b.r);
        CHECK(equal(b, in));
        bank.processMaster(b.l, b.r);
        CHECK(equal(b, in));
        CHECK_FALSE(bank.processSend(b.l, b.r)); // Send Off = silent return (the caller skips it)
        CHECK(bank.sendIdle());
    }
    engine::mix::Hooks h;
    bank.fillHooks(h);
    for (auto* p : h.insert)
        CHECK(p == nullptr);
    CHECK(h.sendFx == nullptr);
    CHECK(h.masterFx == nullptr);
}

TEST_CASE("fx.bank: the translator resolves slot, type, internal index and option position", "[fx][bank]")
{
    FxSlotBank bank;
    banktest::build(bank);
    const int gt = gainTestType(bank);
    // a knob: the slot's type keeps its own value (FX-006), at the internal index k
    REQUIRE(banktest::post(bank, "fx2.gainTest.gain", 0.375f, 11));
    CHECK(bank.stored(insertSlot(11, 1), gt, 0) == 0.375f);
    CHECK(bank.stored(insertSlot(11, 0), gt, 0) == 0.0f);
    const int mn = typeIndexOf(bank.types(SlotKind::Master), "none");
    REQUIRE(banktest::post(bank, "master.none.mix", 0.25f));
    CHECK(bank.stored(kMasterSlot, mn, 5) == 0.25f); // None's MIX is k = 5
    // options: the descriptor's position (the Compressor lists lookAhead, type2, type1)
    const auto* comp = EffectRegistry::builtin().find("compressor");
    REQUIRE(comp != nullptr);
    CHECK(optionIndexOf(*comp, "compressor", "lookAhead") == 0);
    CHECK(optionIndexOf(*comp, "compressor", "type2") == 1);
    CHECK(optionIndexOf(*comp, "compressor", "type1") == 2);
    CHECK(optionIndexOf(*comp, "compressor", "sync") == -1);
    CHECK(optionIndexOf(*comp, "compress", "type1") == -1);
    CHECK_FALSE(banktest::post(bank, "fx1.gainTest.nothing", 1.0f));
    CHECK_FALSE(banktest::post(bank, "track.volume", 1.0f));
}

TEST_CASE("fx.model: EffectType ↔ effect id, model slots and a whole scene as bank data", "[fx][bank]")
{
    for (int i = 1; i <= static_cast<int>(model::EffectType::MultiReverb); ++i)
    {
        const auto t = static_cast<model::EffectType>(i);
        INFO("type " << i);
        REQUIRE_FALSE(effectIdOf(t).empty());
        CHECK(effectTypeOf(effectIdOf(t)) == t);
        CHECK(EffectRegistry::builtin().find(effectIdOf(t)) != nullptr); // every model type has an effect
    }
    CHECK(effectIdOf(model::EffectType::Off).empty());
    CHECK(effectTypeOf("gainTest") == model::EffectType::Off);

    FxSlotBank bank;
    banktest::build(bank);
    auto p = std::make_unique<model::Project>();
    p->routing.fxMode = model::FxMode::Master;
    auto& sc = p->scenes[3];
    auto& ins = sc.tracks[5].insertFx[1];
    ins.type = model::EffectType::Compressor;
    ins.params = {0.1, 0.2, 0.3, 0.4, 0.5, 1.5}; // k order; out of range → clamped
    ins.type1 = 1;
    ins.type2 = 2;
    ins.lookAhead = true; // the insert compressor has no look-ahead option
    ins.bypass = true;
    p->sendFx.type = model::EffectType::Compressor;
    p->sendFx.lookAhead = true;
    p->masterFx.type = model::EffectType::InsertDelay; // an insert-only type: Off on the Master
    p->masterFx.bypass = true;
    const auto st = sceneState(*p, 3, bank, kQuirkProfileReference);
    CHECK(st.scene == 3);
    CHECK(st.fxMode == static_cast<std::uint8_t>(FxMode::Master));
    CHECK(st.quirkMask == kQuirkProfileReference);
    const auto& a = st.slot[static_cast<std::size_t>(insertSlot(5, 1))];
    CHECK(a.type == typeIndexOf(bank.types(SlotKind::Insert), "compressor"));
    CHECK(a.bypass == 1);
    CHECK(a.params[0] == 0.1f);
    CHECK(a.params[5] == 1.0f);
    CHECK(a.optionMask == 0b110); // type2 at 1, type1 at 2
    CHECK(a.options[1] == 2);
    CHECK(a.options[2] == 1);
    const auto& snd = st.slot[kSendSlot];
    CHECK(snd.type == typeIndexOf(bank.types(SlotKind::Send), "compressor"));
    CHECK((snd.optionMask & 1u) == 1u);
    CHECK(snd.options[0] == 1);
    CHECK(st.slot[kMasterSlot].type == -1);
    CHECK(st.slot[kMasterSlot].bypass == 1);
    CHECK(st.slot[static_cast<std::size_t>(insertSlot(0, 0))].type == -1);
    // installed: the bank runs what the model says
    {
        base::rt::ScopedRealtimeThread rt;
        bank.applyScene(st);
    }
    CHECK(bank.slot(insertSlot(5, 1)).pending() == a.type);
    CHECK(bank.slot(insertSlot(5, 1)).bypassed());
    CHECK(bank.stored(insertSlot(5, 1), a.type, 3) == 0.4f);
    CHECK(bank.fxMode() == FxMode::Master);
}

TEST_CASE("fx.model: the delays' MODE is the model's type1, their option 1, in every slot kind", "[fx][bank]")
{
    static_assert(InsertDelay::kOptMode == 1 && SendDelay::kOptMode == 1);
    FxSlotBank bank;
    banktest::build(bank);
    struct Case
    {
        SlotKind kind;
        model::EffectType type;
        std::string_view id;
    };
    for (const auto& c : {Case{SlotKind::Insert, model::EffectType::InsertDelay, "delay"},
                          Case{SlotKind::Send, model::EffectType::SendDelay, "delayBus"},
                          Case{SlotKind::Master, model::EffectType::SendDelay, "delayBus"}})
    {
        INFO(c.id << " in slot kind " << static_cast<int>(c.kind));
        const auto* d = EffectRegistry::builtin().find(c.id);
        REQUIRE(d != nullptr);
        CHECK(optionIndexOf(*d, c.id, "sync") == InsertDelay::kOptSync);
        CHECK(optionIndexOf(*d, c.id, "type1") == InsertDelay::kOptMode);
        const auto types = bank.types(c.kind);
        model::EffectSlot s;
        s.type = c.type;
        const auto digital = settingsOf(s, c.kind, types);
        CHECK(digital.type == typeIndexOf(types, c.id));
        CHECK(digital.optionMask == 3u); // SYNC and MODE are both sent, DIGITAL included
        CHECK(digital.options[InsertDelay::kOptMode] == 0);
        s.type1 = 1;
        s.sync = true;
        const auto tape = settingsOf(s, c.kind, types);
        CHECK(tape.options[InsertDelay::kOptMode] == 1);
        CHECK(tape.options[InsertDelay::kOptSync] == 1);
    }
}

TEST_CASE("fx.bank: activation fade-in, sequential type change 3 blocks later, bypass (FX-024/041/044)", "[fx][bank]")
{
    FxSlotBank bank;
    banktest::build(bank);

    const int gt = gainTestType(bank), none = noneType(bank);
    Block in, b;
    in.fill(0.5f, 0.5f);
    const int track = 5;
    banktest::post(bank, "fx1.gainTest.gain", 0.0f, track); // index 0: silence
    banktest::post(bank, "fx1.type", static_cast<float>(gt + 1), track);
    auto& proc = bank.slot(insertSlot(5, 0));
    CHECK(proc.current() == gt); // from Off: current at once
    {
        base::rt::ScopedRealtimeThread rt;
        for (int k = 0; k < 4; ++k)
        {
            b = in;
            bank.processInsert(5, b.l, b.r);
            if (k == 0)
                CHECK(b.l[0] == in.l[0]); // the first ramp sample is the start value: dry
            if (k >= 3)
                CHECK(silent(b)); // after N_shell = 147: wet only, gain 0 (GainLaw index 0)
        }
    }
    CHECK(dsp::GainLaw::gain(0) == 0.0f);
    banktest::post(bank, "fx1.type", static_cast<float>(none + 1), track);
    CHECK(proc.pending() == none);
    int swapBlock = -1;
    {
        base::rt::ScopedRealtimeThread rt;
        for (int k = 0; k < 6; ++k)
        {
            b = in;
            bank.processInsert(5, b.l, b.r);
            if (proc.current() == none && swapBlock < 0)
                swapBlock = k;
        }
    }
    CHECK(swapBlock == 3); // FX-041: the swap happens 3 blocks after the request
    // None at its default Mix 0 (CrossfadeK5, dry 1 wet 0) passes the input; the processed path must be exact
    b = in;
    bank.processInsert(5, b.l, b.r);
    CHECK(equal(b, in));
    // GainTest back (gain still 0, kept per type, FX-006), then bypass: exactly dry after N_mute
    banktest::post(bank, "fx1.type", static_cast<float>(gt + 1), track);
    banktest::post(bank, "fx1.bypass", 1.0f, track);
    base::rt::ScopedRealtimeThread rt;
    for (int k = 0; k < 10; ++k)
    {
        b = in;
        bank.processInsert(5, b.l, b.r);
    }
    CHECK(proc.current() == gt);
    CHECK(bank.stored(insertSlot(5, 0), gt, 0) == 0.0f);
    CHECK(equal(b, in));              // bypassed: the dry input, bit for bit
    CHECK(proc.shell(gt)->running()); // the effect keeps running behind the bypass
}

TEST_CASE("fx.bank: Send Off mutes, Send runs on the bus; FX mode disables the other slot (FX-008/043/047)",
          "[fx][bank]")
{
    FxSlotBank bank;
    banktest::build(bank);

    const int none = typeIndexOf(bank.types(SlotKind::Send), "none");
    banktest::post(bank, "send.none.mix", 1.0f, 0); // wet only = the bus (None is the identity)
    banktest::post(bank, "send.type", static_cast<float>(none + 1), 0);
    banktest::post(bank, "master.type", static_cast<float>(none + 1), 0);
    Block in, b;
    in.fill(0.3f, 0.6f);
    base::rt::ScopedRealtimeThread rt;
    for (int k = 0; k < 8; ++k)
    {
        b = in;
        CHECK(bank.processSend(b.l, b.r));
    }
    CHECK(equal(b, in));
    banktest::post(bank, "fx.mode", 2.0f, 0); // Master mode: the Send FX is disabled
    CHECK(bank.fxMode() == FxMode::Master);
    CHECK(bank.slot(kSendSlot).disabled());
    CHECK_FALSE(bank.slot(kMasterSlot).disabled());
    bool silentFrom147 = true;
    Block b2;
    for (int k = 0; k < 6; ++k)
    {
        b = in;
        b2 = in;
        const bool audible = bank.processSend(b.l, b.r);
        bank.processSendChain(1, b2.l, b2.r);
        if (k >= 3 && audible && ! silent(b))
            silentFrom147 = false;
    }
    CHECK(silentFrom147);
    CHECK(bank.sendAIdle());
    CHECK(bank.sendBIdle());
    CHECK(bank.sendIdle());
    banktest::post(bank, "fx.mode", 1.0f, 0); // Send mode: Master disabled, Send re-activated
    CHECK(bank.slot(kMasterSlot).disabled());
    CHECK_FALSE(bank.slot(kSendSlot).disabled());
    for (int k = 0; k < 8; ++k)
    {
        b = in;
        bank.processSend(b.l, b.r);
    }
    CHECK(equal(b, in));
    CHECK(bank.slot(kSendSlot).shell(none)->running());
    for (int k = 0; k < 4; ++k)
    {
        b = in;
        bank.processMaster(b.l, b.r);
    }
    CHECK(equal(b, in)); // a disabled Master passes the bus bit for bit after its stop fade
    CHECK(bank.masterIdle());
}

TEST_CASE("fx.bank: a bypassed Master passes the main bus dry, a bypassed Send the send bus (FX-046)", "[fx][bank]")
{
    FxSlotBank bank;
    banktest::build(bank);

    const int mt = typeIndexOf(bank.types(SlotKind::Master), "gainTest"),
              st = typeIndexOf(bank.types(SlotKind::Send), "gainTest");
    for (const char* slot : {"master", "send"}) // GainTest at index 0: the effect alone is silence
    {
        banktest::post(bank, std::string(slot) + ".gainTest.gain", 0.0f, 0);
        banktest::post(bank, std::string(slot) + ".type", static_cast<float>((slot[0] == 'm' ? mt : st) + 1));
    }
    Block in, m, s;
    in.fill(0.4f, 0.7f);
    auto blocks = [&](int n)
    {
        base::rt::ScopedRealtimeThread rt;
        for (int k = 0; k < n; ++k)
        {
            m = in;
            s = in;
            bank.processMaster(m.l, m.r);
            CHECK(bank.processSend(s.l, s.r));
        }
    };
    blocks(6);
    CHECK(silent(m));
    CHECK(silent(s));
    banktest::post(bank, "master.bypass", 1.0f, 0);
    banktest::post(bank, "send.bypass", 1.0f, 0);
    CHECK(bank.slot(kMasterSlot).bypassed());
    CHECK(bank.slot(kSendSlot).bypassed());
    blocks(1); // N_mute = 132 > 64: the first block is part of the crossfade, never a step to the dry signal
    CHECK(m.l[0] == 0.0f);
    CHECK(m.l[N - 1] != 0.0f);
    CHECK_FALSE(equal(m, in));
    CHECK(s.l[0] == 0.0f);
    CHECK_FALSE(equal(s, in));
    blocks(3);           // the ramp ends at frame 132: the last block (192…255) is dry
    CHECK(equal(m, in)); // bypassed: the dry bus, bit for bit
    CHECK(equal(s, in));
    CHECK(bank.slot(kMasterSlot).shell(mt)->running()); // the effects keep running behind the bypass
    CHECK(bank.slot(kSendSlot).shell(st)->running());
    banktest::post(bank, "master.bypass", 0.0f, 0);
    banktest::post(bank, "send.bypass", 0.0f, 0);
    blocks(4);
    CHECK(silent(m));
    CHECK(silent(s));
    // An Off Master stays idle once its bypass ramp has settled
    banktest::post(bank, "master.type", 0.0f, 0);
    banktest::post(bank, "master.bypass", 1.0f, 0);
    blocks(8);
    CHECK(equal(m, in));
    CHECK(bank.masterIdle());
}

TEST_CASE("fx.bank: step locks, edits during a lock, type-tagged locks, LFO amount (FX-079…085)", "[fx][bank]")
{
    FxSlotBank bank;
    banktest::build(bank);
    const int gt = gainTestType(bank), none = noneType(bank);
    const int track = 2;
    const int s = insertSlot(2, 1);
    banktest::post(bank, "fx2.type", static_cast<float>(gt + 1), track);
    banktest::post(bank, "fx2.gainTest.gain", 0.25f, track);
    CHECK(bank.effective(s, 0) == 0.25f);
    FxStepLocks lk;
    lk.type[1] = static_cast<std::int8_t>(gt);
    lk.mask[1] = 1u;
    lk.value[1][0] = 0.75f;
    bank.applyStepLocks(2, lk);
    CHECK(bank.effective(s, 0) == 0.75f);
    CHECK(bank.slot(s).shell(gt)->param(0) == 0.75f);
    banktest::post(bank, "fx2.gainTest.gain", 0.5f, track); // FX-081: stored only
    CHECK(bank.stored(s, gt, 0) == 0.5f);
    CHECK(bank.effective(s, 0) == 0.75f);
    bank.applyStepLocks(2, FxStepLocks{}); // next trigger without a lock: back to the stored value (FX-079)
    CHECK(bank.effective(s, 0) == 0.5f);
    CHECK(bank.slot(s).shell(gt)->param(0) == 0.5f);
    FxStepLocks other = lk;
    other.type[1] = static_cast<std::int8_t>(none); // FX-080: a lock of another type does nothing
    bank.applyStepLocks(2, other);
    CHECK(bank.effective(s, 0) == 0.5f);
    bank.setModulation(2, 1, gt, 0, 0.75f); // FX-084: clamp(base + amount)
    CHECK(bank.slot(s).shell(gt)->param(0) == 1.0f);
    bank.setModulation(2, 1, gt, 0, -0.25f);
    CHECK(bank.slot(s).shell(gt)->param(0) == 0.25f);
    bank.setModulation(2, 1, none, 0, 0.5f); // FX-085: another type's destination
    CHECK(bank.slot(s).shell(gt)->param(0) == 0.5f);
}

TEST_CASE("fx.bank: applyScene installs types, parameters, bypass and FX mode (FX-004/045)", "[fx][bank]")
{
    FxSlotBank bank;
    banktest::build(bank);
    const int gt = gainTestType(bank);
    auto st = std::make_unique<FxSlotState>();
    st->scene = 4;
    st->fxMode = 2;
    st->slot[static_cast<std::size_t>(insertSlot(7, 0))].type = static_cast<std::int8_t>(gt);
    st->slot[static_cast<std::size_t>(insertSlot(7, 0))].bypass = 1;
    st->slot[static_cast<std::size_t>(insertSlot(7, 0))].params[0] = 0.3f;
    st->slot[kMasterSlot].type = static_cast<std::int8_t>(typeIndexOf(bank.types(SlotKind::Master), "gainTest"));
    {
        base::rt::ScopedRealtimeThread rt;
        bank.applyScene(*st);
    }
    const auto& p = bank.slot(insertSlot(7, 0));
    CHECK(p.current() == gt);
    CHECK(p.bypassed());
    CHECK(p.shell(gt)->param(0) == 0.3f);
    CHECK(bank.fxMode() == FxMode::Master);
    CHECK(bank.slot(kSendSlot).disabled());
    banktest::post(bank, "fx1.gainTest.gain", 0.6f, 7);
    CHECK(bank.stored(insertSlot(7, 0), gt, 0) == 0.6f);
}

TEST_CASE("fx.bank: MIDI tracks disable both inserts; tails keep a silent track running (FX-002)", "[fx][bank]")
{
    FxSlotBank bank;
    banktest::build(bank);
    const int gt = gainTestType(bank);
    banktest::post(bank, "fx1.type", static_cast<float>(gt + 1), 9);
    auto ctx = bank.beginBlock(banktest::context(), false);
    auto b = std::make_unique<engine::BlockBuffers>();
    b->activeTracks = 0;
    CHECK(bank.claimTailTracks(*b) == (1u << 9)); // FX1 of track 9 is starting: it runs although the source is silent
    engine::mix::Hooks h;
    bank.fillHooks(h);
    CHECK(h.insert[9] != nullptr);
    CHECK(h.insert[8] == nullptr);
    {
        base::rt::ScopedRealtimeThread rt;
        for (int k = 0; k < 4; ++k)
            h.insert[9]->process(b->track[9].l, b->track[9].r);
    }
    ctx = bank.beginBlock(banktest::context(44100.0, 120.0, false, static_cast<std::uint16_t>(1u << 9)), false);
    CHECK(ctx.midiTrackMask == (1u << 9));
    CHECK(bank.slot(insertSlot(9, 0)).disabled());
    CHECK(bank.slot(insertSlot(9, 1)).disabled());
    Block blk;
    blk.fill(0.5f, 0.5f);
    for (int k = 0; k < 4; ++k)
        bank.processInsert(9, blk.l, blk.r);
    CHECK(bank.insertIdle(9));
    bank.beginBlock(banktest::context(), false);
    CHECK_FALSE(bank.slot(insertSlot(9, 0)).disabled());
}

namespace
{
struct ProbeLog
{
    int resets = 0, clears = 0, retriggers = 0, params = 0;
    std::uint32_t quirks = 0;
    float last[6]{};
};
ProbeLog gProbe;

class Probe final : public EffectBase
{
public:
    void prepare(double, int) override {}
    void reset() noexcept override { ++gProbe.resets; }
    void setParam(int k, float v) noexcept override
    {
        ++gProbe.params;
        gProbe.last[k] = v;
    }
    void setOption(int which, int v) noexcept override
    {
        if (which == kClearState && v != 0)
            ++gProbe.clears;
    }
    void process(float* l, float* r, const ProcessContext&) noexcept override
    {
        for (int i = 0; i < N; ++i)
        {
            l[i] *= 2.0f;
            r[i] *= 2.0f;
        }
    }
    void retrigger() noexcept override { ++gProbe.retriggers; }
    void setQuirkProfile(std::uint32_t m) noexcept override { gProbe.quirks = m; }
};
} // namespace

TEST_CASE("fx.shell: activation sends the full parameter set and resets; quirk and clear at activation", "[fx][shell]")
{
    gProbe = {};
    Probe probe;
    FxShell shell;
    alignas(16) float cl[N], cr[N];
    shell.prepare(probe, ShellPolicy{0, static_cast<std::uint8_t>(MixLaw::CrossfadeK5), false, false, false}, 48000.0,
                  SlotKind::Insert, cl, cr);
    CHECK_FALSE(shell.running());
    shell.setParam(5, 0.25f);
    shell.setParam(2, 7.0f); // FX-057: clamped
    CHECK(shell.param(2) == 1.0f);
    CHECK(shell.dry() == 0.75f);
    CHECK(shell.wet() == 0.25f);
    shell.setQuirkProfile(kQuirkProfileReference);
    shell.clearOnNextActivation();
    const int before = gProbe.params;
    shell.activate();
    CHECK(gProbe.params - before == 6); // FX-056
    CHECK(gProbe.resets == 1);
    CHECK(gProbe.clears == 1);
    CHECK(gProbe.quirks == kQuirkProfileReference);
    CHECK(gProbe.last[2] == 1.0f);
    Block b, in;
    in.fill(0.5f, 0.5f);
    for (int k = 0; k < 4; ++k)
    {
        b = in;
        shell.process(b.l, b.r, banktest::context(48000.0));
    }
    for (int i = 0; i < N; ++i) // steady: f32(f32(x·0.75) + f32(2x·0.25))
    {
        const float p = in.l[i] * 0.75f, q = (in.l[i] * 2.0f) * 0.25f;
        CHECK(b.l[i] == p + q);
    }
    shell.stop();
    for (int k = 0; k < 3; ++k) // 160 samples at 48 kHz
    {
        b = in;
        shell.process(b.l, b.r, banktest::context(48000.0));
    }
    CHECK_FALSE(shell.running());
    b = in;
    CHECK_FALSE(shell.process(b.l, b.r, banktest::context(48000.0)));
    CHECK(equal(b, in));
}

TEST_CASE("fx.bank: second STOP fades out, clears the effects and fades back in (FX-036); transport restart (FX-089)",
          "[fx][bank]")
{
    gProbe = {};
    EffectRegistry reg;
    reg.add({.id = "probe",
             .name = "PROBE",
             .slots = kAllSlotKinds,
             .params = {},
             .options = {},
             .visual = {},
             .shell = {0, static_cast<std::uint8_t>(MixLaw::WetOnly), false, false, false},
             .create = &make<Probe>});
    FxSlotBank bank;
    bank.build(reg);
    REQUIRE(bank.prepare(44100.0, N));
    bank.setType(kMasterSlot, 0);      // master.type = probe
    bank.setType(insertSlot(0, 0), 0); // fx1.type of track 0

    Block b, in;
    in.fill(0.5f, 0.5f);
    for (int k = 0; k < 4; ++k)
    {
        b = in;
        bank.processMaster(b.l, b.r);
    }
    CHECK(b.l[10] == in.l[10] * 2.0f);
    bank.beginBlock(banktest::context(44100.0, 120.0, true), true);
    CHECK(gProbe.retriggers == 2); // both running instances (FX-089)
    bank.silenceAndClear();
    bool reachedSilence = false;
    base::rt::ScopedRealtimeThread rt;
    for (int k = 0; k < 8; ++k)
    {
        b = in;
        bank.processMaster(b.l, b.r);
        reachedSilence = reachedSilence || (b.l[63] == 0.0f && b.r[63] == 0.0f);
    }
    CHECK(reachedSilence);
    CHECK(gProbe.clears >= 1);
    CHECK(b.l[10] == in.l[10] * 2.0f); // faded back in
    FxMeterFeed feed;
    bank.setMeteredSlot(kMasterSlot);
    b = in;
    bank.processMaster(b.l, b.r);
    bank.publish(feed);
    CHECK(feed.meteredSlot == kMasterSlot);
    CHECK(feed.outPeak > feed.inPeak);
    CHECK(((feed.runningMask >> kMasterSlot) & 1u) == 1u);
    CHECK(feed.current[kMasterSlot] == 0);
    CHECK(feed.current[kSendSlot] == -1);
}

TEST_CASE("fx.bank: SpectrumTap receives 64-frame mono blocks only when metered slot processes, and switches cleanly "
          "under APP_RT_CHECKS",
          "[fx][bank][spectrum]")
{
    FxSlotBank bank;
    banktest::build(bank);

    const int none = noneType(bank);
    const int s1 = insertSlot(2, 0);
    const int s2 = insertSlot(4, 0);
    bank.setType(s1, none);
    bank.setKnob(s1, none, 5, 1.0f); // wet only (identity)
    bank.setType(s2, none);
    bank.setKnob(s2, none, 5, 1.0f);

    Block b1, b2;
    b1.fill(0.6f, -0.2f);
    b2.fill(-0.3f, 0.7f);
    SpectrumTap::Block tap{};

    // Unmetered (-1): pushes nothing
    bank.setMeteredSlot(-1);
    {
        base::rt::ScopedRealtimeThread rt;
        for (int k = 0; k < 4; ++k)
        {
            Block tmp = b1;
            bank.processTrackChain(2, tmp.l, tmp.r);
        }
    }
    CHECK(bank.spectrumTap().sizeApprox() == 0);
    CHECK_FALSE(bank.spectrumTap().popBlock(tap));

    // Metered on s1 (track 2): receives 0.5 * (L + R) blocks; track 4 does not push
    bank.setMeteredSlot(s1);
    {
        std::thread producer(
            [&]()
            {
                base::rt::ScopedRealtimeThread rt;
                Block tmp4 = b2;
                bank.processTrackChain(4, tmp4.l, tmp4.r);
                CHECK(bank.spectrumTap().sizeApprox() == 0);

                Block tmp2 = b1;
                bank.processTrackChain(2, tmp2.l, tmp2.r);
            });
        producer.join();
    }
    REQUIRE(bank.spectrumTap().popBlock(tap));
    for (int i = 0; i < N; ++i)
        CHECK(tap[static_cast<std::size_t>(i)] == Catch::Approx(0.5f * (b1.l[i] + b1.r[i])).margin(1e-6f));
    CHECK_FALSE(bank.spectrumTap().popBlock(tap));

    // Switch metered slot s1 -> s2 on a new producer thread (verifies SpectrumTap::releaseOwnership() under
    // APP_RT_CHECKS)
    bank.setMeteredSlot(s2);
    {
        std::thread producer2(
            [&]()
            {
                base::rt::ScopedRealtimeThread rt;
                Block tmp2 = b1;
                bank.processTrackChain(2, tmp2.l, tmp2.r);
                CHECK(bank.spectrumTap().sizeApprox() == 0);

                Block tmp4 = b2;
                bank.processTrackChain(4, tmp4.l, tmp4.r);
            });
        producer2.join();
    }
    REQUIRE(bank.spectrumTap().popBlock(tap));
    for (int i = 0; i < N; ++i)
        CHECK(tap[static_cast<std::size_t>(i)] == Catch::Approx(0.5f * (b2.l[i] + b2.r[i])).margin(1e-6f));
    CHECK_FALSE(bank.spectrumTap().popBlock(tap));

    // Back to -1: no further blocks pushed
    bank.setMeteredSlot(-1);
    {
        base::rt::ScopedRealtimeThread rt;
        Block tmp4 = b2;
        bank.processTrackChain(4, tmp4.l, tmp4.r);
    }
    CHECK_FALSE(bank.spectrumTap().popBlock(tap));
}

TEST_CASE("fx.bank: end-to-end SidechainGraph routes Track A key to duck Track B StudioComp", "[fx][bank][sidechain]")
{
    FxSlotBank bank;
    banktest::build(bank);
    SidechainGraph graph;
    graph.clear();
    bank.setSidechainGraph(&graph);

    const int scType = typeIndexOf(bank.types(SlotKind::Insert), "studioComp");
    REQUIRE(scType >= 0);
    const int dstSlot = insertSlot(1, 0); // Track 1 (B), unit 0
    bank.setType(dstSlot, scType);
    bank.setKnob(dstSlot, scType, 0, 0.5f); // threshold = -24 dB
    bank.setKnob(dstSlot, scType, 1, 1.0f); // ratio = 20:1
    bank.setKnob(dstSlot, scType, 2, 0.0f); // attack = 0.1 ms
    bank.setKnob(dstSlot, scType, 3, 0.2f); // release
    bank.setKnob(dstSlot, scType, 4, 0.0f); // 0 dB makeup
    bank.setKnob(dstSlot, scType, 5, 1.0f); // 100% wet
    bank.setSidechain(dstSlot, {model::BusKind::Track, 0, model::SidechainTap::PostFader});
    // PR-E1D-1 dirty coalescing: setSidechain() only marks sidechainDirty_;
    // the graph compiles on flush/beginBlock, so flush before observing edges.
    bank.flushSidechainGraph();
    REQUIRE(graph.hasActiveEdges());
    REQUIRE(graph.hasSubscribedTrackTap(0));
    REQUIRE_FALSE(graph.usesPrevBlock(dstSlot)); // Track 0 -> Track 1 is forward intra-tier (block N)

    auto rmsBlock = [](const Block& b)
    {
        double sum = 0.0;
        for (int i = 0; i < N; ++i)
            sum += static_cast<double>(b.l[i]) * static_cast<double>(b.l[i]);
        return std::sqrt(sum / static_cast<double>(N));
    };

    Block trackA, trackB, quietRef;
    quietRef.fill(0.05f, 0.05f);
    const double quietRms = rmsBlock(quietRef);

    // Phase 1: Track A is silent -> Track B passes unattenuated
    double unduckedRms = 0.0;
    {
        base::rt::ScopedRealtimeThread rt;
        for (int k = 0; k < 6; ++k)
        {
            graph.beginBlock();
            bank.beginBlock(banktest::context(), false);
            std::memset(trackA.l, 0, sizeof(trackA.l));
            std::memset(trackA.r, 0, sizeof(trackA.r));
            graph.publishTrackTap(0, model::SidechainTap::PostFader, trackA.l, trackA.r);
            trackB = quietRef;
            bank.processTrackChain(1, trackB.l, trackB.r);
            graph.endBlock();
            unduckedRms = rmsBlock(trackB);
        }
    }
    CHECK(unduckedRms == Catch::Approx(quietRms).margin(1e-4));

    // Phase 2: Track A plays hot 0.85 signal -> Track B StudioComp ducks Track B output
    double duckedRms = 0.0;
    {
        base::rt::ScopedRealtimeThread rt;
        for (int k = 0; k < 8; ++k)
        {
            graph.beginBlock();
            bank.beginBlock(banktest::context(), false);
            trackA.fill(0.85f, 0.85f);
            graph.publishTrackTap(0, model::SidechainTap::PostFader, trackA.l, trackA.r);
            trackB = quietRef;
            bank.processTrackChain(1, trackB.l, trackB.r);
            graph.endBlock();
            duckedRms = rmsBlock(trackB);
        }
    }
    CHECK(duckedRms < 0.4 * unduckedRms);
}

TEST_CASE("fx.bank.sparse_64_cap_clear_and_rack_gr: 64-chain sparse pool hard cap, #65 rejection, rack tail clear & GR "
          "telemetry",
          "[fx][bank][multirack][MR-03.1][M-MR-05]")
{
    FxSlotBank bank;
    banktest::build(bank);
    const int gt = gainTestType(bank);
    REQUIRE(gt >= 0);

    // Phase 1A: Pure RT-thread sparse chain leasing (0..127) + #129 rejection -> 0 RT allocations.
    int countAfterFull = 0;
    int chainExtra = 0;
    bool setTypeExtraOk = true;
    int chainExtraAfter = 0;
    int countAfterReject = 0;
    {
        base::rt::ScopedRealtimeThread rt;
        for (int r = 0; r < base::kRacks; ++r)
            for (int t = 0; t < 8; ++t)
                static_cast<void>(bank.allocateTrackChain(r, t));
        countAfterFull = bank.allocatedChainCount();

        // Attempt #129 must fail cleanly with 0 RT allocations and without disturbing existing 128 chains.
        chainExtra = bank.allocateTrackChain(15, 15);
        setTypeExtraOk = bank.setTrackType(15, 15, 0, gt);
        chainExtraAfter = bank.trackChainFor(15, 15);
        countAfterReject = bank.allocatedChainCount();
    }
#if APP_RT_CHECKS
    CHECK(base::rt::violationCount() == 0);
#endif
    CHECK(countAfterFull == kMaxTrackChains);
    CHECK(chainExtra == -1);
    CHECK_FALSE(setTypeExtraOk);
    CHECK(chainExtraAfter == -1);
    CHECK(countAfterReject == kMaxTrackChains);

    // Phase 1B: Configure gainTest on chains 0..127 (adopting an OnDemand instance for overflow chain 127),
    // then verify RT processing on chain 0 and chain 127 + #129 setTrackType rejection on RT thread.
    for (int r = 0; r < base::kRacks; ++r)
        for (int t = 0; t < 8; ++t)
            REQUIRE(bank.setTrackType(r, t, 0, gt));

    const int chain0 = bank.trackChainFor(0, 0);
    const int chainLast = bank.trackChainFor(15, 7);
    REQUIRE(chain0 >= 0);
    REQUIRE(chainLast >= 0);
    {
        auto instLast = bank.acquireInstance(insertSlot(0, 0), gt);
        REQUIRE(instLast != nullptr);
        REQUIRE(bank.adoptPhysical(sparseInsertSlot(chainLast, 0), gt, instLast.release()) == nullptr);
    }
    bank.setTrackKnob(0, 0, 0, gt, 0, 0.5f);
    bank.setTrackKnob(15, 7, 0, gt, 0, 0.25f);
    bool setTypeExtraInRt = true;
    Block b0{}, bLast{};
    {
        base::rt::ScopedRealtimeThread rt;
        setTypeExtraInRt = bank.setTrackType(15, 15, 0, gt);
        for (int blk = 0; blk < 4; ++blk)
        {
            bank.beginBlock(banktest::context(), false);
            for (int i = 0; i < N; ++i)
            {
                b0.l[i] = b0.r[i] = 1.0f;
                bLast.l[i] = bLast.r[i] = 1.0f;
            }
            bank.processTrackChain(0, 0, b0.l, b0.r);
            bank.processTrackChain(15, 7, bLast.l, bLast.r);
        }
    }
#if APP_RT_CHECKS
    CHECK(base::rt::violationCount() == 0);
#endif
    CHECK_FALSE(setTypeExtraInRt);
    CHECK(b0.l[N - 1] == Catch::Approx(0.4096f).margin(1e-4f));
    CHECK(bLast.l[N - 1] == Catch::Approx(0.1024f).margin(1e-4f));

    // Releasing one chain drops count to 63 and allows (15, 15) to take the freed chain slot.
    REQUIRE(bank.releaseTrackChain(0, 0));
    CHECK(bank.allocatedChainCount() == kMaxTrackChains - 1);
    CHECK(bank.setTrackType(15, 15, 0, gt));
    CHECK(bank.allocatedChainCount() == kMaxTrackChains);

    // Phase 2: silenceAndClearRack(r) silences muted Rack r tails (rack + track FX) without disturbing active Rack 7.
    const int rev = typeIndexOf(bank.types(SlotKind::Insert), "reverb");
    REQUIRE(rev >= 0);
    bank.setType(rackSlot(2, 0), rev);
    bank.setKnob(rackSlot(2, 0), rev, 0, 0.0f);
    bank.setKnob(rackSlot(2, 0), rev, 2, 0.8f);
    bank.setKnob(rackSlot(2, 0), rev, 5, 1.0f);
    bank.setType(rackSlot(7, 0), rev);
    bank.setKnob(rackSlot(7, 0), rev, 0, 0.0f);
    bank.setKnob(rackSlot(7, 0), rev, 2, 0.8f);
    bank.setKnob(rackSlot(7, 0), rev, 5, 1.0f);
    REQUIRE(bank.setTrackType(2, 0, 0, rev));
    {
        const int r2Chain = bank.trackChainFor(2, 0);
        REQUIRE(r2Chain >= 0);
        const int r2Phys = sparseInsertSlot(r2Chain, 0);
        if (bank.physicalSlot(r2Phys).current() != rev)
        {
            auto instRev = bank.acquireInstance(insertSlot(0, 0), rev);
            REQUIRE(instRev != nullptr);
            REQUIRE(bank.adoptPhysical(r2Phys, rev, instRev.release()) == nullptr);
        }
    }
    bank.setTrackKnob(2, 0, 0, rev, 0, 0.0f);
    bank.setTrackKnob(2, 0, 0, rev, 2, 0.8f);
    bank.setTrackKnob(2, 0, 0, rev, 5, 1.0f);
    bool r2IdleBefore = true;
    bool r2TracksIdleBefore = true;
    bool r7IdleBefore = true;
    bool r2Silenced = false;
    bool r2TrackSilenced = false;
    bool r7StillTail = false;
    bool r7IdleAfter = true;
    {
        base::rt::ScopedRealtimeThread rt;
        Block b2{}, b7{}, t2{};
        for (int k = 0; k < 4; ++k)
        {
            b2.fill(0.8f, 0.8f);
            b7.fill(0.8f, 0.8f);
            t2.fill(0.8f, 0.8f);
            bank.beginBlock(banktest::context(), false);
            bank.processRackChain(2, b2.l, b2.r);
            bank.processRackChain(7, b7.l, b7.r);
            bank.processTrackChain(2, 0, t2.l, t2.r);
        }
        r2IdleBefore = bank.rackIdle(2);
        r2TracksIdleBefore = bank.rackTracksIdle(2);
        r7IdleBefore = bank.rackIdle(7);

        bank.silenceAndClearRack(2);
        for (int k = 0; k < 8; ++k)
        {
            std::memset(&b2, 0, sizeof(b2));
            std::memset(&b7, 0, sizeof(b7));
            std::memset(&t2, 0, sizeof(t2));
            bank.beginBlock(banktest::context(), false);
            bank.processRackChain(2, b2.l, b2.r);
            bank.processRackChain(7, b7.l, b7.r);
            bank.processTrackChain(2, 0, t2.l, t2.r);
            if (silent(b2))
                r2Silenced = true;
            if (silent(t2))
                r2TrackSilenced = true;
            if (! silent(b7))
                r7StillTail = true;
        }
        r7IdleAfter = bank.rackIdle(7);
    }
#if APP_RT_CHECKS
    CHECK(base::rt::violationCount() == 0);
#endif
    REQUIRE_FALSE(r2IdleBefore);
    REQUIRE_FALSE(r2TracksIdleBefore);
    REQUIRE_FALSE(r7IdleBefore);
    CHECK(r2Silenced);
    CHECK(r2TrackSilenced);
    CHECK(r7StillTail);
    CHECK_FALSE(r7IdleAfter);

    // Phase 3: rackGrDb(r) reports active compressor gain reduction (> 0 dB) on Rack 3 and 0 dB on idle Rack 4.
    const int comp = typeIndexOf(bank.types(SlotKind::Insert), "studioComp");
    REQUIRE(comp >= 0);
    bank.setType(rackSlot(3, 0), comp);
    bank.setKnob(rackSlot(3, 0), comp, 0, 0.3f); // low threshold
    bank.setKnob(rackSlot(3, 0), comp, 1, 1.0f); // high ratio
    bank.setKnob(rackSlot(3, 0), comp, 2, 0.0f); // fast attack
    bank.setKnob(rackSlot(3, 0), comp, 5, 1.0f); // 100% wet
    float gr3 = 0.0f;
    float gr4 = -1.0f;
    {
        base::rt::ScopedRealtimeThread rt;
        Block hot{};
        for (int blk = 0; blk < 6; ++blk)
        {
            hot.fill(0.9f, 0.9f);
            bank.beginBlock(banktest::context(), false);
            bank.processRackChain(3, hot.l, hot.r);
        }
        gr3 = bank.rackGrDb(3);
        gr4 = bank.rackGrDb(4);
    }
#if APP_RT_CHECKS
    CHECK(base::rt::violationCount() == 0);
#endif
    CHECK(gr3 > 0.0f);
    CHECK(gr4 == 0.0f);
}

TEST_CASE("fx.bank: BUG-02 concurrent SpectrumTap epoch reset and non-focused rack FxMeterFeed stress",
          "[engine][fx][metering][bug-02]")
{
    FxSlotBank bank;
    banktest::build(bank);

    const int scIdx = typeIndexOf(bank.types(SlotKind::Insert), "studioComp");
    REQUIRE(scIdx >= 0);

    // Configure StudioComp on focused Rack 0 Track 1 and non-focused Rack 3 Track 2.
    const auto setupTrack = [&](int rack, int track)
    {
        REQUIRE(bank.setTrackType(rack, track, 0, scIdx));
        REQUIRE(bank.setTrackKnob(rack, track, 0, scIdx, 0, 0.0f)); // min threshold -> GR active
        REQUIRE(bank.setTrackKnob(rack, track, 0, scIdx, 1, 1.0f)); // max ratio
        REQUIRE(bank.setTrackKnob(rack, track, 0, scIdx, 2, 0.0f)); // fastest attack
        REQUIRE(bank.setTrackKnob(rack, track, 0, scIdx, 4, 0.5f)); // makeup gain
        REQUIRE(bank.setTrackKnob(rack, track, 0, scIdx, 5, 1.0f)); // 100% wet
    };
    setupTrack(0, 1);
    setupTrack(3, 2);

    const int slotR0T1 = insertSlot(1, 0);
    const int slotR3T2 = insertSlot(2, 0);
    const int physR0T1 = bank.insertSlotForRack(0, 1, 0);
    const int physR3T2 = bank.insertSlotForRack(3, 2, 0);
    REQUIRE(physR0T1 >= 0);
    REQUIRE(physR3T2 >= 0);
    REQUIRE(bank.focusedRack() == 0);

    // Phase 1: Deterministic pre-bumpEpoch() block isolation + non-focused rack FxMeterFeed verification.
    {
        base::rt::ScopedRealtimeThread rt;
        bank.setMeteredSlotForRack(0, slotR0T1);
        for (int k = 0; k < 4; ++k)
        {
            Block b0;
            b0.fill(0.04f, 0.04f);
            bank.beginBlock(banktest::context(), false);
            bank.processTrackChain(0, 1, b0.l, b0.r);
        }
        // Switch directly to non-focused Rack 3 Track 2 -> bumps SpectrumTap epoch.
        bank.setMeteredSlotForRack(3, slotR3T2);
        for (int k = 0; k < 2; ++k)
        {
            Block b3;
            b3.fill(0.85f, 0.85f);
            bank.beginBlock(banktest::context(), false);
            bank.processTrackChain(3, 2, b3.l, b3.r);
        }
    }

    FxMeterFeed directFeed{};
    bank.publish(directFeed);
    CHECK(directFeed.meteredSlot == slotR3T2);
    CHECK(directFeed.meteredPhysical == physR3T2);
    CHECK(directFeed.meteredRack == 3);
    CHECK(directFeed.inPeak > 0.5f);
    CHECK(directFeed.outPeak > 0.05f);
    CHECK(directFeed.telemetry[0] > 0.0f);
    CHECK(directFeed.telemetry[1] > 0.0f);

    // Only the 2 post-bumpEpoch() blocks from Rack 3 Track 2 may pop; all 4 pre-switch Rack 0 blocks are discarded.
    SpectrumTap::Block popped{};
    int poppedCount = 0;
    while (bank.spectrumTap().popBlock(popped))
    {
        ++poppedCount;
        float blkPeak = 0.0f;
        for (float s : popped)
        {
            REQUIRE(std::isfinite(s));
            blkPeak = std::max(blkPeak, std::fabs(s));
        }
        CHECK(blkPeak > 0.05f); // pre-switch quiet Rack 0 (<= 0.04f) never leaked
    }
    CHECK(poppedCount == 2);

    // Phase 2: Concurrent std::thread SPSC stress (writer switches focused/non-focused racks rapidly; reader pops).
    base::rt::SeqLock<FxMeterFeed> feedLock{};
    std::atomic<bool> readerReady{false};
    std::atomic<bool> writerDone{false};
    std::atomic<int> badSamples{0};
    std::atomic<int> badFeeds{0};
    std::atomic<int> seenRack0{0};
    std::atomic<int> seenRack3{0};
    std::atomic<std::uint64_t> totalPopped{0};

    std::thread reader(
        [&]()
        {
            SpectrumTap::Block tapBlk{};
            const auto checkTap = [&]()
            {
                while (bank.spectrumTap().popBlock(tapBlk))
                {
                    totalPopped.fetch_add(1, std::memory_order_relaxed);
                    for (float s : tapBlk)
                        if (! std::isfinite(s) || std::fabs(s) > 4.0f)
                            badSamples.fetch_add(1, std::memory_order_relaxed);
                }
            };
            const auto checkFeed = [&]()
            {
                const FxMeterFeed f = feedLock.load();
                if (! std::isfinite(f.inPeak) || ! std::isfinite(f.outPeak) || ! std::isfinite(f.telemetry[0]) ||
                    ! std::isfinite(f.telemetry[1]))
                {
                    badFeeds.fetch_add(1, std::memory_order_relaxed);
                    return;
                }
                if (f.meteredRack == 0 && f.meteredSlot == slotR0T1 && f.meteredPhysical == physR0T1 &&
                    f.inPeak > 0.05f && f.outPeak > 0.01f && f.telemetry[0] > 0.0f)
                    seenRack0.fetch_add(1, std::memory_order_relaxed);
                else if (f.meteredRack == 3 && f.meteredSlot == slotR3T2 && f.meteredPhysical == physR3T2 &&
                         f.inPeak > 0.1f && f.outPeak > 0.01f && f.telemetry[0] > 0.0f)
                    seenRack3.fetch_add(1, std::memory_order_relaxed);
                else if (f.meteredSlot != -1 &&
                         ! ((f.meteredRack == 0 && f.meteredSlot == slotR0T1 && f.meteredPhysical == physR0T1) ||
                            (f.meteredRack == 3 && f.meteredSlot == slotR3T2 && f.meteredPhysical == physR3T2)))
                    badFeeds.fetch_add(1, std::memory_order_relaxed);
            };

            readerReady.store(true, std::memory_order_release);
            while (! writerDone.load(std::memory_order_acquire))
            {
                checkTap();
                checkFeed();
            }
            checkTap();
            checkFeed();
        });

    std::thread writer(
        [&]()
        {
            base::rt::ScopedRealtimeThread rt;
            while (! readerReady.load(std::memory_order_acquire))
                std::this_thread::yield();
            for (int blk = 0; blk < 600; ++blk)
            {
                for (int w = 0; w < 200 && bank.spectrumTap().sizeApprox() >= SpectrumTap::kCapacity / 2; ++w)
                    std::this_thread::sleep_for(std::chrono::microseconds(50));
                if ((blk % 6) == 0)
                {
                    const bool useRack3 = ((blk / 6) % 2) == 1;
                    bank.setMeteredSlotForRack(useRack3 ? 3 : 0, useRack3 ? slotR3T2 : slotR0T1);
                }
                Block b0, b3;
                b0.fill(0.25f, 0.25f);
                b3.fill(0.85f, 0.85f);
                bank.beginBlock(banktest::context(), false);
                bank.processTrackChain(0, 1, b0.l, b0.r);
                bank.processTrackChain(3, 2, b3.l, b3.r);

                FxMeterFeed localFeed{};
                bank.publish(localFeed);
                feedLock.store(localFeed);
                if ((blk % 12) == 5 && seenRack0.load(std::memory_order_relaxed) == 0)
                {
                    for (int w = 0; w < 200 && seenRack0.load(std::memory_order_relaxed) == 0; ++w)
                        std::this_thread::sleep_for(std::chrono::microseconds(50));
                }
                else if ((blk % 12) == 11 && seenRack3.load(std::memory_order_relaxed) == 0)
                {
                    for (int w = 0; w < 200 && seenRack3.load(std::memory_order_relaxed) == 0; ++w)
                        std::this_thread::sleep_for(std::chrono::microseconds(50));
                }
                if ((blk % 24) == 0)
                    std::this_thread::yield();
            }
            for (int w = 0; w < 200 && totalPopped.load(std::memory_order_relaxed) == 0; ++w)
                std::this_thread::sleep_for(std::chrono::microseconds(50));
            writerDone.store(true, std::memory_order_release);
        });

    writer.join();
    reader.join();

    CHECK(badSamples.load() == 0);
    CHECK(badFeeds.load() == 0);
    CHECK(totalPopped.load() > 0);
    CHECK(seenRack0.load() > 0);
    CHECK(seenRack3.load() > 0);

    // Phase 3: Standalone SpectrumTap concurrent epoch-tag fence under pushStereoBlock() + bumpEpoch().
    SpectrumTap tap;
    std::atomic<bool> tapReaderReady{false};
    std::atomic<bool> tapDone{false};
    std::atomic<int> tapBad{0};
    std::atomic<std::uint64_t> tapPopped{0};
    std::thread tapReader(
        [&]()
        {
            SpectrumTap::Block blk{};
            tapReaderReady.store(true, std::memory_order_release);
            while (! tapDone.load(std::memory_order_acquire))
            {
                while (tap.popBlock(blk))
                {
                    tapPopped.fetch_add(1, std::memory_order_relaxed);
                    for (float s : blk)
                        if (! std::isfinite(s) || std::fabs(s) > 1.0f)
                            tapBad.fetch_add(1, std::memory_order_relaxed);
                }
            }
            while (tap.popBlock(blk))
            {
                tapPopped.fetch_add(1, std::memory_order_relaxed);
                for (float s : blk)
                    if (! std::isfinite(s) || std::fabs(s) > 1.0f)
                        tapBad.fetch_add(1, std::memory_order_relaxed);
            }
        });
    std::thread tapWriter(
        [&]()
        {
            while (! tapReaderReady.load(std::memory_order_acquire))
                std::this_thread::yield();
            std::array<float, base::kBlockFrames> l{}, r{};
            for (int i = 0; i < 400; ++i)
            {
                for (int w = 0; w < 200 && tap.sizeApprox() >= SpectrumTap::kCapacity / 2; ++w)
                    std::this_thread::sleep_for(std::chrono::microseconds(50));
                if ((i % 5) == 0)
                    tap.bumpEpoch();
                const float val = 0.001f * static_cast<float>((i % 50) + 1);
                l.fill(val);
                r.fill(val);
                tap.pushStereoBlock(l.data(), r.data());
                if ((i % 20) == 19)
                    std::this_thread::sleep_for(std::chrono::microseconds(50));
            }
            for (int w = 0; w < 200 && tapPopped.load(std::memory_order_relaxed) == 0; ++w)
                std::this_thread::sleep_for(std::chrono::microseconds(50));
            tapDone.store(true, std::memory_order_release);
        });
    tapWriter.join();
    tapReader.join();

    CHECK(tapBad.load() == 0);
    CHECK(tapPopped.load() > 0);
}
