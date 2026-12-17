// PR-B2-2 Pass 1 hardening (AFS): deferred ping across Dip/Xfade, offline fail + pending
// cancel, keepAliveMaster / keepAliveMask / keepAliveRacksMask across owner switches,
// RED-01 signed correlation and prepare() finite-sample-rate guard. All assertions are
// behavioural (compiled symbols, no source-string checks). Real-time paths run under
// base::rt::ScopedRealtimeThread with results captured in RT and asserted outside.
#include "base/rt/RealtimeContract.h"
#include "engine/afs/AnalogFilterSlot.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <cmath>
#include <cstdint>
#include <limits>

using engine::afs::AnalogFilterSlot;
using engine::afs::ExternalLoop;

namespace
{
constexpr int kDelayFrames = 200;
constexpr std::size_t kRingFrames = 8192;

void fillZero(float* p, int n) noexcept
{
    for (int i = 0; i < n; ++i)
        p[static_cast<std::size_t>(i)] = 0.0f;
}

// Outside RT: fill ret[] from the send-history ring delayed by kDelayFrames.
void fillRetFromRing(const std::array<float, kRingFrames>& ring, int totalSent, float* ret) noexcept
{
    for (int i = 0; i < engine::kBlockFrames; ++i)
    {
        const int srcFrame = totalSent + i - kDelayFrames;
        if (srcFrame < 0)
            ret[static_cast<std::size_t>(i)] = 0.0f;
        else
            ret[static_cast<std::size_t>(i)] =
                ring[static_cast<std::size_t>(srcFrame) % kRingFrames];
    }
}

void pushSendToRing(std::array<float, kRingFrames>& ring, int& writePos, const float* send) noexcept
{
    for (int i = 0; i < engine::kBlockFrames; ++i)
        ring[static_cast<std::size_t>(writePos + i) % kRingFrames] = send[static_cast<std::size_t>(i)];
    writePos = (writePos + engine::kBlockFrames) % static_cast<int>(kRingFrames);
}
} // namespace

