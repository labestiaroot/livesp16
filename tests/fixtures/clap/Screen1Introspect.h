// What the org.sixteen.screen/1 fixture (Screen1Fixture.cpp) saw, read by the tests through a private extension (the
// fixture is loaded into the test process, so the struct is shared memory). One set for every instance.
#pragma once

#include <atomic>
#include <cstdint>
#include <initializer_list>

#define SCREEN1_EXT_INTROSPECT "org.freesp16.test.screen1-introspect"

struct Screen1Introspect
{
    static constexpr int kParams = 8; // Cutoff 10, Reso 11, Drive 12, Mode 13, Level 14, Pan 15, Delay 16, Meter 17

    // The plug-in's values (index = id − 10), set by events and by its screen; reset to the defaults by init().
    std::atomic<double> values[kParams] = {};
    std::atomic<int> valueEvents[kParams] = {}; // PARAM_VALUE events per parameter (process and flush)
    std::atomic<int> flushes = 0, processes = 0;
    // /1 calls
    std::atomic<int> opens = 0, closes = 0, renders = 0, fullRenders = 0, touches = 0, knobReads = 0;
    std::atomic<int> width = 0, height = 0, stride = 0;
    std::atomic<std::uint32_t> nowMs = 0;
    std::atomic<bool> animate = false; // every render changes the picture
    // /2 calls (test.screen12)
    std::atomic<int> renders2 = 0;

    void resetValues() noexcept;
    void reset() noexcept
    {
        for (auto& v : valueEvents)
            v = 0;
        for (auto* a : {&flushes, &processes, &opens, &closes, &renders, &fullRenders, &touches, &knobReads, &width,
                        &height, &stride, &renders2})
            *a = 0;
        nowMs = 0;
        animate = false;
    }
};
