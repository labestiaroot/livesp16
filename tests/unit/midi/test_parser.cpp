// midi/Parser (plan §9.2): running status, realtime anywhere, system common, SysEx whole / chunked / aborted.
#include "midi/Parser.h"

#include <catch_amalgamated.hpp>

#include <vector>

namespace
{
struct Got
{
    std::vector<std::uint8_t> bytes;
    std::int64_t t;
    bool sysex, first, last, aborted;
};

std::vector<Got> parse(midi::Parser& p, std::vector<std::uint8_t> in, std::int64_t t = 0)
{
    std::vector<Got> out;
    p.feed(in, t, [&](const midi::Message& m) {
        out.push_back({{m.bytes.begin(), m.bytes.end()}, m.timeNs, m.kind == midi::Message::Kind::Sysex, m.first,
                       m.last, m.aborted});
    });
    return out;
}
} // namespace

TEST_CASE("parser: channel messages and running status")
{
    midi::Parser p;
    auto g = parse(p, {0x90, 60, 100, 62, 90, 0xC3, 5, 7, 0xB1, 7});
    REQUIRE(g.size() == 4);
    CHECK(g[0].bytes == std::vector<std::uint8_t> {0x90, 60, 100});
    CHECK(g[1].bytes == std::vector<std::uint8_t> {0x90, 62, 90}); // running status
    CHECK(g[2].bytes == std::vector<std::uint8_t> {0xC3, 5});
    CHECK(g[3].bytes == std::vector<std::uint8_t> {0xC3, 7});      // program change running status
    g = parse(p, {100});                                            // the CC's value in the next read
    REQUIRE(g.size() == 1);
    CHECK(g[0].bytes == std::vector<std::uint8_t> {0xB1, 7, 100});
}

TEST_CASE("parser: realtime bytes interleave without breaking a message or running status")
{
    midi::Parser p;
    auto g = parse(p, {0x90, 0xF8, 60, 0xFA, 100, 61, 0xFE, 101});
    REQUIRE(g.size() == 5);
    CHECK(g[0].bytes == std::vector<std::uint8_t> {0xF8});
    CHECK(g[1].bytes == std::vector<std::uint8_t> {0xFA});
    CHECK(g[2].bytes == std::vector<std::uint8_t> {0x90, 60, 100});
    CHECK(g[3].bytes == std::vector<std::uint8_t> {0xFE});
    CHECK(g[4].bytes == std::vector<std::uint8_t> {0x90, 61, 101});
    g = parse(p, {0xF9, 0xFD});
    CHECK(g.empty());
    CHECK(p.dropped() == 2);
}

TEST_CASE("parser: system common cancels running status; SPP, MTC, song select, tune request")
{
    midi::Parser p;
    auto g = parse(p, {0x90, 60, 100, 0xF2, 0x10, 0x02, 61, 100, 0xF1, 0x23, 0xF3, 4, 0xF6, 0xF4, 0xF7});
    REQUIRE(g.size() == 5);
    CHECK(g[1].bytes == std::vector<std::uint8_t> {0xF2, 0x10, 0x02});
    CHECK(g[2].bytes == std::vector<std::uint8_t> {0xF1, 0x23}); // 61 100 had no status: dropped
    CHECK(g[3].bytes == std::vector<std::uint8_t> {0xF3, 4});
    CHECK(g[4].bytes == std::vector<std::uint8_t> {0xF6});
    CHECK(p.dropped() == 4); // 61, 100, F4, stray F7
}

TEST_CASE("parser: a message cut short by a new status is dropped")
{
    midi::Parser p;
    auto g = parse(p, {0x90, 60, 0x80, 60, 0});
    REQUIRE(g.size() == 1);
    CHECK(g[0].bytes == std::vector<std::uint8_t> {0x80, 60, 0});
    CHECK(p.dropped() == 1);
}

TEST_CASE("parser: SysEx is emitted whole with the time of its first byte, realtime may cut in")
{
    midi::Parser p;
    auto g = parse(p, {0xF0, 0x7E, 0x7F}, 1000);
    CHECK(g.empty());
    g = parse(p, {0xF8, 0x06, 0x01, 0xF7, 0x90, 1, 2}, 2000);
    REQUIRE(g.size() == 3);
    CHECK(g[0].bytes == std::vector<std::uint8_t> {0xF8});
    CHECK(g[1].sysex);
    CHECK(g[1].first);
    CHECK(g[1].last);
    CHECK_FALSE(g[1].aborted);
    CHECK(g[1].t == 1000);
    CHECK(g[1].bytes == std::vector<std::uint8_t> {0xF0, 0x7E, 0x7F, 0x06, 0x01, 0xF7});
    CHECK(g[2].bytes == std::vector<std::uint8_t> {0x90, 1, 2}); // SysEx cancelled no running status of its own
}

TEST_CASE("parser: a long SysEx comes in chunks, first and last flagged")
{
    midi::Parser p;
    std::vector<std::uint8_t> in {0xF0};
    for (int i = 0; i < 600; ++i)
        in.push_back(static_cast<std::uint8_t>(i & 0x7F));
    in.push_back(0xF7);
    auto g = parse(p, in);
    REQUIRE(g.size() == 3);
    std::size_t total = 0;
    for (const auto& c : g)
    {
        CHECK(c.sysex);
        total += c.bytes.size();
    }
    CHECK(total == 602);
    CHECK(g[0].first);
    CHECK_FALSE(g[0].last);
    CHECK_FALSE(g[1].first);
    CHECK(g[2].last);
    CHECK(g[0].bytes.size() == midi::Parser::kSysexChunk);
}

TEST_CASE("parser: a status inside a SysEx aborts it and starts its own message")
{
    midi::Parser p;
    auto g = parse(p, {0xF0, 0x41, 0x10, 0x90, 60, 100});
    REQUIRE(g.size() == 2);
    CHECK(g[0].sysex);
    CHECK(g[0].aborted);
    CHECK(g[0].last);
    CHECK(g[1].bytes == std::vector<std::uint8_t> {0x90, 60, 100});
    CHECK(p.sysexAborted() == 1);
}