TEST_CASE("b2.afs.deferred_ping_during_dip_defers_and_auto_fires", "[b2][afs]")
{
    [[maybe_unused]] const std::size_t violationsBefore = base::rt::violationCount();
    AnalogFilterSlot slot;
    slot.prepare(44100.0);
    slot.setLoopLatencyFrames(0);

    alignas(16) std::array<float, engine::kBlockFrames> retL {}, retR {};
    alignas(16) std::array<float, engine::kBlockFrames> ioL {}, ioR {};
    fillZero(retL.data(), engine::kBlockFrames);
    fillZero(retR.data(), engine::kBlockFrames);
    fillZero(ioL.data(), engine::kBlockFrames);
    fillZero(ioR.data(), engine::kBlockFrames);

    // Establish ports, then ACTIVE Master (dips, then settles to looping).
    {
        base::rt::ScopedRealtimeThread rt;
        slot.beginBlock(true, retL.data(), retR.data());
        slot.endBlock();
        slot.setConfig({.active = true, .track = -1});
    }
    for (int b = 0; b < 8; ++b)
    {
        base::rt::ScopedRealtimeThread rt;
        slot.beginBlock(true, retL.data(), retR.data());
        slot.processAt(engine::afs::Route::Master, 0, -1, ioL.data(), ioR.data());
        slot.endBlock();
    }
    CHECK(slot.looping());
    CHECK_FALSE(slot.dipping());
    CHECK_FALSE(slot.pingPending());

    // Start an AFS-006 dip (Master -> Track) and ping while it is in flight.
    {
        base::rt::ScopedRealtimeThread rt;
        slot.setConfig({.active = true, .track = 2, .postFx = true});
    }
    bool pendingAfterPing = false;
    bool pingingAfterPing = true;
    int latencyAfterPing = -99;
    std::uint32_t pingsAfterPing = 99u;
    {
        base::rt::ScopedRealtimeThread rt;
        slot.ping();
        pendingAfterPing = slot.pingPending();
        pingingAfterPing = slot.loop().pinging();
        latencyAfterPing = slot.measuredLatency();
        pingsAfterPing = slot.loop().pingCount();
    }
    CHECK(pendingAfterPing);
    CHECK_FALSE(pingingAfterPing);
    CHECK(latencyAfterPing == 0);
    CHECK(pingsAfterPing == 0u);

    // Drive the dip to completion with a delayed-send echo so the auto-fired ping
    // can complete cleanly. Call both Master and Track points: exactly one matches
    // cur_ per block, so the loop advances once per block.
    std::array<float, kRingFrames> ringL {}, ringL2 {};
    std::array<float, kRingFrames> ringR {}, ringR2 {};
    (void) ringL2;
    (void) ringR2;
    ringL.fill(0.0f);
    ringR.fill(0.0f);
    int writePos = 0;
    int totalSent = 0;
    bool sawAutoFire = false;
    for (int b = 0; b < 12; ++b)
    {
        fillRetFromRing(ringL, totalSent, retL.data());
        fillRetFromRing(ringR, totalSent, retR.data());
        bool pending = false;
        bool pinging = false;
        {
            base::rt::ScopedRealtimeThread rt;
            slot.beginBlock(true, retL.data(), retR.data());
            slot.processAt(engine::afs::Route::Master, 0, -1, ioL.data(), ioR.data());
            slot.processAt(engine::afs::Route::TrackPostFx, 0, 2, ioL.data(), ioR.data());
            slot.endBlock();
            pending = slot.pingPending();
            pinging = slot.loop().pinging();
        }
        pushSendToRing(ringL, writePos, slot.loop().sendL());
        pushSendToRing(ringR, writePos, slot.loop().sendR());
        totalSent += engine::kBlockFrames;
        if (! pending && pinging)
        {
            sawAutoFire = true;
            break;
        }
    }
    CHECK(sawAutoFire);
    CHECK_FALSE(slot.pingPending());
    CHECK(slot.loop().pinging());

    // Run the auto-fired measurement to completion (Flush + Capture + Analyse).
    bool completed = false;
    int finalLatency = -99;
    for (int b = 0; b < 200 && ! completed; ++b)
    {
        fillRetFromRing(ringL, totalSent, retL.data());
        fillRetFromRing(ringR, totalSent, retR.data());
        bool pinging = true;
        std::uint32_t pings = 0u;
        int latency = -99;
        {
            base::rt::ScopedRealtimeThread rt;
            slot.beginBlock(true, retL.data(), retR.data());
            slot.processAt(engine::afs::Route::TrackPostFx, 0, 2, ioL.data(), ioR.data());
            slot.endBlock();
            pinging = slot.loop().pinging();
            pings = slot.loop().pingCount();
            latency = slot.measuredLatency();
        }
        pushSendToRing(ringL, writePos, slot.loop().sendL());
        pushSendToRing(ringR, writePos, slot.loop().sendR());
        totalSent += engine::kBlockFrames;
        if (! pinging && pings == 1u)
        {
            completed = true;
            finalLatency = latency;
        }
    }
    CHECK(completed);
    CHECK(finalLatency >= 0);
    CHECK(slot.loop().pingCount() == 1u);
    CHECK_FALSE(slot.pingPending());
    CHECK_FALSE(slot.loop().pinging());
#if APP_RT_CHECKS
    CHECK(base::rt::violationCount() == violationsBefore);
#endif
}

