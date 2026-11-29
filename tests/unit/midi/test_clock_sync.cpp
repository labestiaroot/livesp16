// External MIDI clock sync end to end (plan §9.3, P8 exit criteria; ported from v1 PR #13 tests/unit/midi/
// test_midi_sync): the engine follows a clock whose ticks arrive the way real masters deliver them, and the transport
// stays on the master's position for minutes, not only on its tempo; the clock out regenerates it tick for tick.
//
//   jitter   clean; ±1 ms uniform random; "spiky": 1 tick in 50 arrives 12 ms late
//   master   exact, or 100 ppm fast (its crystal against ours)
//   start    MIDI Start (FA) then ticks; the unit's own PLAY with IN START/STOP/CONTINUE off under a running clock
//
// Targets: drift (the last bar's mean error minus the first bar's) < 1 ms over two minutes; locked within 6 ticks of
// the first; the error stays inside the master's own jitter.
#include "MidiRig.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <random>

using engine::midi_rt::Enable;
using engine::midi_rt::SyncSource;

namespace
{
constexpr double kRate = base::kEngineRate;
constexpr double kMsFrames = kRate / 1000.0;
constexpr int kTicksPerBar = 4 * base::kPpqn;

enum class Jitter { Clean, Random1ms, Spiky };
enum class Start { MidiStart, LocalPlay };

struct SyncResult
{
    double maxErr = 0, startErr = 0, endErr = 0; // frames
    double shownBpm = 0;
    std::uint64_t ticksToLock = 0;
    bool locked = false;
};

// Feeds every message due before the end of the next block (as the input queue would schedule it).
struct Feed
{
    struct Msg
    {
        double at;
        std::uint8_t b0, b1, b2;
        int size, port;
    };
    std::vector<Msg> q;
    std::size_t next = 0;
    void sort()
    {
        std::stable_sort(q.begin(), q.end(), [](const Msg& a, const Msg& b) { return a.at < b.at; });
    }
    void pump(miditest::Rig& r)
    {
        const double end = static_cast<double>(r.frame() + engine::kBlockFrames);
        for (; next < q.size() && q[next].at < end; ++next)
        {
            engine::midi_rt::MidiInEvent m;
            m.port = static_cast<std::uint8_t>(q[next].port);
            m.size = static_cast<std::uint8_t>(q[next].size);
            m.bytes = {q[next].b0, q[next].b1, q[next].b2};
            r.midi().injectAt(m, q[next].at);
        }
    }
    bool done() const { return next >= q.size(); }
};

SyncResult follow(double bpm, Jitter jitter, Start start, double ppm, int bars)
{
    miditest::Rig r;
    r.e->transport().setTempo(97.0); // the project's own tempo, far from the clock's
    if (start == Start::LocalPlay)
        r.midi().setEnable(false, Enable::StartStop, false);
    r.midi().setSyncSource(SyncSource::DinMidi);
    const double P = 60.0 * kRate / (base::kPpqn * bpm) / (1.0 + ppm * 1e-6);
    const double t0 = static_cast<double>(r.frame()) + kTicksPerBar * P + 3000.0; // tick 0 of the song
    std::mt19937 rng(5);
    Feed f;
    const int total = (bars + 2) * kTicksPerBar;
    for (int n = -kTicksPerBar; n < total; ++n)
    {
        const double t = t0 + n * P;
        double a = t;
        if (jitter == Jitter::Random1ms)
            a = t + std::uniform_real_distribution<double>(-1.0, 1.0)(rng) * kMsFrames;
        else if (jitter == Jitter::Spiky && n % 50 == 49)
            a = t + 12.0 * kMsFrames;
        f.q.push_back({a, 0xF8, 0, 0, 1, 0});
    }
    if (start == Start::MidiStart)
        f.q.push_back({t0 - P / 2, 0xFA, 0, 0, 1, 0});
    f.sort();

    SyncResult res;
    bool started = false;
    double sumS = 0, sumE = 0, origin = t0;
    int nS = 0, nE = 0;
    bool originFixed = start == Start::MidiStart;
    while (! f.done())
    {
        if (start == Start::LocalPlay && ! started && static_cast<double>(r.frame()) > t0 - P / 2)
        {
            r.e->transport().command(engine::TransportCmd {engine::TransportCmd::Play, 0.0});
            started = true;
        }
        f.pump(r);
        r.blocks(1);
        r.out.clear();
        if (! res.locked && r.midi().follower().locked())
        {
            res.locked = true;
            res.ticksToLock = r.midi().stats().ticksIn;
        }
        const double F = static_cast<double>(r.frame());
        const double ppq = r.e->transport().ppq();
        if (! originFixed && (F - t0) / (base::kPpqn * P) >= 8.0)
        {
            // No Start: the unit counts its own bars; its position must hold its offset to the clock's tick grid.
            const double target = (F - t0) / (base::kPpqn * P);
            const double offsetTicks = std::nearbyint((ppq - target) * base::kPpqn);
            origin = t0 - offsetTicks * P;
            originFixed = true;
        }
        if (! originFixed)
            continue;
        const double target = (F - origin) / (base::kPpqn * P);
        const double bar = target / 4.0;
        if (bar < 2.0 || bar >= bars)
            continue;
        const double err = (ppq - target) * base::kPpqn * P;
        res.maxErr = std::max(res.maxErr, std::fabs(err));
        if (bar < 3.0)
        {
            sumS += err;
            ++nS;
        }
        if (bar >= bars - 1)
        {
            sumE += err;
            ++nE;
        }
    }
    res.startErr = nS > 0 ? sumS / nS : 1e9;
    res.endErr = nE > 0 ? sumE / nE : -1e9;
    res.shownBpm = r.midi().follower().displayTempo();
    return res;
}

const char* name(Jitter j)
{
    switch (j)
    {
        case Jitter::Clean: return "clean";
        case Jitter::Random1ms: return "random +/-1 ms";
        case Jitter::Spiky: return "1 in 50 ticks 12 ms late";
    }
    return "";
}
} // namespace

