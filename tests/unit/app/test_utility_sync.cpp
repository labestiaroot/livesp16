// app/UtilitySync: the touch strip's USER sets (targets, BOTTOM / TOP VALUE), STRIP ACTS ON, METRONOME VOLUME and
// RESTART FX LFOS ON PLAY reach the engine; only the differences are posted, undo included (RIB-004, SET-*).
#include "app/EngineHost.h"
#include "app/SettingsValues.h"
#include "app/UiRouter.h"
#include "app/UtilitySync.h"
#include "app/views/Areas.h"
#include "domain/SystemSettings.h"
#include "edit/CommandBus.h"
#include "gui/screens/utility/SettingsList.h"
#include "gui/screens/utility/UtilityView.h"
#include "params/Params.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <cfloat>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <limits>
#include <sstream>
#include <string>
#include <vector>

TEST_CASE("UtilitySync: ribbon user sets and the engine-side preferences")
{
    app::EngineHost engine(2, 0, 44100.0);
    app::SettingsValues settings;
    edit::CommandBus bus;
    settings.attachProject(&bus);
    app::UtilitySync sync(engine.bridge(), settings, &bus);
    const auto step = [&] {
        sync.frame();
        engine.engine().processBlock();
    };
    step();
    const auto& ribbon = engine.engine().ribbon();
    CHECK(ribbon.item(0, 0).target == engine::mod::kNoDest);

    namespace sys = domain::system;
    REQUIRE(sys::assignRibbonItem(bus, 1, 0, "playback.pitch"));
    REQUIRE(sys::assignRibbonItem(bus, 1, 1, "no.such.key")); // unknown targets stay empty in the engine
    settings.set("ribbon.userTop", 8, 0.75f);                 // USER2 place 1, through the settings layer
    sys::setRibbonRange(bus, 1, 0, false, 0.25);
    const auto before = sync.posts();
    step();
    CHECK(sync.posts() - before == 3);
    CHECK(ribbon.item(1, 0).target == params::find("playback.pitch")->id);
    CHECK(ribbon.item(1, 0).bottom01 == 0.25f);
    CHECK(ribbon.item(1, 0).top01 == 0.75f);
    CHECK(ribbon.item(1, 1).target == engine::mod::kNoDest);

    bus.undo(); // the bottom
    step();
    CHECK(ribbon.item(1, 0).bottom01 == 0.0f);

    settings.set("ribbon.applyTo", 0, 2);
    settings.set("transport.metronomeVolume", 0, 64);
    step();
    const auto idle = sync.posts();
    step();
    CHECK(sync.posts() == idle);
    CHECK(sync.wanted().applyTo == 2);
    CHECK(sync.wanted().metronomeVolume == 64);

    // REPEAT ZONES & REPEAT PRIORITY forward to EngineBridge (RibbonRepeatZones, RibbonRepeatPriority).
    CHECK(ribbon.repeatZones() == model::ribbon::RepeatZones::Four);
    CHECK(ribbon.repeatPriority() == model::ribbon::RepeatPriority::HeldFirst);
    settings.set("ribbon.repeatZones", 0, 2);    // Eight
    settings.set("ribbon.repeatPriority", 0, 1); // ModeOnly
    const auto beforeRepeat = sync.posts();
    step();
    CHECK(sync.posts() - beforeRepeat == 2);
    CHECK(sync.wanted().repeatZones == 2);
    CHECK(sync.wanted().repeatPriority == 1);
    CHECK(ribbon.repeatZones() == model::ribbon::RepeatZones::Eight);
    CHECK(ribbon.repeatPriority() == model::ribbon::RepeatPriority::ModeOnly);
    const auto afterRepeat = sync.posts();
    step();
    CHECK(sync.posts() == afterRepeat);
}