TEST_CASE("b2.afs.deferred_ping_during_xfade_defers_and_auto_fires", "[b2][afs]")
{
    [[maybe_unused]] const std::size_t violationsBefore = base::rt::violationCount();
    AnalogFilterSlot slot;
    slot.prepare(44100.0);
    slot.setLoopLatencyFrames(804);

    alignas(16) std::array<float, engine::kBlockFrames> retL {}, retR {};
    alignas(16) std::array<float, engine::kBlockFrames> ioL {}, ioR {};
    retL.fill(0.1f);
    retR.fill(0.1f);
    fillZero(ioL.data(), engine::kBlockFrames);
    fillZero(ioR.data(), engine::kBlockFrames);

    {
        base::rt::ScopedRealtimeThread rt;
        slot.beginBlock(true, retL.data(), retR.data());
        slot.endBlock();
    }
    CHECK_FALSE(slot.looping());

    // Reach steady ON (Prime 16 + In 4) so cur_ is looping Master.
    {
        base::rt::ScopedRealtimeThread rt;
        slot.setConfig({.active = true, .track = -1});
    }
    for (int b = 0; b < 25; ++b)
    {
        base::rt::ScopedRealtimeThread rt;
        slot.beginBlock(true, retL.data(), retR.data());
        slot.processAt(engine::afs::Route::Master, 0, -1, ioL.data(), ioR.data());
        slot.endBlock();
    }
    CHECK(slot.looping());
    CHECK_FALSE(slot.crossfading());
    CHECK_FALSE(slot.pingPending());

    // ON -> OFF starts CrossfadeOut with cur_ still looping: ping must defer.
    {
        base::rt::ScopedRealtimeThread rt;
        slot.setConfig({.active = false, .track = -1});
    }
    CHECK(slot.crossfading());
    CHECK_FALSE(slot.priming());
    bool pendingOut = false;
    bool pingingOut = true;
    int latencyOut = -99;
    {
        base::rt::ScopedRealtimeThread rt;
        slot.ping();
        pendingOut = slot.pingPending();
        pingingOut = slot.loop().pinging();
        latencyOut = slot.measuredLatency();
    }
    CHECK(pendingOut);
    CHECK_FALSE(pingingOut);
    CHECK(latencyOut == 0);

    // Reverse OFF -> ON mid-Out (Prime with cur_ still ON looping): the pending
    // ping must survive the reversal and auto-fire once Prime + In settles to ON.
    {
        base::rt::ScopedRealtimeThread rt;
        slot.beginBlock(true, retL.data(), retR.data());
        slot.processAt(engine::afs::Route::Master, 0, -1, ioL.data(), ioR.data());
        slot.endBlock();
        slot.setConfig({.active = true, .track = -1});
    }
    CHECK(slot.crossfading());
    CHECK(slot.pingPending());

    // Settle Prime (16) + In (4) with an echo ring; the pending ping must auto-fire
    // on the first clean settled block.
    std::array<float, kRingFrames> ringL {}, ringR {};
    ringL.fill(0.0f);
    ringR.fill(0.0f);
    int writePos = 0;
    int totalSent = 0;
    bool sawAutoFire = false;
    for (int b = 0; b < 30; ++b)
    {
        fillRetFromRing(ringL, totalSent, retL.data());
        fillRetFromRing(ringR, totalSent, retR.data());
        bool pending = true;
        bool pinging = false;
        {
            base::rt::ScopedRealtimeThread rt;
            slot.beginBlock(true, retL.data(), retR.data());
            slot.processAt(engine::afs::Route::Master, 0, -1, ioL.data(), ioR.data());
            slot.endBlock();
            pending = slot.pingPending();
            pinging = slot.loop().pinging();
        }
        pushSendToRing(ringL, writePos, slot.loop().sendL());
        pushSendToRing(ringR, writePos, slot.loop().sendR());
        totalSent += engine::kBlockFrames;
        if (! pending && pinging)
        {
            sawAutoFire = true;
            break;
        }
    }
    CHECK(sawAutoFire);
    CHECK_FALSE(slot.pingPending());
    CHECK(slot.loop().pinging());

    bool completed = false;
    int finalLatency = -99;
    for (int b = 0; b < 200 && ! completed; ++b)
    {
        fillRetFromRing(ringL, totalSent, retL.data());
        fillRetFromRing(ringR, totalSent, retR.data());
        bool pinging = true;
        std::uint32_t pings = 0u;
        int latency = -99;
        {
            base::rt::ScopedRealtimeThread rt;
            slot.beginBlock(true, retL.data(), retR.data());
            slot.processAt(engine::afs::Route::Master, 0, -1, ioL.data(), ioR.data());
            slot.endBlock();
            pinging = slot.loop().pinging();
            pings = slot.loop().pingCount();
            latency = slot.measuredLatency();
        }
        pushSendToRing(ringL, writePos, slot.loop().sendL());
        pushSendToRing(ringR, writePos, slot.loop().sendR());
        totalSent += engine::kBlockFrames;
        if (! pinging && pings == 1u)
        {
            completed = true;
            finalLatency = latency;
        }
    }
    CHECK(completed);
    CHECK(finalLatency >= 0);
    CHECK(slot.loop().pingCount() == 1u);
#if APP_RT_CHECKS
    CHECK(base::rt::violationCount() == violationsBefore);
#endif
}

