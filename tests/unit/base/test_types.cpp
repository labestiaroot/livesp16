#include "base/FixedVector.h"
#include "base/Result.h"
#include "base/Types.h"

#include <catch_amalgamated.hpp>

#include <set>

using namespace base;

TEST_CASE("Index: default is none, numbers are 1-based, out of range is invalid")
{
    constexpr TrackIndex none;
    STATIC_REQUIRE(! none.valid());
    STATIC_REQUIRE(TrackIndex {0}.valid());
    STATIC_REQUIRE(TrackIndex {15}.valid());
    STATIC_REQUIRE(! TrackIndex {16}.valid());
    STATIC_REQUIRE(TrackIndex::fromNumber(3).value() == 2);
    STATIC_REQUIRE(TrackIndex {2}.number() == 3);
    STATIC_REQUIRE(KnobIndex::kCount == 6);
}

TEST_CASE("Index: all<> visits every value once in order")
{
    int expected = 0;
    for (auto s : all<SceneIndex>())
        REQUIRE(s.value() == expected++);
    REQUIRE(expected == kScenes);
}

TEST_CASE("Scope: kinds and dense keys are unique")
{
    STATIC_REQUIRE(Scope::project().isProject());
    STATIC_REQUIRE(Scope::ofScene(SceneIndex {3}).isScene());
    STATIC_REQUIRE(Scope::ofTrack(SceneIndex {3}, TrackIndex {4}).isTrack());

    std::set<int> keys {Scope::project().key()};
    for (auto s : all<SceneIndex>())
    {
        keys.insert(Scope::ofScene(s).key());
        for (auto t : all<TrackIndex>())
            keys.insert(Scope::ofTrack(s, t).key());
    }
    REQUIRE(keys.size() == static_cast<std::size_t>(Scope::kKeys));
    REQUIRE(*keys.rbegin() == Scope::kKeys - 1);
}

TEST_CASE("Units: semitones to cents, ticks to quarters")
{
    STATIC_REQUIRE(Semitones {-12}.cents().value == -1200.0f);
    STATIC_REQUIRE(Ppq::ofTicks(48).quarters() == 2.0);
}

TEST_CASE("FixedVector: bounded, no allocation")
{
    FixedVector<int, 3> v;
    REQUIRE(v.push_back(1));
    REQUIRE(v.push_back(2));
    REQUIRE(v.push_back(3));
    REQUIRE_FALSE(v.push_back(4));
    REQUIRE(v.full());
    v.eraseUnordered(0);
    REQUIRE(v.size() == 2);
    REQUIRE(v[0] == 3);
    int sum = 0;
    for (int x : v)
        sum += x;
    REQUIRE(sum == 5);
}

TEST_CASE("Result: value or error")
{
    Result<int> good = 4;
    REQUIRE(good.ok());
    REQUIRE(good.value() == 4);
    auto bad = Result<int>::failure("Could not open", "errno 2");
    REQUIRE_FALSE(bad);
    REQUIRE(bad.error().message == "Could not open");
    Result<void> fine;
    REQUIRE(fine.ok());
}
