// A discrete-event simulation of one secondary device beside the master (tests only), driving the real
// SecondaryBridge code on one thread in time order:
//
//   master   wakes every P frames of the master clock (late by U[0, jitter]), calls beginPeriod / collectInputs /
//            endPeriod, and records the engine input the device feeds (engine input 4 = USB 1) and nothing else.
//   device   its clock runs `ppm` off; capture data completes in URB bursts of `burstMs`; its period thread (period
//            128) runs once per device period whose last frame has arrived, woken late by U[0, jitter]; each call
//            captures that period of the test signal and plays one period (recorded).
//   unplug   from `unplugAt` seconds no more URBs complete; `lostDelay` later the device thread reports stopped().
//   stop     at `stopAt` the message thread calls requestStop().
//   stall    from `stallAt` the master runs no period for `stallMs` (then catches up period by period);
//            from `deviceStallAt` the device thread does the same for `deviceStallMs` (the URBs keep completing).
//
// Signals: the device's capture channel 0 is a sine (or DC) in device time; the engine's MAIN L is a sine in master
// time. Everything runs inside a ScopedRealtimeThread (an allocation would abort under APP_RT_CHECKS).
#pragma once

#include "audio/bridge/SecondaryBridge.h"
#include "base/rt/RealtimeContract.h"

#include <cmath>
#include <random>
#include <vector>