TEST_CASE("UtilitySync: transport.metronomeMonitor reaches MetronomePhonesOnly", "[app][utility][hf2]")
{
    // Initial sync with value 2 -> MetronomePhonesOnly true.
    {
        app::EngineHost engine(2, 0, 44100.0);
        app::SettingsValues settings;
        edit::CommandBus bus;
        settings.attachProject(&bus);
        settings.set("transport.metronomeMonitor", 0, 2);
        app::UtilitySync sync(engine.bridge(), settings, &bus);
        sync.frame();
        engine.engine().processBlock();
        CHECK(sync.wanted().metronomeMonitor == 2);
        CHECK(engine.engine().metronomePhonesOnly());
    }
    // Initial sync with default 0 -> false.
    {
        app::EngineHost engine(2, 0, 44100.0);
        app::SettingsValues settings;
        edit::CommandBus bus;
        settings.attachProject(&bus);
        app::UtilitySync sync(engine.bridge(), settings, &bus);
        sync.frame();
        engine.engine().processBlock();
        CHECK(sync.wanted().metronomeMonitor == 0);
        CHECK_FALSE(engine.engine().metronomePhonesOnly());
    }
    // Live change 0 -> 2 -> 0.
    {
        app::EngineHost engine(2, 0, 44100.0);
        app::SettingsValues settings;
        edit::CommandBus bus;
        settings.attachProject(&bus);
        app::UtilitySync sync(engine.bridge(), settings, &bus);
        const auto step = [&] {
            sync.frame();
            engine.engine().processBlock();
        };
        step();
        CHECK_FALSE(engine.engine().metronomePhonesOnly());

        settings.set("transport.metronomeMonitor", 0, 2);
        const auto before = sync.posts();
        step();
        CHECK(sync.posts() - before == 1);
        CHECK(sync.wanted().metronomeMonitor == 2);
        CHECK(engine.engine().metronomePhonesOnly());

        settings.set("transport.metronomeMonitor", 0, 0);
        const auto before2 = sync.posts();
        step();
        CHECK(sync.posts() - before2 == 1);
        CHECK(sync.wanted().metronomeMonitor == 0);
        CHECK_FALSE(engine.engine().metronomePhonesOnly());
    }
}

TEST_CASE("UtilitySync: transport.metronomeMonitor posts MetronomeMonitor for modes 0/1/2 and browse.previewMonitor persists",
          "[app][utility][pr2][monitor]")
{
    app::EngineHost engine(2, 0, 44100.0);
    app::SettingsValues settings;
    edit::CommandBus bus;
    settings.attachProject(&bus);
    app::UtilitySync sync(engine.bridge(), settings, &bus);
    const auto step = [&] {
        sync.frame();
        engine.engine().processBlock();
    };

    // Browse persists/restores browse.previewMonitor via SettingsValues backend key.
    CHECK(settings.get("browse.previewMonitor", 0) == 0.0f);
    settings.set("browse.previewMonitor", 0, 1.0f);
    CHECK(settings.get("browse.previewMonitor", 0) == 1.0f);

    step();
    CHECK(engine.engine().metronomeMonitor() == 0);

    settings.set("transport.metronomeMonitor", 0, 1);
    const auto before1 = sync.posts();
    step();
    CHECK(sync.posts() - before1 == 1);
    CHECK(sync.wanted().metronomeMonitor == 1);
    CHECK(engine.engine().metronomeMonitor() == 1);

    settings.set("transport.metronomeMonitor", 0, 2);
    const auto before2 = sync.posts();
    step();
    CHECK(sync.posts() - before2 == 1);
    CHECK(sync.wanted().metronomeMonitor == 2);
    CHECK(engine.engine().metronomeMonitor() == 2);

    settings.set("transport.metronomeMonitor", 0, 0);
    const auto before0 = sync.posts();
    step();
    CHECK(sync.posts() - before0 == 1);
    CHECK(sync.wanted().metronomeMonitor == 0);
    CHECK(engine.engine().metronomeMonitor() == 0);
}

