// What the behaviour fixture (BehaviourFixture.cpp) saw, read by the tests through a private extension: the fixture
// is loaded into the test process, so the struct is shared memory.
#pragma once

#include <atomic>
#include <cstdint>
#include <initializer_list>

#define FIXTURE_EXT_INTROSPECT "org.freesp16.test.introspect"

struct FixtureIntrospect
{
    // lifecycle calls and how many of them came on the thread CLAP requires (asked through host thread-check)
    std::atomic<int> inits {0}, activates {0}, deactivates {0}, starts {0}, stops {0}, processes {0}, resets {0};
    std::atomic<int> wrongThread {0};
    // events seen by process()
    std::atomic<int> noteOns {0}, noteOffs {0}, chokes {0}, midiNoteOns {0}, midiNoteOffs {0}, midiCcs {0},
        midiBends {0}, expressions {0}, paramValues {0}, gestures {0};
    std::atomic<int> lastKey {-1}, lastNoteId {-2}, lastChannel {-1}, lastMidiStatus {0};
    std::atomic<int> lastOffKey {-2}, lastOffNoteId {-2}; // the last NOTE_OFF / NOTE_CHOKE
    std::atomic<int> lastOffPort {-2}, lastOffChannel {-2};
    std::atomic<int> lastNotePort {-1}; // the port of the last NOTE_ON or MIDI note on
    std::atomic<int> unmatchedGestureEnds {0}; // a GESTURE_END without its BEGIN in the same activation
    std::atomic<int> paramMods {0};
    std::atomic<double> lastModAmount {0.0};
    std::atomic<std::uint32_t> lastParamTime {0};
    std::atomic<void*> lastParamCookie {nullptr};
    std::atomic<std::uint32_t> lastEventTime {0}, lastFrames {0};
    std::atomic<std::int64_t> lastSteadyTime {-1};
    std::atomic<double> lastTempo {0.0};
    std::atomic<bool> lastPlaying {false};
    std::atomic<int> timerTicks {0}, mainThreadCallbacks {0};
    // clap.render: the last mode set (−1 = never, else CLAP_RENDER_REALTIME / _OFFLINE), the sets off the main thread
    std::atomic<int> renderMode {-1}, renderSetsOffMain {0};
    // knob: process() allocates (heap) on every block; offline / live = in an instance set to offline mode / not.
    std::atomic<bool> allocateInProcess{false};
    std::atomic<int> offlineAllocations{0}, liveAllocations{0};
    // knobs for the tests
    std::atomic<std::uint32_t> latency {0};      // reported by the latency extension
    std::atomic<std::uint32_t> tail {0};         // tail extension (frames)
    std::atomic<int> statusMode {0};             // 0 CONTINUE, 1 CONTINUE_IF_NOT_QUIET, 2 TAIL, 3 SLEEP
    std::atomic<bool> sendNoteEnd {true};        // NOTE_END after the release
    std::atomic<int> releaseFrames {128};        // the sound after a note off
    std::atomic<bool> onePlugin {false};         // the factory lists test.synth.clap alone
    std::atomic<bool> refuseActivate {false};    // activate() fails (counted in activates)

    void reset() noexcept
    {
        for (auto* a : {&inits, &activates, &deactivates, &starts, &stops, &processes, &resets, &wrongThread, &noteOns,
                        &noteOffs, &chokes, &midiNoteOns, &midiNoteOffs, &midiCcs, &midiBends, &expressions,
                        &paramValues, &gestures, &unmatchedGestureEnds, &timerTicks, &mainThreadCallbacks, &statusMode})
            a->store(0);
        lastKey = -1;
        lastNoteId = -2;
        lastOffKey = lastOffNoteId = -2;
        lastOffPort = lastOffChannel = -2;
        lastNotePort = -1;
        paramMods = 0;
        lastModAmount = 0.0;
        lastParamTime = 0;
        lastParamCookie = nullptr;
        lastChannel = -1;
        lastMidiStatus = 0;
        lastEventTime = 0;
        lastFrames = 0;
        lastSteadyTime = -1;
        lastTempo = 0.0;
        lastPlaying = false;
        renderMode = -1;
        renderSetsOffMain = 0;
        allocateInProcess = false;
        offlineAllocations = liveAllocations = 0;
        latency = 0;
        tail = 0;
        sendNoteEnd = true;
        releaseFrames = 128;
        onePlugin = false;
        refuseActivate = false;
    }
};