namespace bridgesim
{
constexpr double kPi = 3.14159265358979323846;
constexpr double kFs = 44100.0;

struct Scenario
{
    double ppm = 0.0;
    int period = 256;
    double burstMs = 1.0;
    double jitterMs = 0.0;
    double seconds = 30.0;
    double lockSeconds = 15.0;   // statistics from here on
    double captureHz = 997.0;    // 0 = DC 0.5
    double playHz = 997.0;
    double unplugAt = -1.0;      // seconds (−1 = never)
    double lostDelay = 0.0;      // seconds between the last URB and stopped()
    double routeChangeAt = -1.0; // seconds: USB 1 moves from device channel 0 to channel 1 (same signal)
    dsp::AsrcQuality quality = dsp::AsrcQuality::Standard;
    int devicePeriod = 128;
    int deviceInputs = 2;        // 0 = an output-only device (the playback ring steers)
    double stopAt = -1.0;        // seconds: requestStop()
    double stallAt = -1.0, stallMs = 0.0;
    double deviceStallAt = -1.0, deviceStallMs = 0.0; // the device thread runs no period, then catches up
    unsigned seed = 11;
    bool record = true;
};

struct Run
{
    std::vector<float> capture;   // engine input 4, master time (all periods; zeros while absent)
    std::vector<char> present;    // per master sample: the input pointer was not null
    std::vector<float> playback;  // device output 0, device time
    std::vector<double> ratios;   // per master period
    std::vector<int> fills, targets, dropTrace; // capture fill / target / drops so far per master period
    long lockSample = 0;          // master sample index where statistics start
    long lockDeviceSample = 0;    // device sample index where statistics start
    std::uint64_t dropsAtLock = 0, playDropsAtLock = 0;
    audio::bridge::BridgeStats end;
    double rmsRateErrorPpm = 0.0; // ratio vs the true clock ratio, after lock
    double meanRateErrorPpm = 0.0;
    long unplugSample = -1;       // master sample at which the last delivered device frame would be due
    bool rtClean = true;
};

inline Run simulate(const Scenario& s)
{
    using namespace audio::bridge;
    const double fd = kFs * (1.0 + s.ppm * 1e-6);
    const int urb = std::max(1, static_cast<int>(std::lround(s.burstMs * 1e-3 * fd)));
    const int dp = s.devicePeriod;

    SecondaryBridge bridge;
    BridgeConfig cfg;
    cfg.masterPeriod = s.period;
    cfg.devicePeriod = dp;
    cfg.deviceInputs = s.deviceInputs;
    cfg.deviceOutputs = 2;
    cfg.quality = s.quality;
    bridge.prepare(cfg);
    BridgeRoute route;
    if (s.deviceInputs > 0)
        route.addInput(0, 4);
    route.setOutput(0, 0); // MAIN L → device out 1
    route.setOutput(1, 1); // MAIN R → device out 2
    bridge.setRoute(route);
    BridgeRoute moved;
    moved.addInput(1, 4);
    moved.setOutput(0, 0);
    moved.setOutput(1, 1);

    std::mt19937 rng(s.seed);
    std::uniform_real_distribution<double> late(0.0, s.jitterMs * 1e-3);

    Run r;
    const long masterPeriods = static_cast<long>(s.seconds * kFs / s.period);
    r.lockSample = static_cast<long>(s.lockSeconds * kFs);
    r.lockDeviceSample = static_cast<long>(s.lockSeconds * fd);
    if (s.record)
    {
        r.capture.reserve(static_cast<std::size_t>(masterPeriods * s.period));
        r.present.reserve(r.capture.capacity());
        r.playback.reserve(static_cast<std::size_t>(s.seconds * fd) + 4096);
        r.ratios.reserve(static_cast<std::size_t>(masterPeriods));
        r.fills.reserve(static_cast<std::size_t>(masterPeriods));
        r.targets.reserve(static_cast<std::size_t>(masterPeriods));
        r.dropTrace.reserve(static_cast<std::size_t>(masterPeriods));
    }
    std::vector<float> devIn0(static_cast<std::size_t>(dp)), devIn1(static_cast<std::size_t>(dp));
    std::vector<float> devOut0(static_cast<std::size_t>(dp)), devOut1(static_cast<std::size_t>(dp));
    const float* devIns[2] = {devIn0.data(), devIn1.data()};
    float* devOuts[2] = {devOut0.data(), devOut1.data()};
    std::vector<float> mainL(static_cast<std::size_t>(s.period)), mainR(static_cast<std::size_t>(s.period));
    std::vector<float> zero(static_cast<std::size_t>(s.period), 0.0f);

    const long unplugFrame = s.unplugAt < 0.0 ? -1 : static_cast<long>(s.unplugAt * fd) / urb * urb;
    if (unplugFrame >= 0)
        r.unplugSample = static_cast<long>(static_cast<double>(unplugFrame) / fd * kFs);
    long devPeriodIndex = 0;      // device periods processed
    double devWake = -1.0;        // wake time of the next device period (−1 = not drawn)
    double prevWake = 0.0;        // wake time of the last one (the thread's time never goes back)
    bool lostReported = false, routeChanged = false, lockSeen = false, stopSent = false;
    double sum = 0.0, sum2 = 0.0;
    long nRate = 0;
    const double trueRatio = fd / kFs;
    const auto before = base::rt::violationCount();
    {
        base::rt::ScopedRealtimeThread rt;
        for (long p = 0; p < masterPeriods; ++p)
        {
            double tMaster = (p + 1) * s.period / kFs + late(rng);
            if (s.stallAt >= 0.0 && tMaster > s.stallAt && tMaster < s.stallAt + s.stallMs * 1e-3)
                tMaster = s.stallAt + s.stallMs * 1e-3; // stalled: the periods of the stall run at its end
            // Device periods whose last frame has arrived (in whole URBs) by tMaster.
            while (true)
            {
                const long lastFrame = (devPeriodIndex + 1) * dp - 1;
                if (unplugFrame >= 0 && lastFrame >= unplugFrame)
                    break; // unplugged: nothing arrives any more
                const long urbDone = (lastFrame / urb + 1) * urb; // the URB holding it completes at this frame count
                if (devWake < 0.0) // data already there when the previous period finished: no new wake-up
                    devWake = static_cast<double>(urbDone) / fd <= prevWake ? prevWake
                                                                            : static_cast<double>(urbDone) / fd + late(rng);
                if (s.deviceStallAt >= 0.0 && devWake > s.deviceStallAt &&
                    devWake < s.deviceStallAt + s.deviceStallMs * 1e-3)
                    devWake = s.deviceStallAt + s.deviceStallMs * 1e-3; // its periods run at the stall's end
                if (devWake > tMaster)
                    break;
                const long first = devPeriodIndex * dp;
                for (int i = 0; i < dp; ++i)
                {
                    const double t = static_cast<double>(first + i) / fd;
                    const float v = s.captureHz > 0.0 ? static_cast<float>(0.5 * std::sin(2.0 * kPi * s.captureHz * t))
                                                      : 0.5f;
                    devIn0[static_cast<std::size_t>(i)] = v;
                    devIn1[static_cast<std::size_t>(i)] = v;
                }
                hal::AudioIO io;
                io.inputs = {devIns, static_cast<std::size_t>(s.deviceInputs > 0 ? 2 : 0)};
                io.outputs = {devOuts, 2};
                io.frames = dp;
                io.periodIndex = static_cast<std::uint64_t>(devPeriodIndex);
                io.wakeNs = static_cast<std::int64_t>(devWake * 1e9);
                bridge.process(io);
                if (s.record)
                    r.playback.insert(r.playback.end(), devOut0.begin(), devOut0.end());
                ++devPeriodIndex;
                prevWake = devWake;
                devWake = -1.0;
            }
            if (unplugFrame >= 0 && ! lostReported && tMaster > static_cast<double>(unplugFrame) / fd + s.lostDelay)
            {
                bridge.stopped();
                lostReported = true;
            }
            if (s.stopAt >= 0.0 && ! stopSent && tMaster > s.stopAt)
            {
                bridge.requestStop();
                stopSent = true;
            }
            if (s.routeChangeAt >= 0.0 && ! routeChanged && tMaster > s.routeChangeAt)
            {
                base::rt::ScopedAllowAllocation allow; // the message thread's offer
                bridge.setRoute(moved);
                routeChanged = true;
            }
            // The master period.
            for (int i = 0; i < s.period; ++i)
            {
                const double t = static_cast<double>(p * s.period + i) / kFs;
                mainL[static_cast<std::size_t>(i)] = static_cast<float>(0.5 * std::sin(2.0 * kPi * s.playHz * t));
                mainR[static_cast<std::size_t>(i)] = -mainL[static_cast<std::size_t>(i)];
            }
            bridge.beginPeriod(s.period, static_cast<std::uint64_t>(p), static_cast<std::int64_t>(tMaster * 1e9));
            const float* engineIn[36] = {};
            bridge.collectInputs(engineIn, 36);
            if (s.record)
            {
                r.ratios.push_back(bridge.ratio());
                const auto st = bridge.stats();
                r.fills.push_back(st.captureFill);
                r.targets.push_back(st.captureTarget);
                r.dropTrace.push_back(static_cast<int>(st.drops + st.overflows * 1000));
            }
            if (s.record)
                for (int i = 0; i < s.period; ++i)
                {
                    r.capture.push_back(engineIn[4] != nullptr ? engineIn[4][i] : 0.0f);
                    r.present.push_back(engineIn[4] != nullptr ? 1 : 0);
                }
            const float* engineOut[12] = {mainL.data(), mainR.data()};
            bridge.endPeriod(engineOut, 12, s.period);
            if (! lockSeen && p * s.period >= r.lockSample)
            {
                r.dropsAtLock = bridge.stats().drops;
                r.playDropsAtLock = bridge.stats().playDrops;
                lockSeen = true;
            }
            if (static_cast<long>(p * s.period) >= r.lockSample && unplugFrame < 0 && s.stopAt < 0.0)
            {
                const double e = (bridge.ratio() / trueRatio - 1.0) * 1e6;
                sum += e;
                sum2 += e * e;
                ++nRate;
            }
        }
    }
    r.rtClean = base::rt::violationCount() == before;
    r.end = bridge.stats();
    if (nRate > 0)
    {
        r.meanRateErrorPpm = sum / static_cast<double>(nRate);
        r.rmsRateErrorPpm = std::sqrt(sum2 / static_cast<double>(nRate));
    }
    return r;
}

// THD+N (dB) of a sine at `hz` (cycles per sample: hz / rate) in x[from … to): per 512-sample window, least squares on
// {1, t, t²} × {sin, cos} (the controller's slow ratio wobble is a tiny FM the fit follows), residual / fitted energy.
inline double thdn(const std::vector<float>& x, long from, long to, double hz, double rate)
{
    constexpr int kWin = 512, kBasis = 6;
    const double w = 2.0 * kPi * hz / rate;
    double err = 0.0, sig = 0.0;
    for (long start = from; start + kWin <= to; start += kWin)
    {
        double a[kBasis][kBasis + 1] = {};
        auto basis = [&](int i, double* b) {
            const double t = (i - kWin / 2) / static_cast<double>(kWin / 2);
            const double ph = w * static_cast<double>(start + i);
            const double sn = std::sin(ph), cs = std::cos(ph);
            b[0] = sn, b[1] = cs, b[2] = t * sn, b[3] = t * cs, b[4] = t * t * sn, b[5] = t * t * cs;
        };
        for (int i = 0; i < kWin; ++i)
        {
            double b[kBasis];
            basis(i, b);
            const double y = static_cast<double>(x[static_cast<std::size_t>(start + i)]);
            for (int r = 0; r < kBasis; ++r)
            {
                for (int c = 0; c < kBasis; ++c)
                    a[r][c] += b[r] * b[c];
                a[r][kBasis] += b[r] * y;
            }
        }
        for (int c = 0; c < kBasis; ++c) // Gauss-Jordan
        {
            int piv = c;
            for (int r = c + 1; r < kBasis; ++r)
                if (std::fabs(a[r][c]) > std::fabs(a[piv][c]))
                    piv = r;
            for (int k = 0; k <= kBasis; ++k)
                std::swap(a[c][k], a[piv][k]);
            for (int r = 0; r < kBasis; ++r)
                if (r != c)
                {
                    const double f = a[r][c] / a[c][c];
                    for (int k = c; k <= kBasis; ++k)
                        a[r][k] -= f * a[c][k];
                }
        }
        for (int i = 0; i < kWin; ++i)
        {
            double b[kBasis];
            basis(i, b);
            double fit = 0.0;
            for (int k = 0; k < kBasis; ++k)
                fit += b[k] * a[k][kBasis] / a[k][k];
            const double e = static_cast<double>(x[static_cast<std::size_t>(start + i)]) - fit;
            err += e * e;
            sig += fit * fit;
        }
    }
    return 10.0 * std::log10(err / sig);
}
} // namespace bridgesim