TEST_CASE("PR-1: audio.masterLimiter default false, persistence round-trip, NaN/Inf rejection, SettingsList AUDIO row, and Engine sync",
          "[app][utility][pr1][master-limiter]")
{
    namespace fs = std::filesystem;
    const auto dir = fs::path(APP_ARTIFACT_DIR) / "app" / "pr1-master-limiter";
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir);
    const auto file = dir / "settings.txt";

    // 1. Default false + spec metadata + SettingsList row (PR-C0b: MASTER LIMITER moved from PLAYBACK to AUDIO).
    {
        app::SettingsValues sv(file);
        CHECK_FALSE(sv.masterLimiter());
        CHECK(sv.get(domain::system::kMasterLimiterKey, 0) == 0.0f);
        const auto* sp = sv.spec(domain::system::kMasterLimiterKey);
        REQUIRE(sp != nullptr);
        CHECK(sp->label == "MASTER LIMITER");
        CHECK(sp->kind == gui::ColumnSpec::Kind::Bool);

        gui::screens::utility::UtilityView view;
        const auto playbackRows = gui::screens::utility::rowLabels("utility.playback", sv, &view);
        CHECK(std::find(playbackRows.begin(), playbackRows.end(), "MASTER LIMITER") == playbackRows.end()); // PR-C0b: moved out
        const auto audioRows = gui::screens::utility::rowLabels("utility.audio", sv, &view);
        CHECK(std::find(audioRows.begin(), audioRows.end(), "MASTER LIMITER") != audioRows.end());

        // 2. NaN / +Inf / -Inf rejected without mutating stored value.
        sv.set(domain::system::kMasterLimiterKey, 0, std::numeric_limits<float>::quiet_NaN());
        CHECK_FALSE(sv.masterLimiter());
        sv.set(domain::system::kMasterLimiterKey, 0, std::numeric_limits<float>::infinity());
        CHECK_FALSE(sv.masterLimiter());
        sv.set(domain::system::kMasterLimiterKey, 0, -std::numeric_limits<float>::infinity());
        CHECK_FALSE(sv.masterLimiter());

        // 3. Round-trip persistence true -> disk -> reload -> false -> disk -> reload.
        sv.setMasterLimiter(true);
        CHECK(sv.masterLimiter());
        CHECK(sv.get(domain::system::kMasterLimiterKey, 0) == 1.0f);
        REQUIRE(sv.save());
        CHECK_FALSE(fs::exists(fs::path(file.string() + ".tmp")));
    }
    {
        app::SettingsValues reloaded(file);
        CHECK(reloaded.masterLimiter());
        // Adversarial NaN/Inf after true keeps true intact.
        reloaded.set(domain::system::kMasterLimiterKey, 0, std::numeric_limits<float>::quiet_NaN());
        reloaded.set(domain::system::kMasterLimiterKey, 0, std::numeric_limits<float>::infinity());
        reloaded.set(domain::system::kMasterLimiterKey, 0, -std::numeric_limits<float>::infinity());
        CHECK(reloaded.masterLimiter());

        reloaded.setMasterLimiter(false);
        CHECK_FALSE(reloaded.masterLimiter());
        REQUIRE(reloaded.save());
        CHECK_FALSE(fs::exists(fs::path(file.string() + ".tmp")));
    }
    {
        app::SettingsValues reloadedOff(file);
        CHECK_FALSE(reloadedOff.masterLimiter());
    }

    // 4. Synchronization to EngineBridge ControlId::MasterLimiter -> Mixer GlobalParam::MasterLimiter.
    {
        app::EngineHost engine(2, 0, 44100.0);
        edit::CommandBus bus;
        app::SettingsValues settings;
        app::AppContext ctx;
        ctx.bus = &bus;
        ctx.engine = &engine;
        ctx.settings = &settings;
        app::UiRouter router;
        app::registerFrameArea(router, ctx);

        router.frame(1000.0);
        engine.engine().processBlock();
        CHECK(engine.engine().mixer().global(engine::mix::GlobalParam::MasterLimiter) == 0);

        settings.setMasterLimiter(true);
        router.frame(1100.0);
        engine.engine().processBlock();
        CHECK(engine.engine().mixer().global(engine::mix::GlobalParam::MasterLimiter) == 1);

        settings.setMasterLimiter(false);
        router.frame(1200.0);
        engine.engine().processBlock();
        CHECK(engine.engine().mixer().global(engine::mix::GlobalParam::MasterLimiter) == 0);
    }

    fs::remove_all(dir, ec);
}

