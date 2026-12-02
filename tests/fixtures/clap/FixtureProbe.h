// What the effect fixture (EffectFixture.cpp) saw its host do, for the CLAP rule tests (test_clap_host_rules.cpp). A
// test opens the fixture library itself (base::os::DynLib), which keeps the library and these counts loaded for the
// whole test, and reads them through the exported clap_fixture_probe(). The counts only grow; the live ones
// (instances, processing, heldKeys) come back to their earlier value once the host is done.
#pragma once

#include <atomic>
#include <cstdint>

struct ClapFixtureProbe
{
    std::atomic<int> inits = 0, deinits = 0;
    std::atomic<int> refusedInits = 0;             // init again before deinit: refused, as a pre-1.2 library may
    std::atomic<int> deinitsWithLiveInstances = 0; // deinit while plug-ins of the library still exist
    std::atomic<int> strayDeinits = 0;             // deinit with no init before it
    std::atomic<int> instances = 0;                // created and not yet destroyed
    std::atomic<int> processing = 0;               // instances between start_processing and stop_processing
    std::atomic<int> starts = 0, stops = 0;
    std::atomic<int> outOfTurn = 0;   // start / stop_processing or process() in a state CLAP forbids them in
    std::atomic<int> wrongThread = 0; // a call off the thread CLAP gives it (asked through the host's thread-check)
    std::atomic<bool> refuseStarts = false;    // set by a test: start_processing fails
    std::atomic<bool> refuseActivates = false; // set by a test: activate fails
    // Set by a test: the next process() sets the gain itself and reports it (an output event), as its interface would.
    std::atomic<int> outputGain = -1;
    std::atomic<int> processCalls = 0;
    std::atomic<int> activeFlushes = 0;         // params.flush on an active instance (CLAP: the audio thread's)
    std::atomic<int> activeFlushesOffAudio = 0; // … of them not on the audio thread
    std::atomic<int> inactiveFlushes = 0;       // params.flush while inactive (the main thread's)
    // Set by a test: an active instance's params.flush waits (inFlush) until it is cleared, so the test can act on the
    // host while the audio thread is inside the plug-in. A deactivate meanwhile counts as outOfTurn.
    std::atomic<bool> holdFlush = false, inFlush = false;
    std::atomic<int> heldKeys = 0;              // instrument keys a NOTE_ON holds until their NOTE_OFF or a choke
    std::atomic<int> noteOns = 0, chokes = 0;
    // The last process() call's transport as a plug-in that follows its flags reads it (0 when not declared).
    std::atomic<double> tempo = 0.0;
    std::atomic<int> tsigNum = 0, tsigDenom = 0;
    std::atomic<bool> playing = false;
    std::atomic<const void*> host = nullptr; // the newest instance's clap_host_t (clap_fixture_request_flush)
    // test.mono's org.sixteen.screen/2 (main thread): opens, closes, renders, touches and selector input, the last
    // touch's pixel.
    std::atomic<int> screenOpens = 0, screenCloses = 0, screenRenders = 0, screenTouches = 0, screenSelector = 0;
    std::atomic<int> touchX = -1, touchY = -1;
};

// The probe and "the plug-in's own interface changed a parameter": request_flush on the newest instance's host.
using ClapFixtureProbeFn = ClapFixtureProbe* (*)();
using ClapFixtureRequestFlushFn = void (*)();
