// FxSlotBank 103-slot logical DeviceChain indexing (0..102) and 439-slot sparse physical layout (0..438),
// activeSlotsMask_[3], and FxMeterFeed::runningMask across the 192-bit mask words.
#include "unit/engine/FxBankTestUtil.h"

#include "base/rt/RealtimeContract.h"
#include "fx/EffectRegistry.h"
#include "fx/EffectRegistryOrder.h"
#include "fx/effects/Plugin.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <bit>

using namespace engine::fxbank;

namespace
{
struct CountingEffect final : fx::HostedEffect
{
    float scale = 0.5f;
    int calls = 0;
    void process(const fx::ProcessContext&, float* l, float* r) noexcept override
    {
        ++calls;
        for (int i = 0; i < base::kBlockFrames; ++i)
        {
            l[i] *= scale;
            r[i] *= scale;
        }
    }
    void setMix(float) noexcept override {}
    void setBypass(bool) noexcept override {}
    int latencySamples() const noexcept override { return 0; }
    void drop(const fx::ProcessContext&) noexcept override {}
};
} // namespace

TEST_CASE("fx.bank 103-slot: exact logical & 439 sparse indexing and FxMeterFeed::runningMask across mask words",
          "[engine][fx][device-chain]")
{
    STATIC_REQUIRE(kFxSlots == base::kTotalFxChainSlots);
    STATIC_REQUIRE(kSparseFxSlots == base::kSparseTotalFxChainSlots);
    STATIC_REQUIRE(kFxSlots == 103);
    STATIC_REQUIRE(kSparseFxSlots == 439);
    STATIC_REQUIRE(kSendASlotBase == 96);
    STATIC_REQUIRE(kSendBSlotBase == 98);
    STATIC_REQUIRE(kMasterSlotBase == 100);
    STATIC_REQUIRE(kSparseSendASlotBase == 432);
    STATIC_REQUIRE(kSparseSendBSlotBase == 434);
    STATIC_REQUIRE(kSparseMasterSlotBase == 436);

    STATIC_REQUIRE(insertSlot(0, 0) == 0);
    STATIC_REQUIRE(insertSlot(15, base::kTrackChainMax - 1) == kInsertSlots - 1);
    STATIC_REQUIRE(insertSlot(15, 2) == 47);
    STATIC_REQUIRE(rackSlot(0, 0) == kRackSlotBase);
    STATIC_REQUIRE(rackSlot(15, base::kRackChainMax - 1) == kSendASlotBase - 1);
    STATIC_REQUIRE(rackSlot(15, 2) == 95);
    STATIC_REQUIRE(sendASlot(0) == 96);
    STATIC_REQUIRE(sendASlot(1) == 97);
    STATIC_REQUIRE(sendBSlot(0) == 98);
    STATIC_REQUIRE(sendBSlot(1) == 99);
    STATIC_REQUIRE(sendSlot(0) == sendASlot(0));
    STATIC_REQUIRE(masterSlot(0) == 100);
    STATIC_REQUIRE(masterSlot(base::kMasterChainMax - 1) == kFxSlots - 1);
    STATIC_REQUIRE(masterSlot(2) == 102);

    // Sparse layout
    STATIC_REQUIRE(sparseInsertSlot(0, 0) == 0);
    STATIC_REQUIRE(sparseInsertSlot(127, 2) == 383);
    STATIC_REQUIRE(sparseRackSlot(0, 0) == 384);
    STATIC_REQUIRE(sparseRackSlot(15, 2) == 431);
    STATIC_REQUIRE(sparseSendASlot(0) == 432);
    STATIC_REQUIRE(sparseSendASlot(1) == 433);
    STATIC_REQUIRE(sparseSendBSlot(0) == 434);
    STATIC_REQUIRE(sparseSendBSlot(1) == 435);
    STATIC_REQUIRE(sparseMasterSlot(0) == 436);
    STATIC_REQUIRE(sparseMasterSlot(2) == 438);

    CHECK(FxSlotBank::kindOf(0) == fx::SlotKind::Insert);
    CHECK(FxSlotBank::kindOf(47) == fx::SlotKind::Insert);
    CHECK(FxSlotBank::kindOf(48) == fx::SlotKind::Insert); // rack slots are Insert-kind in this bank API
    CHECK(FxSlotBank::kindOf(95) == fx::SlotKind::Insert);
    CHECK(FxSlotBank::kindOf(96) == fx::SlotKind::Send);
    CHECK(FxSlotBank::kindOf(97) == fx::SlotKind::Send);
    CHECK(FxSlotBank::kindOf(98) == fx::SlotKind::Send);
    CHECK(FxSlotBank::kindOf(99) == fx::SlotKind::Send);
    CHECK(FxSlotBank::kindOf(100) == fx::SlotKind::Master);
    CHECK(FxSlotBank::kindOf(102) == fx::SlotKind::Master);

    FxMeterFeed feed;
    for (int s : {0, 47, 48, 63, 64, 95, 96, 97, 98, 99, 100, 102})
    {
        CHECK_FALSE(feed.isRunning(s));
        feed.setRunning(s, true);
        CHECK(feed.isRunning(s));
        CHECK(((feed.runningMask >> s) & 1u) == 1u);
        feed.setRunning(s, false);
        CHECK_FALSE(feed.isRunning(s));
    }
    feed.setRunning(-1, true);
    feed.setRunning(kFxSlots, true);
    CHECK_FALSE(feed.isRunning(-1));
    CHECK_FALSE(feed.isRunning(kFxSlots));
}

