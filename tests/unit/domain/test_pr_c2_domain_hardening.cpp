#include "domain/Arrangement.h"
#include "domain/SampleEdits.h"
#include "edit/CommandBus.h"
#include "model/Project.h"

#include <catch_amalgamated.hpp>

TEST_CASE("SampleEdits: assignSample keepRegion clamps loopStart into region (DD-P1-10)", "[domain][sample][pr_c2]")
{
    auto p = model::newProject();
    auto& pb = p->scenes[1].tracks[2].playback;
    pb.sample = "sha256:old";
    pb.start = 100;
    pb.length = 50;
    pb.loopStart = 10; // below start

    edit::CommandBus bus(std::move(p));
    domain::SampleLoad load;
    load.ref = model::SampleRef {"sha256:new", "$Lib/a.wav", "a", {}};
    load.frames = 1000;
    load.keepRegion = true;

    REQUIRE(domain::assignSample(bus, 1, 2, load));
    const auto& after = bus.project().scenes[1].tracks[2].playback;
    CHECK(after.start == 100);
    CHECK(after.length == 50);
    CHECK(after.loopStart == 100);
    CHECK(after.sample == "sha256:new");

    // upper bound: loopStart beyond region end
    auto p2 = model::newProject();
    auto& pb2 = p2->scenes[0].tracks[0].playback;
    pb2.sample = "sha256:old2";
    pb2.start = 100;
    pb2.length = 50;
    pb2.loopStart = 999;
    edit::CommandBus bus2(std::move(p2));
    domain::SampleLoad load2;
    load2.ref = model::SampleRef {"sha256:new2", "$Lib/b.wav", "b", {}};
    load2.frames = 1000;
    load2.keepRegion = true;
    REQUIRE(domain::assignSample(bus2, 0, 0, load2));
    CHECK(bus2.project().scenes[0].tracks[0].playback.loopStart == 150);
}

TEST_CASE("Arrangement: clear undo sizeBytes uses element size not capacity (DD-P1-10)", "[domain][arrangement][pr_c2]")
{
    auto p = model::newProject();
    p->arrangement.sections.clear();
    for (int i = 0; i < 5; ++i)
        p->arrangement.sections.push_back(domain::arrangement::rowOf(i % base::kScenes, i % base::kPatterns));
    p->arrangement.sections.reserve(64); // inflate capacity; size must still drive accounting

    auto cmd = domain::arrangement::clear(*p);
    REQUIRE(cmd != nullptr);
    auto inv = cmd->inverse(*p);
    REQUIRE(inv != nullptr);

    const auto invBytes = inv->sizeBytes();

    auto pSmall = model::newProject();
    pSmall->arrangement.sections.clear();
    for (int i = 0; i < 3; ++i)
        pSmall->arrangement.sections.push_back(domain::arrangement::rowOf(i % base::kScenes, i % base::kPatterns));
    pSmall->arrangement.sections.reserve(64);
    auto invSmall = domain::arrangement::clear(*pSmall)->inverse(*pSmall);
    REQUIRE(invSmall != nullptr);
    const auto invSmallBytes = invSmall->sizeBytes();

    CHECK(invBytes > invSmallBytes);
    CHECK(invBytes - invSmallBytes == 2 * sizeof(model::Section));

    // the command itself holds empty rows (clear target)
    CHECK(cmd->sizeBytes() <= invSmallBytes);
}
