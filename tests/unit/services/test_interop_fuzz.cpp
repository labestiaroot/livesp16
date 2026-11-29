// Damaged stock inputs (ported from v1's interop fuzz suite, NFR-011): byte flips, truncation, insertions,
// length-field damage and duplicated chunks in the container; wrong var types, missing / duplicate / renamed nodes in
// the tree; damaged step matrices, arrangement sections and .wav.dat sidecars. Each must give a Result error or a
// valid import — never a crash, a hang or an unbounded allocation (the sanitizer builds check the last two).
// Deterministic seeds; time-bounded per target: INTEROP_FUZZ_SECONDS=600 for a local soak (default 2 s, with a small
// minimum of runs so a slow emulator still exercises every target).
#include "base/os/Time.h"
#include "services/interop/sp16/Importer.h"
#include "services/interop/sp16/StepMatrix.h"
#include "services/interop/sp16/StockDisk.h"

#include "InteropFixtures.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <cstdlib>
#include <random>

using namespace services::interop::sp16;

namespace
{
double budgetSeconds()
{
    if (const char* s = std::getenv("INTEROP_FUZZ_SECONDS"))
        return std::max(0.1, std::atof(s));
    return 2.0;
}

struct Budget
{
    std::int64_t end;
    int minRuns;
    Budget(int minimum) : end(base::os::monotonicNs() + static_cast<std::int64_t>(budgetSeconds() * 1e9)), minRuns(minimum) {}
    bool more(int runs) const { return runs < minRuns || base::os::monotonicNs() < end; }
};

struct Rng
{
    std::mt19937 g;
    explicit Rng(unsigned seed) : g(seed) {}
    int below(int n) { return n <= 0 ? 0 : static_cast<int>(g() % static_cast<unsigned>(n)); }
    bool coin() { return (g() & 1u) != 0; }
    std::byte byte() { return static_cast<std::byte>(g() & 0xFFu); }
};

void mutate(std::vector<std::byte>& d, Rng& rnd)
{
    if (d.empty())
    {
        d.push_back(rnd.byte());
        return;
    }
    const auto at = static_cast<std::size_t>(rnd.below(static_cast<int>(d.size())));
    switch (rnd.below(6))
    {
        case 0: // flip a few bits
            for (int k = 0, n = 1 + rnd.below(8); k < n; ++k)
                d[static_cast<std::size_t>(rnd.below(static_cast<int>(d.size())))] ^=
                    static_cast<std::byte>(1 << rnd.below(8));
            break;
        case 1: d.resize(at); break; // truncate
        case 2:                      // insert random bytes
            for (int k = 0, n = 1 + rnd.below(16); k < n; ++k)
                d.insert(d.begin() + static_cast<std::ptrdiff_t>(at), rnd.byte());
            break;
        case 3: // an extreme compressed int / length byte
            d[at] = static_cast<std::byte>(rnd.coin() ? 0x84 : (rnd.coin() ? 0x04 : 0xff));
            if (at + 4 < d.size())
                for (std::size_t k = 1; k <= 4; ++k)
                    d[at + k] = std::byte {0xff};
            break;
        case 4: // duplicate a chunk
        {
            const auto n = std::min<std::size_t>(d.size() - at, 1 + static_cast<std::size_t>(rnd.below(64)));
            const std::vector<std::byte> chunk(d.begin() + static_cast<std::ptrdiff_t>(at),
                                               d.begin() + static_cast<std::ptrdiff_t>(at + n));
            d.insert(d.begin() + static_cast<std::ptrdiff_t>(at), chunk.begin(), chunk.end());
            break;
        }
        default: d[at] = std::byte {0}; break; // a NUL where a name was
    }
}

// Tree-level damage the byte mutator rarely reaches.
void mutateTree(Node& n, Rng& rnd, int depth = 0)
{
    if (! n.props.empty() && rnd.below(4) == 0)
    {
        auto& v = n.props[static_cast<std::size_t>(rnd.below(static_cast<int>(n.props.size())))].second;
        switch (rnd.below(8))
        {
            case 0: v = Var::ofString("?" + std::to_string(rnd.g())); break;
            case 1: v = Var::ofInt(static_cast<std::int32_t>(rnd.g())); break;
            case 2: v = Var::ofDouble(rnd.coin() ? 1e300 : -1e300); break;
            case 3: v = Var {}; break;
            case 4: v = Var::ofArray({Var::ofInt(1), Var::ofArray({})}); break;
            case 5: v = Var::ofBinary(std::vector<std::byte>(static_cast<std::size_t>(rnd.below(64)))); break;
            case 6: v = Var::ofDouble(rnd.coin() ? std::numeric_limits<double>::quiet_NaN()
                                                 : std::numeric_limits<double>::infinity());
                break;
            default: v = Var::ofInt64(static_cast<std::int64_t>((std::uint64_t {rnd.g()} << 32) | rnd.g())); break;
        }
    }
    if (! n.children.empty() && rnd.below(16) == 0)
    {
        const auto k = static_cast<std::size_t>(rnd.below(static_cast<int>(n.children.size())));
        switch (rnd.below(3))
        {
            case 0: n.children.erase(n.children.begin() + static_cast<std::ptrdiff_t>(k)); break;
            case 1: n.children.push_back(n.children[k]); break;
            default: n.children[k].type += std::to_string(rnd.below(300)); break;
        }
    }
    if (depth < 6)
        for (auto& c : n.children)
            if (rnd.below(3) == 0)
                mutateTree(c, rnd, depth + 1);
}

// An import either fails or gives a project (no resolver: every sample missing).
int importOne(const Node& tree)
{
    auto r = importTree(tree);
    if (r)
        REQUIRE(r.value().project != nullptr);
    return r ? 1 : 0;
}
} // namespace