TEST_CASE("midi.sync: two minutes of a jittery clock drift < 1 ms, lock within 6 ticks")
{
    for (const double bpm : {120.0, 174.0})
        for (const Jitter j : {Jitter::Clean, Jitter::Random1ms, Jitter::Spiky})
            for (const Start s : {Start::MidiStart, Start::LocalPlay})
                for (const double ppm : {0.0, 100.0})
                {
                    if (bpm != 120.0 && (j == Jitter::Spiky || ppm == 0.0))
                        continue; // keep the run short: the full matrix at 120 BPM, the fast tempo with +100 ppm
                    const int bars = static_cast<int>(bpm / 4.0 * 2.0); // two minutes
                    const auto r = follow(bpm, j, s, ppm, bars);
                    std::printf("midi.sync: %5.1f BPM %+4.0f ppm, %-26s %-10s: start %+7.2f, end %+7.2f, max %6.2f "
                                "frames, lock after %d ticks, shown %.2f\n",
                                bpm, ppm, name(j), s == Start::MidiStart ? "MIDI Start" : "unit PLAY", r.startErr,
                                r.endErr, r.maxErr, static_cast<int>(r.ticksToLock), r.shownBpm);
                    INFO(bpm << " BPM, " << ppm << " ppm, " << name(j) << (s == Start::MidiStart ? ", Start" : ", PLAY"));
                    CHECK(std::fabs(r.endErr - r.startErr) < kMsFrames); // no drift over two minutes
                    CHECK(r.locked);
                    CHECK(r.ticksToLock <= 6);
                    CHECK(r.maxErr <= 4.0 * kMsFrames); // inside the master's own jitter
                    CHECK(std::fabs(r.shownBpm - bpm * (1.0 + ppm * 1e-6)) <= 0.1);
                }
}