TEST_CASE("PR-BL08: SettingsValues browse.* persistence round-trip, ephemeral keys, and boundary fuzzing",
          "[app][browse][ssot][pr-bl08]")
{
    namespace fs = std::filesystem;
    const auto dir = fs::path(APP_ARTIFACT_DIR) / "app" / "pr-bl08-settings";
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir);
    const auto file = dir / "settings.txt";

    const auto readRaw = [](const fs::path& p)
    {
        std::ifstream in(p, std::ios::binary);
        std::ostringstream oss;
        oss << in.rdbuf();
        return oss.str();
    };
    const auto countTmpFiles = [](const fs::path& d)
    {
        int count = 0;
        std::error_code iterEc;
        for (const auto& entry : fs::directory_iterator(d, iterEc))
            if (entry.path().extension() == ".tmp")
                ++count;
        return count;
    };

    struct KeyContract
    {
        std::string_view key;
        std::string_view label;
        gui::ColumnSpec::Kind kind;
        float minValue;
        float maxValue;
        float defaultValue;
        float cycle1;
        float cycle2;
    };
    constexpr std::array<KeyContract, 5> kPersistent {{
        {"browse.sort", "SORT", gui::ColumnSpec::Kind::Enum, 0.0f, 1.0f, 0.0f, 1.0f, 0.0f},
        {"browse.preview", "PREVIEW", gui::ColumnSpec::Kind::Bool, 0.0f, 1.0f, 1.0f, 0.0f, 1.0f},
        {"browse.previewVolume", "PREVIEW VOLUME", gui::ColumnSpec::Kind::Integer, 0.0f, 127.0f, 50.0f, 87.0f, 127.0f},
        {"browse.previewMonitor", "PREVIEW MONITOR", gui::ColumnSpec::Kind::Enum, 0.0f, 1.0f, 0.0f, 1.0f, 0.0f},
        {"browse.loadTo", "LOAD TO", gui::ColumnSpec::Kind::Enum, 0.0f, 2.0f, 0.0f, 2.0f, 1.0f},
    }};

    // 1. Defaults, spec metadata, formatters, ephemeral key rejection, and save/load round-trip.
    {
        app::SettingsValues sv(file);
        for (const auto& k : kPersistent)
        {
            INFO(k.key);
            const auto* sp = sv.spec(k.key);
            REQUIRE(sp != nullptr);
            CHECK(sp->label == k.label);
            CHECK(sp->kind == k.kind);
            CHECK(sp->minValue == k.minValue);
            CHECK(sp->maxValue == k.maxValue);
            CHECK(sv.get(k.key, 0) == k.defaultValue);
        }

        // Formatter labels match the browse contract.
        {
            char buf[48] {};
            CHECK(sv.spec("browse.sort")->formatValue(0.0f, buf, sizeof buf) > 0);
            CHECK(std::string(buf) == "A\xE2\x86\x92Z");
            CHECK(sv.spec("browse.sort")->formatValue(1.0f, buf, sizeof buf) > 0);
            CHECK(std::string(buf) == "Z\xE2\x86\x92" "A");
            CHECK(sv.spec("browse.preview")->formatValue(0.0f, buf, sizeof buf) > 0);
            CHECK(std::string(buf) == "OFF");
            CHECK(sv.spec("browse.preview")->formatValue(1.0f, buf, sizeof buf) > 0);
            CHECK(std::string(buf) == "ON");
            CHECK(sv.spec("browse.previewVolume")->formatValue(50.0f, buf, sizeof buf) > 0);
            CHECK(std::string(buf) == "50");
            CHECK(sv.spec("browse.previewMonitor")->formatValue(0.0f, buf, sizeof buf) > 0);
            CHECK(std::string(buf) == "Master + Headphones");
            CHECK(sv.spec("browse.previewMonitor")->formatValue(1.0f, buf, sizeof buf) > 0);
            CHECK(std::string(buf) == "Headphones");
            CHECK(sv.spec("browse.loadTo")->formatValue(0.0f, buf, sizeof buf) > 0);
            CHECK(std::string(buf) == "TRACK");
            CHECK(sv.spec("browse.loadTo")->formatValue(1.0f, buf, sizeof buf) > 0);
            CHECK(std::string(buf) == "SLICES");
            CHECK(sv.spec("browse.loadTo")->formatValue(2.0f, buf, sizeof buf) > 0);
            CHECK(std::string(buf) == "FOLDER \xE2\x86\x92 TRACKS");
        }

        // Ephemeral keys are not owned or persisted by SettingsValues.
        const auto revBeforeEphemeral = sv.revision();
        CHECK(sv.spec("browse.filterType") == nullptr);
        CHECK(sv.spec("browse.info") == nullptr);
        sv.set("browse.filterType", 0, 1.0f);
        sv.set("browse.info", 0, 3.5f);
        CHECK(sv.get("browse.filterType", 0) == 0.0f);
        CHECK(sv.get("browse.info", 0) == 0.0f);
        CHECK(sv.size() == 0);
        CHECK(sv.revision() == revBeforeEphemeral);

        for (const auto& k : kPersistent)
            sv.set(k.key, 0, k.cycle1);
        REQUIRE(sv.save());
        CHECK(sv.size() == kPersistent.size());
        CHECK(countTmpFiles(dir) == 0);
    }

    // 2. Reload into a clean SettingsValues recovers all 5 keys exactly; hostile non-finite writes leave disk intact.
    {
        app::SettingsValues reloaded(file);
        for (const auto& k : kPersistent)
        {
            INFO(k.key);
            CHECK(reloaded.get(k.key, 0) == k.cycle1);
        }
        CHECK(reloaded.get("browse.filterType", 0) == 0.0f);
        CHECK(reloaded.get("browse.info", 0) == 0.0f);

        const std::string rawBefore = readRaw(file);
        const auto revBefore = reloaded.revision();
        const std::array<float, 4> nonFinite {
            std::numeric_limits<float>::quiet_NaN(),
            std::numeric_limits<float>::signaling_NaN(),
            std::numeric_limits<float>::infinity(),
            -std::numeric_limits<float>::infinity(),
        };
        for (const auto& k : kPersistent)
        {
            for (const float bad : nonFinite)
            {
                reloaded.set(k.key, 0, bad);
                CHECK(std::isfinite(reloaded.get(k.key, 0)));
                CHECK(reloaded.get(k.key, 0) == k.cycle1);
            }
        }
        CHECK(reloaded.revision() == revBefore);
        CHECK(readRaw(file) == rawBefore);
        CHECK(countTmpFiles(dir) == 0);

        // 3. Out-of-range and exact boundary fuzzing clamps strictly into [min, max].
        for (const auto& k : kPersistent)
        {
            INFO(k.key);
            reloaded.set(k.key, 0, -FLT_MAX);
            CHECK(reloaded.get(k.key, 0) == k.minValue);
            reloaded.set(k.key, 0, -1e9f);
            CHECK(reloaded.get(k.key, 0) == k.minValue);
            reloaded.set(k.key, 0, -1.0f);
            CHECK(reloaded.get(k.key, 0) == k.minValue);
            reloaded.set(k.key, 0, k.minValue);
            CHECK(reloaded.get(k.key, 0) == k.minValue);
            reloaded.set(k.key, 0, k.maxValue);
            CHECK(reloaded.get(k.key, 0) == k.maxValue);
            reloaded.set(k.key, 0, k.maxValue + 1.0f);
            CHECK(reloaded.get(k.key, 0) == k.maxValue);
            reloaded.set(k.key, 0, 1e9f);
            CHECK(reloaded.get(k.key, 0) == k.maxValue);
            reloaded.set(k.key, 0, FLT_MAX);
            CHECK(reloaded.get(k.key, 0) == k.maxValue);
            reloaded.set(k.key, 0, k.maxValue + 0.5f);
            CHECK(reloaded.get(k.key, 0) == k.maxValue);
            reloaded.set(k.key, 0, k.minValue - 0.5f);
            CHECK(reloaded.get(k.key, 0) == k.minValue);
            reloaded.set(k.key, 0, k.cycle2);
        }
        REQUIRE(reloaded.save());
        CHECK(countTmpFiles(dir) == 0);
    }

    // 4. Second reload verifies updated values (including volume 0 and 127 boundaries).
    {
        app::SettingsValues reloaded2(file);
        for (const auto& k : kPersistent)
        {
            INFO(k.key);
            CHECK(reloaded2.get(k.key, 0) == k.cycle2);
        }
        reloaded2.set("browse.previewVolume", 0, 0.0f);
        REQUIRE(reloaded2.save());
    }
    {
        app::SettingsValues reloadedZero(file);
        CHECK(reloadedZero.get("browse.previewVolume", 0) == 0.0f);
    }

    // 5. Corrupt load() lines: non-finite, malformed, scope overflow and ephemeral lines are skipped;
    //    out-of-range finite lines are clamped strictly inside [min, max].
    {
        const auto corruptFile = dir / "corrupt-with-defaults.txt";
        {
            std::ofstream out(corruptFile, std::ios::trunc);
            out << "browse.sort 0 nan\n"
                << "browse.preview 0 inf\n"
                << "browse.previewVolume 0 -inf\n"
                << "browse.previewMonitor 0 +inf\n"
                << "browse.loadTo 0 not_a_number\n"
                << "browse.sort 70000 1\n"
                << "browse.filterType 0 1\n"
                << "browse.info 0 9.5\n";
        }
        app::SettingsValues loaded(corruptFile);
        for (const auto& k : kPersistent)
        {
            INFO(k.key);
            CHECK(std::isfinite(loaded.get(k.key, 0)));
            CHECK(loaded.get(k.key, 0) == k.defaultValue);
        }
        CHECK(loaded.get("browse.filterType", 0) == 0.0f);
        CHECK(loaded.get("browse.info", 0) == 0.0f);
        CHECK(loaded.size() == 0);
    }
    {
        const auto clampedFile = dir / "corrupt-clamped.txt";
        {
            std::ofstream out(clampedFile, std::ios::trunc);
            out << "browse.sort 0 -5\n"
                << "browse.sort 0 nan\n"
                << "browse.preview 0 99\n"
                << "browse.preview 0 inf\n"
                << "browse.previewVolume 0 999\n"
                << "browse.previewVolume 0 -inf\n"
                << "browse.previewMonitor 0 -1\n"
                << "browse.loadTo 0 42\n"
                << "browse.filterType 0 1\n"
                << "browse.info 0 12\n";
        }
        app::SettingsValues loaded(clampedFile);
        CHECK(loaded.get("browse.sort", 0) == 0.0f);
        CHECK(loaded.get("browse.preview", 0) == 1.0f);
        CHECK(loaded.get("browse.previewVolume", 0) == 127.0f);
        CHECK(loaded.get("browse.previewMonitor", 0) == 0.0f);
        CHECK(loaded.get("browse.loadTo", 0) == 2.0f);
        CHECK(loaded.get("browse.filterType", 0) == 0.0f);
        CHECK(loaded.get("browse.info", 0) == 0.0f);
        CHECK(loaded.size() == kPersistent.size());
    }

    fs::remove_all(dir, ec);
}