TEST_CASE("fuzz prj_container: damaged container bytes", "[services][interop][fuzz]")
{
    INTEROP_FIXTURE(g, "full");
    const auto seed = interop_test::bytesOf(g.prj);
    auto base = readContainer(seed);
    REQUIRE(base);
    // The inflated payload: damaged there and re-wrapped with a valid zlib stream, the damage reaches the tree
    // decoder and the importer (damage to the compressed bytes almost always stops at the Adler-32 check).
    const auto payload = encodeTree(base.value());
    const auto magic = asBytes(kContainerMagic);
    Rng rnd(1234);
    const Budget budget(20);
    int runs = 0, decoded = 0;
    while (budget.more(runs))
    {
        std::vector<std::byte> d;
        if (rnd.coin())
        {
            d = seed;
            for (int k = 0, n = 1 + rnd.below(3); k < n; ++k)
                mutate(d, rnd);
        }
        else
        {
            auto inner = payload;
            for (int k = 0, n = 1 + rnd.below(3); k < n; ++k)
                mutate(inner, rnd);
            const auto z = deflateZlib(inner, kOuterLevel);
            d.assign(magic.begin(), magic.end());
            d.insert(d.end(), z.begin(), z.end());
        }
        if (auto tree = readContainer(d))
            decoded += importOne(tree.value());
        ++runs;
    }
    INFO("runs " << runs << ", decoded " << decoded);
    CHECK(runs >= 20);
}

TEST_CASE("fuzz prj_tree: damaged trees, re-encoded and imported", "[services][interop][fuzz]")
{
    INTEROP_FIXTURE(g, "midi");
    auto base = readContainer(interop_test::bytesOf(g.prj));
    REQUIRE(base);
    const auto tree = encodeTree(base.value());
    Rng rnd(99);
    const Budget budget(20);
    int runs = 0, imported = 0;
    while (budget.more(runs))
    {
        if (rnd.coin())
        {
            auto d = tree;
            mutate(d, rnd);
            if (auto t = decodeTree(d))
                imported += importOne(t.value());
        }
        else
        {
            Node n = base.value();
            mutateTree(n, rnd);
            imported += importOne(n);
            CHECK(decodeTree(encodeTree(n))); // the encoder takes whatever the importer survived
        }
        ++runs;
    }
    INFO("runs " << runs << ", imported " << imported);
    CHECK(imported > 0);
}

TEST_CASE("fuzz prj_steps: damaged step matrices and sections, every StepData version", "[services][interop][fuzz]")
{
    std::vector<StepRecord> recs(static_cast<std::size_t>(kStepCount * kTrackCount), StepRecord::emptyRecord());
    recs[17].trigger = 3;
    recs[17].value2 = 17;
    recs[17].slots[4] = LockWord::unpack(0x00123404u);
    const auto raw = encodeStepsRaw(recs);
    Rng rnd(7);
    const Budget budget(30);
    int runs = 0;
    while (budget.more(runs))
    {
        auto d = raw;
        if (rnd.below(4) == 0)
            mutate(d, rnd); // the size changes too
        else
            for (int k = 0, n = 1 + rnd.below(64); k < n; ++k) // in-place word damage keeps the size
                d[static_cast<std::size_t>(rnd.below(static_cast<int>(d.size())))] = rnd.byte();
        Node pat;
        pat.type = "PatternData" + std::to_string(rnd.below(40));
        pat.props = {{"Steps", Var::ofBinary(deflateZlib(d, kInnerLevel))}, {"Length", Var::ofInt(rnd.below(200) - 50)}};
        Node scene;
        scene.type = "SceneData" + std::to_string(rnd.below(18));
        scene.children = {pat};
        Node root;
        root.type = "ProjectData";
        root.props = {{"versionNo", Var::ofInt(rnd.below(5))}}; // layouts 1–3 and two that are not
        root.children = {scene};
        CHECK(importOne(root) == 1);
        for (int v = 0; v <= 4; ++v)
            (void) readSteps(deflateZlib(d, kInnerLevel), v);
        (void) decodeSections(deflateZlib(std::span(d).first(std::min(d.size(), kSectionsBytes)), kInnerLevel));
        auto bad = deflateZlib(d, kInnerLevel);
        mutate(bad, rnd);
        (void) decodeSteps(bad);
        (void) readSteps(bad, 1 + rnd.below(3));
        ++runs;
    }
    CHECK(runs >= 30);
}

TEST_CASE("fuzz prj_wavdat: damaged sidecars", "[services][interop][fuzz]")
{
    INTEROP_FIXTURE(g, "basic");
    const auto seed = interop_test::bytesOf(g.diskRoot / "Samples" / "kick.wav.dat");
    REQUIRE(parseWavDat(seed));
    Rng rnd(5);
    const Budget budget(500);
    int runs = 0;
    while (budget.more(runs))
    {
        auto d = seed;
        for (int k = 0, n = 1 + rnd.below(4); k < n; ++k)
            mutate(d, rnd);
        (void) parseWavDat(d);
        ++runs;
    }
    CHECK(runs >= 500);
}
