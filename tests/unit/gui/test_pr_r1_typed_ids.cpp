// PR-R1 forensic: MeterBusId typed dispatch through EngineFeeds and Meter.
#include "gui/core/Feeds.h"
#include "gui/core/UiState.h"
#include "gui/widgets/Meter.h"
#include "params/Ids.h"

#include <catch_amalgamated.hpp>

#include <cmath>

TEST_CASE("pr_r1: MeterBusId feeds and Meter dispatch for all valid enum values", "[gui][pr_r1]")
{
    gui::EngineFeeds feeds;
    gui::UiState st;
    st.masterGain = 0.5f;

    gui::MeterSnapshot snap {};
    snap.masterPeak = {0.25f, 0.5f};
    snap.sendPeak = {0.1f, 0.2f};
    snap.sendBPeak = {0.3f, 0.4f};
    snap.headphonePeak = {0.6f, 0.7f};
    feeds.supply(snap, {});
    feeds.poll(1000.0, &st);

    // Feeds::bus typed access for every valid MeterBusId.
    for (std::size_t i = 0; i < params::kMeterBusCount; ++i)
    {
        const auto id = static_cast<params::MeterBusId>(i);
        INFO(i);
        const auto& lvl = feeds.bus(id);
        // sanity: non-silent levels populated from supplied snapshot
        CHECK(lvl.db[0] > -120.0f);
        CHECK(lvl.db[1] > -120.0f);
        // peak hold populated
        CHECK(feeds.busPeakHoldDb(id) >= -120.0f);
    }

    // Meter::bus captions and deterministic dispatch.
    const char* captions[] = {"MASTER", "SEND", "SEND B", "HP"};
    for (std::size_t i = 0; i < params::kMeterBusCount; ++i)
    {
        const auto id = static_cast<params::MeterBusId>(i);
        INFO(i);
        const auto m = gui::Meter::bus(id, &feeds, &st, 1000.0);
        CHECK(m.caption == std::string_view(captions[i]));
    }

    // string-boundary wrapper resolves known names.
    CHECK(gui::Meter::bus("master", &feeds, &st, 1000.0).caption == "MASTER");
    CHECK(gui::Meter::bus("sendB", &feeds, &st, 1000.0).caption == "SEND B");
    // unknown binds falls back to Master.
    CHECK(gui::Meter::bus("nope", &feeds, &st, 1000.0).caption == "MASTER");

    // Meter constructor with typed id and string binds both work.
    gui::Meter m1({0, 0, 48, 400}, params::MeterBusId::Headphone, &st, &feeds);
    gui::Meter m2({0, 0, 48, 400}, "send", &st, &feeds);
    (void)m1; (void)m2;
}