TEST_CASE("midi.sync: MIDI Start lands on its tick, the clock out follows the clock in tick for tick")
{
    for (const double bpm : {98.0, 120.0, 173.3})
    {
        miditest::Rig r;
        r.midi().setSyncSource(SyncSource::DinMidi);
        const double P = 60.0 * kRate / (base::kPpqn * bpm);
        const double t0 = static_cast<double>(r.frame()) + base::kPpqn * P + 1000.0;
        Feed f;
        for (int n = -base::kPpqn; n < 8 * kTicksPerBar; ++n)
            f.q.push_back({t0 + n * P, 0xF8, 0, 0, 1, 0});
        f.q.push_back({t0 - P / 2, 0xFA, 0, 0, 1, 0});
        f.sort();
        double worst = 0.0;
        bool first = true;
        while (! f.done())
        {
            f.pump(r);
            r.blocks(1);
            const double F = static_cast<double>(r.frame());
            const double target = (F - t0) / (base::kPpqn * P);
            if (target <= 0.0)
                continue;
            const double err = (r.e->transport().ppq() - target) * base::kPpqn * P;
            if (first)
            {
                INFO(bpm << " BPM: first block after Start, error " << err << " frames");
                CHECK(std::fabs(err) < 0.5);
                first = false;
            }
            worst = std::max(worst, std::fabs(err));
        }
        CHECK(worst < 0.5);
        const auto starts = r.sent(0xFA);
        REQUIRE(starts.size() == 1);
        CHECK(std::fabs(starts[0].at - t0) <= 1.0);
        std::vector<double> ticks;
        for (const auto& o : r.sent(0xF8))
            if (o.at >= starts[0].at - 0.5)
                ticks.push_back(o.at);
        REQUIRE(ticks.size() >= static_cast<std::size_t>(8 * kTicksPerBar - 2));
        double maxDev = 0.0;
        for (std::size_t n = 0; n < ticks.size(); ++n)
            maxDev = std::max(maxDev, std::fabs(ticks[n] - (t0 + static_cast<double>(n) * P)));
        INFO(bpm << " BPM: max |out - in| " << maxDev << " frames");
        CHECK(maxDev <= 1.0);
    }
}

TEST_CASE("midi.sync: a clock that drops out is kept at its tempo (KEEP TEMPO) or stops (STOP), and is lost after 500 ms")
{
    for (const auto loss : {engine::midi_rt::ClockLoss::KeepTempo, engine::midi_rt::ClockLoss::Stop})
    {
        miditest::Rig r;
        r.midi().setSyncSource(SyncSource::DinMidi);
        r.midi().setClockLoss(loss);
        const double P = 60.0 * kRate / (base::kPpqn * 130.0);
        const double t0 = static_cast<double>(r.frame()) + 1000.0;
        Feed f;
        f.q.push_back({t0 - P / 2, 0xFA, 0, 0, 1, 0});
        for (int n = 0; n < 4 * kTicksPerBar; ++n)
            f.q.push_back({t0 + n * P, 0xF8, 0, 0, 1, 0});
        f.sort();
        while (! f.done())
        {
            f.pump(r);
            r.blocks(1);
        }
        CHECK(r.e->transport().playing());
        CHECK_FALSE(r.midi().clockLost());
        r.blocks(static_cast<int>(0.4 * kRate / engine::kBlockFrames));
        CHECK_FALSE(r.midi().clockLost());
        r.blocks(static_cast<int>(0.2 * kRate / engine::kBlockFrames));
        CHECK(r.midi().clockLost());
        r.blocks(2);
        if (loss == engine::midi_rt::ClockLoss::KeepTempo)
        {
            CHECK(r.e->transport().playing());
            CHECK(std::fabs(r.e->transport().effectiveBpm() - 130.0) < 0.5);
        }
        else
            CHECK_FALSE(r.e->transport().playing());
    }
}

