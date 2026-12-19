// PR-C0b P2-002: StretcherBank::select() with an invalid backend name returns false without corrupting the
// selected backend (the selection is only committed after a successful build), and a valid backend can be
// selected right after — both before prepare() and on a prepared bank whose set is already installed.
#include "engine/voice/stretch/StretcherBank.h"

#include <catch_amalgamated.hpp>

#include <string>
#include <vector>

using engine::voice::stretch::StretcherBank;

TEST_CASE("PR-C0b: StretcherBank::select rejects an invalid backend without corrupting selected() (prepared)",
          "[engine][pr-c0b][stretch]")
{
    StretcherBank bank;
    bank.prepare(44100.0, 64);
    REQUIRE(bank.selected() == std::string(StretcherBank::kDefaultBackend));
    REQUIRE(bank.installedName() == StretcherBank::kDefaultBackend);

    std::vector<std::string> lines;
    CHECK_FALSE(bank.select("no-such-backend", [&](const std::string& line) { lines.push_back(line); }));
    CHECK(bank.selected() == std::string(StretcherBank::kDefaultBackend)); // not corrupted by the failed select
    REQUIRE(lines.size() == 1);
    CHECK(lines[0].find("unknown, keeping wsola") != std::string::npos);

    CHECK_FALSE(bank.select(""));
    CHECK(bank.selected() == std::string(StretcherBank::kDefaultBackend));

    bank.beginBlock({}); // the installed set is still the default backend's
    CHECK(bank.installedName() == StretcherBank::kDefaultBackend);
    CHECK(bank.lane(0) != nullptr);

    // A valid backend right after the failures installs cleanly.
    REQUIRE(bank.select("pvoc"));
    CHECK(bank.selected() == std::string("pvoc"));
    bank.beginBlock({});
    CHECK(bank.installedName() == std::string("pvoc"));
    CHECK(bank.lane(0) != nullptr);
    bank.collect();
}

TEST_CASE("PR-C0b: StretcherBank::select rejects an invalid backend before prepare, then accepts a valid one",
          "[engine][pr-c0b][stretch][preselect]")
{
    StretcherBank bank;
    CHECK_FALSE(bank.select("bogus-backend"));
    CHECK(bank.selected() == std::string(StretcherBank::kDefaultBackend));

    REQUIRE(bank.select("none"));
    CHECK(bank.selected() == std::string("none"));

    bank.prepare(44100.0, 64); // builds the (validly) selected backend
    CHECK(bank.installedName() == std::string("none"));
    CHECK(bank.lane(0) == nullptr); // "none": MASTER TEMPO plays as RESAMPLE
}
