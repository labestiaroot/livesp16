// hal::LoadMeter: the DSP load of a period thread, the last period and the average the message thread takes once a
// second.
#include "hal/Audio.h"

#include <catch_amalgamated.hpp>

TEST_CASE("load meter: no period yet")
{
    hal::LoadMeter m;
    REQUIRE(m.last() == 0.0f);
    REQUIRE(m.take() < 0);
}

TEST_CASE("load meter: take is the average since the previous take, weighted by time")
{
    hal::LoadMeter m;
    m.record(300'000, 1'000'000);
    m.record(1'500'000, 1'000'000); // one period over its slot: the queue absorbs it, the average stays under 100 %
    m.record(200'000, 1'000'000);
    REQUIRE(m.last() == Catch::Approx(0.2f));
    REQUIRE(m.take() == Catch::Approx(2.0f / 3.0f));
    REQUIRE(m.take() < 0); // a new window: nothing ran since
    m.record(0, 1'000'000); // an idle period is a period: 0, not unknown
    REQUIRE(m.take() == 0.0f);
    m.record(100'000, 1'000'000); // a short and a long period: by time, not by period
    m.record(1'900'000, 3'000'000);
    REQUIRE(m.take() == Catch::Approx(0.5f));
}

TEST_CASE("load meter: a negative time counts as 0, a zero period is ignored")
{
    hal::LoadMeter m;
    m.record(-5, 1'000'000);
    REQUIRE(m.take() == 0.0f);
    m.record(1'000, 0);
    REQUIRE(m.take() < 0);
    m.record(50'000'000, 1'000'000); // a stall: last() clamps at 10 periods, the average is the real share
    REQUIRE(m.last() == Catch::Approx(10.0f));
    REQUIRE(m.take() == Catch::Approx(50.0f));
}