TEST_CASE("midi.clockout: 24 PPQN ticks on exact frames, Start / Stop / Continue with SPP (internal clock)")
{
    miditest::Rig r;
    r.play(120.0);
    const double P = 60.0 * kRate / (base::kPpqn * 120.0); // 918.75 frames
    r.blocks(static_cast<int>(4 * kTicksPerBar * P / engine::kBlockFrames) + 1);
    const auto starts = r.sent(0xFA);
    REQUIRE(starts.size() == 1);
    CHECK(starts[0].frame == 0);
    const auto ticks = r.sent(0xF8);
    REQUIRE(ticks.size() == static_cast<std::size_t>(4 * kTicksPerBar) + 1);
    for (std::size_t n = 0; n < ticks.size(); ++n)
        CHECK(std::fabs(ticks[n].at - static_cast<double>(n) * P) < 1e-3);
    // The port 1 copy (both default unit outputs) is identical.
    CHECK(r.sent(0xF8, 1).size() == ticks.size());

    // Stop: FC, no clock while stopped (default); Locate: F2; Continue: F2 + FB, ticks resume on the grid.
    r.clear();
    r.e->transport().command(engine::TransportCmd {engine::TransportCmd::Stop, 0.0});
    r.blocks(100);
    CHECK(r.sent(0xFC).size() == 1);
    CHECK(r.sent(0xF8).empty());
    r.e->transport().command(engine::TransportCmd {engine::TransportCmd::Locate, 8.0});
    r.blocks(2);
    auto spp = r.sent(0xF2);
    REQUIRE(spp.size() == 1);
    CHECK((spp[0].bytes[1] | spp[0].bytes[2] << 7) == 32); // sixteenths
    r.clear();
    r.e->transport().command(engine::TransportCmd {engine::TransportCmd::Continue, 0.0});
    r.blocks(100);
    spp = r.sent(0xF2);
    const auto cont = r.sent(0xFB);
    REQUIRE(spp.size() == 1);
    REQUIRE(cont.size() == 1);
    CHECK(r.sent(0xFA).empty());
    // F2 precedes FB and the first tick, on the same frame.
    std::size_t iSpp = 0, iCont = 0, iTick = 0;
    for (std::size_t i = 0; i < r.out.size(); ++i)
    {
        if (r.out[i].port != 0)
            continue;
        const auto b = r.out[i].bytes[0];
        if (b == 0xF2)
            iSpp = i;
        else if (b == 0xFB)
            iCont = i;
        else if (b == 0xF8 && iTick == 0)
            iTick = i;
    }
    CHECK(iSpp < iCont);
    CHECK(iCont < iTick);
    CHECK(r.out[iTick].frame == cont[0].frame);
}

TEST_CASE("midi.clockout: a tick on a block boundary goes out once; free-running while stopped when enabled")
{
    // 105 BPM at 44.1 kHz: a tick every 1050 frames, every 32nd of them exactly on a block boundary.
    const double P = 60.0 * kRate / (base::kPpqn * 105.0);
    REQUIRE(P == 1050.0);
    miditest::Rig r;
    r.play(105.0);
    r.blocks(33600 * 10 / engine::kBlockFrames);
    const auto ticks = r.sent(0xF8);
    REQUIRE(ticks.size() == 320);
    for (std::size_t n = 0; n < ticks.size(); ++n)
        CHECK(ticks[n].at == static_cast<double>(n) * P);

    miditest::Rig s;
    s.midi().setClockWhileStopped(true);
    s.e->transport().setTempo(120.0);
    s.blocks(static_cast<int>(kRate / engine::kBlockFrames)); // one second stopped
    const auto free = s.sent(0xF8);
    CHECK(free.size() >= 47);
    CHECK(free.size() <= 49);
    CHECK(s.sent(0xFA).empty());
}

TEST_CASE("midi.clockout: a MIDI Start while following and playing restarts: Stop, then Start out")
{
    miditest::Rig r;
    r.midi().setSyncSource(SyncSource::DinMidi);
    const double P = 60.0 * kRate / (base::kPpqn * 120.0);
    const double t0 = static_cast<double>(r.frame()) + 1000.0;
    Feed f;
    f.q.push_back({t0 - P / 2, 0xFA, 0, 0, 1, 0});
    for (int n = 0; n < 3 * kTicksPerBar; ++n)
        f.q.push_back({t0 + n * P, 0xF8, 0, 0, 1, 0});
    f.q.push_back({t0 + (2 * kTicksPerBar) * P - P / 2, 0xFA, 0, 0, 1, 0}); // a second Start two bars in
    f.sort();
    while (! f.done())
    {
        f.pump(r);
        r.blocks(1);
    }
    const auto starts = r.sent(0xFA), stops = r.sent(0xFC);
    REQUIRE(starts.size() == 2);
    REQUIRE(stops.size() == 1);
    CHECK(stops[0].at <= starts[1].at);
    CHECK(std::fabs(starts[1].at - (t0 + 2 * kTicksPerBar * P)) <= 1.0);
    // The transport restarted from 0 on the tick after the second Start.
    CHECK(r.e->transport().ppq() > 3.5);
    CHECK(r.e->transport().ppq() < 4.1);
}