TEST_CASE("b2.afs.offline_ping_fails_and_pending_cancelled", "[b2][afs]")
{
    [[maybe_unused]] const std::size_t violationsBefore = base::rt::violationCount();
    // Offline: never looping (no ports, inactive) -> immediate clean failure.
    AnalogFilterSlot off;
    off.prepare(44100.0);
    bool offPending = true;
    int offLatency = 0;
    std::uint32_t offPings = 0u;
    bool offPinging = true;
    {
        base::rt::ScopedRealtimeThread rt;
        off.ping();
        offPending = off.pingPending();
        offLatency = off.measuredLatency();
        offPings = off.loop().pingCount();
        offPinging = off.loop().pinging();
    }
    CHECK_FALSE(offPending);
    CHECK(offLatency == -1);
    CHECK(offPings == 1u);
    CHECK_FALSE(offPinging);
    CHECK_FALSE(off.looping());

    // Pending cancel: loop Master, dip to Track, defer, then clear the loop.
    AnalogFilterSlot slot;
    slot.prepare(44100.0);
    slot.setLoopLatencyFrames(0);
    alignas(16) std::array<float, engine::kBlockFrames> retL {}, retR {};
    alignas(16) std::array<float, engine::kBlockFrames> ioL {}, ioR {};
    retL.fill(0.1f);
    retR.fill(0.1f);
    fillZero(ioL.data(), engine::kBlockFrames);
    fillZero(ioR.data(), engine::kBlockFrames);
    {
        base::rt::ScopedRealtimeThread rt;
        slot.beginBlock(true, retL.data(), retR.data());
        slot.endBlock();
        slot.setConfig({.active = true, .track = -1});
    }
    for (int b = 0; b < 8; ++b)
    {
        base::rt::ScopedRealtimeThread rt;
        slot.beginBlock(true, retL.data(), retR.data());
        slot.processAt(engine::afs::Route::Master, 0, -1, ioL.data(), ioR.data());
        slot.endBlock();
    }
    CHECK(slot.looping());
    {
        base::rt::ScopedRealtimeThread rt;
        slot.setConfig({.active = true, .track = 2, .postFx = true});
    }
    {
        base::rt::ScopedRealtimeThread rt;
        slot.ping();
    }
    CHECK(slot.pingPending());

    // Disable the target and remove both ports while pending is in flight.
    {
        base::rt::ScopedRealtimeThread rt;
        slot.setConfig({.active = false, .track = 2, .postFx = true});
    }
    bool sawFail = false;
    int failLatency = 0;
    for (int b = 0; b < 12; ++b)
    {
        bool pending = true;
        bool pinging = true;
        int latency = 0;
        std::uint32_t pings = 0u;
        {
            base::rt::ScopedRealtimeThread rt;
            slot.beginBlock(false, nullptr, nullptr);
            slot.endBlock();
            pending = slot.pingPending();
            pinging = slot.loop().pinging();
            latency = slot.measuredLatency();
            pings = slot.loop().pingCount();
        }
        if (! pending && ! pinging && latency == -1 && pings == 1u)
        {
            sawFail = true;
            failLatency = latency;
            break;
        }
    }
    CHECK(sawFail);
    CHECK(failLatency == -1);
    CHECK_FALSE(slot.pingPending());
    CHECK_FALSE(slot.loop().pinging());
    CHECK(slot.measuredLatency() == -1);
    CHECK(slot.loop().pingCount() == 1u);
#if APP_RT_CHECKS
    CHECK(base::rt::violationCount() == violationsBefore);
#endif
}