TEST_CASE("DD-P1-02: live.inputLatency clamps 0..8192, rejects NaN/Inf, persists, and syncs via FrameArea to SamplingStage",
          "[app][utility][dd-p1-02][input-latency]")
{
    namespace fs = std::filesystem;
    const auto dir = fs::path(APP_ARTIFACT_DIR) / "app" / "dd-p1-02-input-latency";
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir);
    const auto file = dir / "settings.txt";

    const auto readRaw = [](const fs::path& p) {
        std::ifstream in(p, std::ios::binary);
        std::ostringstream oss;
        oss << in.rdbuf();
        return oss.str();
    };
    const auto countTmpFiles = [](const fs::path& d) {
        int count = 0;
        std::error_code iterEc;
        for (const auto& entry : fs::directory_iterator(d, iterEc))
            if (entry.path().extension() == ".tmp")
                ++count;
        return count;
    };

    // 1. Default 0, spec metadata, bounds clamping, NaN/Inf rejection, and persistence round-trip.
    {
        app::SettingsValues sv(file);
        const auto* sp = sv.spec(domain::system::kLiveInputLatencyKey);
        REQUIRE(sp != nullptr);
        CHECK(sp->label == "INPUT LATENCY");
        CHECK(sp->kind == gui::ColumnSpec::Kind::Integer);
        CHECK(sp->minValue == 0.0f);
        CHECK(sp->maxValue == static_cast<float>(domain::system::kLiveInputLatencyMax));
        CHECK(sv.get(domain::system::kLiveInputLatencyKey, 0) == 0.0f);

        sv.set(domain::system::kLiveInputLatencyKey, 0, 512.0f);
        CHECK(sv.get(domain::system::kLiveInputLatencyKey, 0) == 512.0f);
        REQUIRE(sv.save());
        CHECK(countTmpFiles(dir) == 0);

        const std::string rawBefore = readRaw(file);
        const auto revBefore = sv.revision();
        for (const float bad : {std::numeric_limits<float>::quiet_NaN(),
                                std::numeric_limits<float>::signaling_NaN(),
                                std::numeric_limits<float>::infinity(),
                                -std::numeric_limits<float>::infinity()})
        {
            sv.set(domain::system::kLiveInputLatencyKey, 0, bad);
            CHECK(sv.get(domain::system::kLiveInputLatencyKey, 0) == 512.0f);
        }
        CHECK(sv.revision() == revBefore);
        CHECK(readRaw(file) == rawBefore);
        CHECK(countTmpFiles(dir) == 0);

        sv.set(domain::system::kLiveInputLatencyKey, 0, -100.0f);
        CHECK(sv.get(domain::system::kLiveInputLatencyKey, 0) == 0.0f);
        sv.set(domain::system::kLiveInputLatencyKey, 0, 99999.0f);
        CHECK(sv.get(domain::system::kLiveInputLatencyKey, 0) == static_cast<float>(domain::system::kLiveInputLatencyMax));
        sv.set(domain::system::kLiveInputLatencyKey, 0, 512.0f);
        REQUIRE(sv.save());
        CHECK(countTmpFiles(dir) == 0);
    }
    {
        app::SettingsValues reloaded(file);
        CHECK(reloaded.get(domain::system::kLiveInputLatencyKey, 0) == 512.0f);
    }

    // 2. Corrupt file lines skip NaN/+Inf/-Inf and clamp finite out-of-range values to [0, 8192].
    {
        const auto corruptFile = dir / "corrupt-latency.txt";
        {
            std::ofstream out(corruptFile, std::ios::trunc);
            out << "live.inputLatency 0 nan\n"
                << "live.inputLatency 0 +inf\n"
                << "live.inputLatency 0 -inf\n";
        }
        app::SettingsValues loaded(corruptFile);
        CHECK(loaded.get(domain::system::kLiveInputLatencyKey, 0) == 0.0f);
    }
    {
        const auto clampLowFile = dir / "clamp-low.txt";
        {
            std::ofstream out(clampLowFile, std::ios::trunc);
            out << "live.inputLatency 0 -25\n";
        }
        app::SettingsValues loaded(clampLowFile);
        CHECK(loaded.get(domain::system::kLiveInputLatencyKey, 0) == 0.0f);
    }
    {
        const auto clampHighFile = dir / "clamp-high.txt";
        {
            std::ofstream out(clampHighFile, std::ios::trunc);
            out << "live.inputLatency 0 12000\n";
        }
        app::SettingsValues loaded(clampHighFile);
        CHECK(loaded.get(domain::system::kLiveInputLatencyKey, 0) == static_cast<float>(domain::system::kLiveInputLatencyMax));
    }

    // 3. FrameArea syncs live.inputLatency -> ControlId::SamplingLatency -> SamplingStage::setInputLatency.
    {
        app::EngineHost engine(2, 0, 44100.0);
        edit::CommandBus bus;
        app::SettingsValues settings;
        app::AppContext ctx;
        ctx.bus = &bus;
        ctx.engine = &engine;
        ctx.settings = &settings;
        app::UiRouter router;
        app::registerFrameArea(router, ctx);

        router.frame(1000.0);
        engine.engine().processBlock();
        CHECK(engine.engine().sampling().latency() == engine::kBlockFrames);

        settings.set(domain::system::kLiveInputLatencyKey, 0, 512.0f);
        router.frame(1100.0);
        engine.engine().processBlock();
        CHECK(engine.engine().sampling().latency() == engine::kBlockFrames + 512);

        // Non-finite writes do not alter SettingsValues or the synced SamplingStage latency.
        for (const float bad : {std::numeric_limits<float>::quiet_NaN(),
                                std::numeric_limits<float>::signaling_NaN(),
                                std::numeric_limits<float>::infinity(),
                                -std::numeric_limits<float>::infinity()})
            settings.set(domain::system::kLiveInputLatencyKey, 0, bad);
        router.frame(1200.0);
        engine.engine().processBlock();
        CHECK(engine.engine().sampling().latency() == engine::kBlockFrames + 512);

        // Bounds: max (8192), above max (clamped to 8192), below min (clamped to 0), rounding (123.6 -> 124).
        settings.set(domain::system::kLiveInputLatencyKey, 0, 8192.0f);
        router.frame(1300.0);
        engine.engine().processBlock();
        CHECK(engine.engine().sampling().latency() == engine::kBlockFrames + 8192);

        settings.set(domain::system::kLiveInputLatencyKey, 0, 99999.0f);
        router.frame(1400.0);
        engine.engine().processBlock();
        CHECK(engine.engine().sampling().latency() == engine::kBlockFrames + 8192);

        settings.set(domain::system::kLiveInputLatencyKey, 0, -50.0f);
        router.frame(1500.0);
        engine.engine().processBlock();
        CHECK(engine.engine().sampling().latency() == engine::kBlockFrames);

        settings.set(domain::system::kLiveInputLatencyKey, 0, 123.6f);
        router.frame(1600.0);
        engine.engine().processBlock();
        CHECK(engine.engine().sampling().latency() == engine::kBlockFrames + 124);

        // Direct bridge SamplingLatency messages also clamp inside [0, 8192].
        REQUIRE(engine.bridge().control(engine::bridge::ControlId::SamplingLatency, 12000.0f));
        engine.engine().processBlock();
        CHECK(engine.engine().sampling().latency() == engine::kBlockFrames + 8192);

        REQUIRE(engine.bridge().control(engine::bridge::ControlId::SamplingLatency, -25.0f));
        engine.engine().processBlock();
        CHECK(engine.engine().sampling().latency() == engine::kBlockFrames);

        // RESAMPLE reports zero latency regardless of configured input latency.
        REQUIRE(engine.bridge().control(engine::bridge::ControlId::SamplingLatency, 512.0f));
        REQUIRE(engine.bridge().control(engine::bridge::ControlId::SamplingSource,
                                        static_cast<float>(engine::taps::kSourceResample)));
        engine.engine().processBlock();
        CHECK(engine.engine().sampling().latency() == 0);

        REQUIRE(engine.bridge().control(engine::bridge::ControlId::SamplingSource,
                                        static_cast<float>(engine::taps::kSourceLineIn)));
        engine.engine().processBlock();
        CHECK(engine.engine().sampling().latency() == engine::kBlockFrames + 512);
    }

    fs::remove_all(dir, ec);
}