TEST_CASE("fx.bank 103-slot: activeSlotsMask executes only active slots across Track, Rack, Send A/B, and Master",
          "[engine][fx][device-chain]")
{
    FxSlotBank bank;
    banktest::build(bank);

    const int insPlugin = fx::typeIndexOf(bank.types(fx::SlotKind::Insert), "plugin");
    const int sendPlugin = fx::typeIndexOf(bank.types(fx::SlotKind::Send), "plugin");
    const int masterPlugin = fx::typeIndexOf(bank.types(fx::SlotKind::Master), "plugin");
    REQUIRE(insPlugin >= 0);
    REQUIRE(sendPlugin >= 0);
    REQUIRE(masterPlugin >= 0);

    // Slots spanning word 0 and word 1 of the 192-bit mask.
    const int sTrack = insertSlot(1, 1); // 4  (word 0)
    const int sRack = rackSlot(5, 1);    // 48 + 15 + 1 = 64 (word 1)
    const int sSend = sendASlot(1);      // 97 (word 1)
    const int sSendB = sendBSlot(0);     // 98 (word 1)
    const int sMaster = masterSlot(2);   // 102 (word 1)

    CountingEffect effTrack, effRack, effSend, effSendB, effMaster, effUnused;
    effTrack.scale = 0.5f;
    effRack.scale = 0.25f;
    effSend.scale = 0.75f;
    effSendB.scale = 0.625f;
    effMaster.scale = 0.125f;

    bank.setPlugin(sTrack, &effTrack);
    bank.setPlugin(sRack, &effRack);
    bank.setPlugin(sSend, &effSend);
    bank.setPlugin(sSendB, &effSendB);
    bank.setPlugin(sMaster, &effMaster);
    bank.setPlugin(insertSlot(0, 0), &effUnused); // stays Off -> must never execute

    FxSlotState st;
    st.slot[static_cast<std::size_t>(sTrack)].type = static_cast<std::int8_t>(insPlugin);
    st.slot[static_cast<std::size_t>(sRack)].type = static_cast<std::int8_t>(insPlugin);
    st.slot[static_cast<std::size_t>(sSend)].type = static_cast<std::int8_t>(sendPlugin);
    st.slot[static_cast<std::size_t>(sSendB)].type = static_cast<std::int8_t>(sendPlugin);
    st.slot[static_cast<std::size_t>(sMaster)].type = static_cast<std::int8_t>(masterPlugin);
    for (int s : {sTrack, sRack, sSend, sSendB, sMaster})
        st.slot[static_cast<std::size_t>(s)].params[fx::effects::Plugin::kMix] = 1.0f;

    float outIdle = 0.0f;
    float outTrack = 0.0f;
    float outRack = 0.0f;
    float outSend = 0.0f;
    float outSendB = 0.0f;
    float outMaster = 0.0f;
    bool sendRan = false;
    bool sendBRan = false;
    std::array<std::uint64_t, 3> mask{};
    bool anyActive = false;
    bool insert1Idle = true;
    bool insert0Idle = false;
    bool rack5Idle = true;
    bool rack0Idle = false;
    bool sendIdle = true;
    bool sendBIdle = true;
    bool masterIdle = true;

    {
        base::rt::ScopedRealtimeThread rt;
        bank.applyScene(st);
        anyActive = bank.anyActive();
        insert1Idle = bank.insertIdle(1);
        insert0Idle = bank.insertIdle(0);
        rack5Idle = bank.rackIdle(5);
        rack0Idle = bank.rackIdle(0);
        sendIdle = bank.sendIdle();
        sendBIdle = bank.sendBIdle();
        masterIdle = bank.masterIdle();
        mask = bank.activeSlotsMask();

        alignas(16) std::array<float, base::kBlockFrames> l{}, r{};
        for (int blk = 0; blk < 8; ++blk)
        {
            bank.beginBlock(banktest::context(), false);
            l.fill(1.0f);
            r.fill(1.0f);
            bank.processTrackChain(0, l.data(), r.data()); // idle -> no-op
            outIdle = l[0];

            bank.processTrackChain(1, l.data(), r.data());
            outTrack = l[0];

            l.fill(1.0f);
            r.fill(1.0f);
            bank.processRackChain(5, l.data(), r.data());
            outRack = l[0];

            l.fill(1.0f);
            r.fill(1.0f);
            sendRan = bank.processSendChain(l.data(), r.data());
            outSend = l[0];

            l.fill(1.0f);
            r.fill(1.0f);
            sendBRan = bank.processSendChain(1, l.data(), r.data());
            outSendB = l[0];

            l.fill(1.0f);
            r.fill(1.0f);
            bank.processMasterChain(l.data(), r.data());
            outMaster = l[0];
        }
    }

    CHECK(anyActive);
    CHECK_FALSE(insert1Idle);
    CHECK(insert0Idle);
    CHECK_FALSE(rack5Idle);
    CHECK(rack0Idle);
    CHECK_FALSE(sendIdle);
    CHECK_FALSE(sendBIdle);
    CHECK_FALSE(masterIdle);

    const int totalBits = std::popcount(mask[0]) + std::popcount(mask[1]) + std::popcount(mask[2]);
    CHECK(totalBits == 5);
    CHECK(((mask[static_cast<std::size_t>(sTrack >> 6)] >> (sTrack & 63)) & 1u) == 1u);
    CHECK(((mask[static_cast<std::size_t>(sRack >> 6)] >> (sRack & 63)) & 1u) == 1u);
    CHECK(((mask[static_cast<std::size_t>(sSend >> 6)] >> (sSend & 63)) & 1u) == 1u);
    CHECK(((mask[static_cast<std::size_t>(sSendB >> 6)] >> (sSendB & 63)) & 1u) == 1u);
    CHECK(((mask[static_cast<std::size_t>(sMaster >> 6)] >> (sMaster & 63)) & 1u) == 1u);

    CHECK(outIdle == 1.0f);
    CHECK(outTrack == Catch::Approx(0.5f).margin(1e-6));
    CHECK(outRack == Catch::Approx(0.25f).margin(1e-6));
    CHECK(sendRan);
    CHECK(outSend == Catch::Approx(0.75f).margin(1e-6));
    CHECK(sendBRan);
    CHECK(outSendB == Catch::Approx(0.625f).margin(1e-6));
    CHECK(outMaster == Catch::Approx(0.125f).margin(1e-6));

    CHECK(effUnused.calls == 0);
    CHECK(effTrack.calls == 8);
    CHECK(effRack.calls == 8);
    CHECK(effSend.calls == 8);
    CHECK(effSendB.calls == 8);
    CHECK(effMaster.calls == 8);

    FxMeterFeed feed;
    bank.publish(feed);
    CHECK(feed.isRunning(sTrack));
    CHECK(feed.isRunning(sRack));
    CHECK(feed.isRunning(sSend));
    CHECK(feed.isRunning(sSendB));
    CHECK(feed.isRunning(sMaster));
    CHECK_FALSE(feed.isRunning(insertSlot(0, 0)));
    CHECK_FALSE(feed.isRunning(rackSlot(0, 0)));
    CHECK(feed.current[static_cast<std::size_t>(sTrack)] == insPlugin);
    CHECK(feed.current[static_cast<std::size_t>(sRack)] == insPlugin);
    CHECK(feed.current[static_cast<std::size_t>(sSend)] == sendPlugin);
    CHECK(feed.current[static_cast<std::size_t>(sSendB)] == sendPlugin);
    CHECK(feed.current[static_cast<std::size_t>(sMaster)] == masterPlugin);
    CHECK(feed.current[0] == -1);
}