TEST_CASE("b2.afs.keepalive_master_and_rack_masks_across_owner_switches", "[b2][afs]")
{
    [[maybe_unused]] const std::size_t violationsBefore = base::rt::violationCount();
    AnalogFilterSlot slot;
    slot.prepare(44100.0);
    slot.setLoopLatencyFrames(0);
    alignas(16) std::array<float, engine::kBlockFrames> retL {}, retR {};
    alignas(16) std::array<float, engine::kBlockFrames> ioL {}, ioR {};
    retL.fill(0.1f);
    retR.fill(0.1f);
    fillZero(ioL.data(), engine::kBlockFrames);
    fillZero(ioR.data(), engine::kBlockFrames);

    // Off (Master inactive): nothing kept awake.
    {
        base::rt::ScopedRealtimeThread rt;
        slot.beginBlock(true, retL.data(), retR.data());
        slot.endBlock();
    }
    CHECK_FALSE(slot.keepAliveMaster());
    CHECK(slot.keepAliveMask(0) == 0u);
    CHECK(slot.keepAliveMask(4) == 0u);
    CHECK(slot.keepAliveRacksMask() == 0u);
    CHECK(slot.keepAliveMask(-1) == 0u);
    CHECK(slot.keepAliveMask(99) == 0u);

    // Master ACTIVE looping: Master bus kept awake, no rack bits.
    {
        base::rt::ScopedRealtimeThread rt;
        slot.setConfig({.active = true, .track = -1});
    }
    for (int b = 0; b < 8; ++b)
    {
        base::rt::ScopedRealtimeThread rt;
        slot.beginBlock(true, retL.data(), retR.data());
        slot.endBlock();
    }
    CHECK(slot.looping());
    CHECK(slot.keepAliveMaster());
    CHECK(slot.keepAliveRacksMask() == 0u);
    CHECK(slot.keepAliveMask(0) == 0u);

    // Master -> Track(0,2): dip keeps both Master and Track(0,2) awake.
    {
        base::rt::ScopedRealtimeThread rt;
        slot.setConfig({.active = true, .track = 2, .postFx = true});
    }
    {
        base::rt::ScopedRealtimeThread rt;
        slot.beginBlock(true, retL.data(), retR.data());
        slot.endBlock();
    }
    CHECK(slot.dipActive());
    CHECK(slot.keepAliveMaster());
    CHECK((slot.keepAliveMask(0) & static_cast<std::uint16_t>(1u << 2)) != 0u);
    CHECK((slot.keepAliveRacksMask() & static_cast<std::uint16_t>(1u << 0)) != 0u);
    for (int b = 0; b < 8; ++b)
    {
        base::rt::ScopedRealtimeThread rt;
        slot.beginBlock(true, retL.data(), retR.data());
        slot.endBlock();
    }
    CHECK(slot.looping());
    CHECK_FALSE(slot.keepAliveMaster());
    CHECK(slot.keepAliveMask(0) == static_cast<std::uint16_t>(1u << 2));
    CHECK(slot.keepAliveMask(6) == 0u);
    CHECK(slot.keepAliveRacksMask() == static_cast<std::uint16_t>(1u << 0));

    // Track(0,2) -> Rack(1): dip keeps rack 0 (via track path) and rack 1 awake.
    {
        base::rt::ScopedRealtimeThread rt;
        slot.setTarget(model::AfsTargetKind::Rack, 1, -1, true, true);
    }
    {
        base::rt::ScopedRealtimeThread rt;
        slot.beginBlock(true, retL.data(), retR.data());
        slot.endBlock();
    }
    CHECK(slot.dipActive());
    CHECK((slot.keepAliveRacksMask() & static_cast<std::uint16_t>(1u << 0)) != 0u);
    CHECK((slot.keepAliveRacksMask() & static_cast<std::uint16_t>(1u << 1)) != 0u);
    for (int b = 0; b < 8; ++b)
    {
        base::rt::ScopedRealtimeThread rt;
        slot.beginBlock(true, retL.data(), retR.data());
        slot.endBlock();
    }
    CHECK(slot.looping());
    CHECK_FALSE(slot.keepAliveMaster());
    CHECK(slot.keepAliveMask(0) == 0u);
    CHECK(slot.keepAliveMask(1) == 0u);
    CHECK(slot.keepAliveRacksMask() == static_cast<std::uint16_t>(1u << 1));

    // Rack(1) -> Master: dip keeps Master awake, then steady Master keeps it awake.
    {
        base::rt::ScopedRealtimeThread rt;
        slot.setTarget(model::AfsTargetKind::Master, 0, -1, true, false);
    }
    {
        base::rt::ScopedRealtimeThread rt;
        slot.beginBlock(true, retL.data(), retR.data());
        slot.endBlock();
    }
    CHECK(slot.dipActive());
    CHECK(slot.keepAliveMaster());
    for (int b = 0; b < 8; ++b)
    {
        base::rt::ScopedRealtimeThread rt;
        slot.beginBlock(true, retL.data(), retR.data());
        slot.endBlock();
    }
    CHECK(slot.looping());
    CHECK(slot.keepAliveMaster());
    CHECK(slot.keepAliveRacksMask() == 0u);

    // Pinging and pending both keep Master awake even on a Track target.
    {
        base::rt::ScopedRealtimeThread rt;
        slot.setConfig({.active = true, .track = 5, .postFx = true});
    }
    for (int b = 0; b < 8; ++b)
    {
        base::rt::ScopedRealtimeThread rt;
        slot.beginBlock(true, retL.data(), retR.data());
        slot.endBlock();
    }
    CHECK_FALSE(slot.keepAliveMaster());
    {
        base::rt::ScopedRealtimeThread rt;
        slot.ping();
    }
    CHECK(slot.loop().pinging());
    CHECK(slot.keepAliveMaster());
    // Drain the measurement: drive the Track point each block so the ping's
    // Flush/Capture/Analyse advances (silence return fails cleanly).
    for (int b = 0; b < 150 && slot.loop().pinging(); ++b)
    {
        base::rt::ScopedRealtimeThread rt;
        slot.beginBlock(true, retL.data(), retR.data());
        slot.processAt(engine::afs::Route::TrackPostFx, 0, 5, ioL.data(), ioR.data());
        slot.endBlock();
    }
    CHECK_FALSE(slot.loop().pinging());

    // Pending keeps Master awake during a dip even though the target is a Track.
    {
        base::rt::ScopedRealtimeThread rt;
        slot.setConfig({.active = true, .track = 6, .postFx = true});
    }
    {
        base::rt::ScopedRealtimeThread rt;
        slot.ping();
    }
    CHECK(slot.pingPending());
    CHECK(slot.keepAliveMaster());
#if APP_RT_CHECKS
    CHECK(base::rt::violationCount() == violationsBefore);
#endif
}

TEST_CASE("b2.afs.red01_signed_correlation_and_prepare_finite_guard", "[b2][afs]")
{
    [[maybe_unused]] const std::size_t violationsBefore = base::rt::violationCount();
    // invertReturn() contract: default false, settable both ways.
    ExternalLoop loop;
    CHECK_FALSE(loop.invertReturn());
    loop.setInvertReturn(true);
    CHECK(loop.invertReturn());
    loop.setInvertReturn(false);
    CHECK_FALSE(loop.invertReturn());
    AnalogFilterSlot slot;
    slot.prepare(44100.0, false);
    CHECK_FALSE(slot.invertReturn());
    slot.prepare(44100.0, true);
    CHECK(slot.invertReturn());
    slot.setInvertReturn(false);
    CHECK_FALSE(slot.invertReturn());
    CHECK_FALSE(slot.loop().invertReturn());
    slot.setInvertReturn(true);
    CHECK(slot.invertReturn());
    CHECK(slot.loop().invertReturn());

    // RED-01: the return path negates when invertReturn is set (both L and R).
    {
        alignas(16) std::array<float, engine::kBlockFrames> ioL {}, ioR {};
        alignas(16) std::array<float, engine::kBlockFrames> retL {}, retR {};
        ioL.fill(0.0f);
        ioR.fill(0.0f);
        retL.fill(0.125f);
        retR.fill(-0.375f);
        ExternalLoop inv;
        inv.prepare();
        inv.setInvertReturn(true);
        float outL = 0.0f, outR = 0.0f;
        float gotL = 0.0f, gotR = 0.0f;
        (void) outL;
        (void) outR;
        {
            base::rt::ScopedRealtimeThread rt;
            inv.setReturn(retL.data(), retR.data());
            inv.process(ioL.data(), ioR.data());
            gotL = ioL[0];
            gotR = ioR[0];
        }
        CHECK(gotL == -0.125f);
        CHECK(gotR == 0.375f);
    }

    // Signed correlation: +click is found, inverted -click is not (no fabs()).
    {
        constexpr int kN = 64;
        constexpr int kLag = 20;
        const float* click = ExternalLoop::click();
        CHECK(click != nullptr);
        alignas(16) std::array<float, kN> pos {}, neg {};
        pos.fill(0.0f);
        neg.fill(0.0f);
        for (int j = 0; j < ExternalLoop::kClickLength; ++j)
        {
            pos[static_cast<std::size_t>(kLag + j)] = click[static_cast<std::size_t>(j)];
            neg[static_cast<std::size_t>(kLag + j)] = -click[static_cast<std::size_t>(j)];
        }
        float bestPos = 0.0f, bestNeg = 0.0f;
        int lagPos = -1, lagNeg = -1;
        {
            base::rt::ScopedRealtimeThread rt;
            ExternalLoop::correlate(pos.data(), kN, click, ExternalLoop::kClickLength, 0, kN, bestPos, lagPos);
            ExternalLoop::correlate(neg.data(), kN, click, ExternalLoop::kClickLength, 0, kN, bestNeg, lagNeg);
        }
        CHECK(lagPos == kLag);
        CHECK(bestPos > 0.0f);
        CHECK(lagNeg == -1);
        CHECK(bestNeg == 0.0f);
        CHECK(lagPos != lagNeg);
    }

    // Null / bounds safety: no crash, outputs untouched.
    {
        alignas(16) std::array<float, 32> buf {}, clk {};
        buf.fill(0.25f);
        clk.fill(0.25f);
        float best = 7.5f;
        int lag = 123;
        {
            base::rt::ScopedRealtimeThread rt;
            ExternalLoop::correlate(nullptr, 32, clk.data(), 8, 0, 16, best, lag);
            ExternalLoop::correlate(buf.data(), 32, nullptr, 8, 0, 16, best, lag);
            ExternalLoop::correlate(buf.data(), 32, clk.data(), 0, 0, 16, best, lag);
            ExternalLoop::correlate(buf.data(), 32, clk.data(), -2, 0, 16, best, lag);
            ExternalLoop::correlate(buf.data(), 0, clk.data(), 8, 0, 16, best, lag);
            ExternalLoop::correlate(buf.data(), -4, clk.data(), 8, 0, 16, best, lag);
            ExternalLoop::correlate(buf.data(), 32, clk.data(), 8, -1, 16, best, lag);
        }
        CHECK(best == 7.5f);
        CHECK(lag == 123);
    }

    // prepare() finite-sample-rate guard: non-finite / zero fs falls back cleanly.
    {
        const double nanFs = std::numeric_limits<double>::quiet_NaN();
        const double infFs = std::numeric_limits<double>::infinity();
        const double negInfFs = -std::numeric_limits<double>::infinity();
        AnalogFilterSlot s;
        s.prepare(nanFs);
        s.prepare(infFs);
        s.prepare(negInfFs);
        s.prepare(0.0);
        s.prepare(-1.0);
        s.prepare(44100.0);
        CHECK_FALSE(s.pingPending());
        CHECK(s.measuredLatency() == 0);
        alignas(16) std::array<float, engine::kBlockFrames> retL {}, retR {};
        alignas(16) std::array<float, engine::kBlockFrames> ioL {}, ioR {};
        retL.fill(0.1f);
        retR.fill(0.1f);
        fillZero(ioL.data(), engine::kBlockFrames);
        fillZero(ioR.data(), engine::kBlockFrames);
        bool looping = true;
        {
            base::rt::ScopedRealtimeThread rt;
            s.beginBlock(true, retL.data(), retR.data());
            s.endBlock();
            s.setConfig({.active = true, .track = -1});
            for (int b = 0; b < 8; ++b)
            {
                s.beginBlock(true, retL.data(), retR.data());
                s.processAt(engine::afs::Route::Master, 0, -1, ioL.data(), ioR.data());
                s.endBlock();
            }
            looping = s.looping();
        }
        CHECK(looping);
    }
#if APP_RT_CHECKS
    CHECK(base::rt::violationCount() == violationsBefore);
#endif
}

TEST_CASE("b2.afs.looping_false_when_active_but_loop_unavailable", "[b2][afs]")
{
    [[maybe_unused]] const std::size_t violationsBefore = base::rt::violationCount();
    AnalogFilterSlot slot;
    slot.prepare(44100.0);
    {
        base::rt::ScopedRealtimeThread rt;
        slot.beginBlock(false, nullptr, nullptr);
        slot.endBlock();
    }
    {
        base::rt::ScopedRealtimeThread rt;
        slot.setConfig({.active = true, .track = -1});
    }
    for (int b = 0; b < 140; ++b)
    {
        base::rt::ScopedRealtimeThread rt;
        slot.beginBlock(false, nullptr, nullptr);
        slot.endBlock();
    }
    CHECK(slot.active());
    CHECK_FALSE(slot.loopAvailable());
    CHECK_FALSE(slot.looping());
#if APP_RT_CHECKS
    CHECK(base::rt::violationCount() == violationsBefore);
#endif
}

TEST_CASE("b2.afs.signed_correlation_rejects_inverted_polarity_return", "[b2][afs]")
{
    [[maybe_unused]] const std::size_t violationsBefore = base::rt::violationCount();
    constexpr int kN = 64;
    constexpr int kLag = 20;
    const float* click = ExternalLoop::click();
    REQUIRE(click != nullptr);
    std::array<float, kN> pos {}, neg {};
    pos.fill(0.0f);
    neg.fill(0.0f);
    for (int j = 0; j < ExternalLoop::kClickLength; ++j)
    {
        pos[static_cast<std::size_t>(kLag + j)] = click[static_cast<std::size_t>(j)];
        neg[static_cast<std::size_t>(kLag + j)] = -click[static_cast<std::size_t>(j)];
    }
    float bestPos = 0.0f, bestNeg = 0.0f;
    int lagPos = -1, lagNeg = -1;
    {
        base::rt::ScopedRealtimeThread rt;
        ExternalLoop::correlate(pos.data(), kN, click, ExternalLoop::kClickLength, 0, kN, bestPos, lagPos);
        ExternalLoop::correlate(neg.data(), kN, click, ExternalLoop::kClickLength, 0, kN, bestNeg, lagNeg);
    }
    CHECK(lagPos == kLag);
    CHECK(bestPos > 0.0f);
    CHECK(lagNeg == -1);
    CHECK(bestNeg == 0.0f);
#if APP_RT_CHECKS
    CHECK(base::rt::violationCount() == violationsBefore);
#endif
}
