// PR-C0a: OutputScreen HP VU real + dirty, and independent headphone bus metering.
#include "gui/core/Columns.h"
#include "gui/core/Layout.h"
#include "gui/core/Shell.h"
#include "gui/screens/Screens.h"
#include "gui/screens/utility/SettingsColumns.h"
#include "gui/widgets/Meter.h"
#include "params/Params.h"

#include <catch_amalgamated.hpp>

#include <cmath>
#include <map>
#include <memory>
#include <string>

namespace
{
class SimpleParamSource final : public gui::ParamSource
{
public:
    const gui::ColumnSpec* spec(std::string_view key) const override
    {
        if (const auto* c = gui::columns::find(key))
            return c;
        if (const auto* s = gui::screens::utility::findSetting(key))
            return &s->column;
        return nullptr;
    }
    float get(std::string_view key, std::uint16_t scope) const override
    {
        if (const auto it = vals_.find({std::string(key), scope}); it != vals_.end())
            return it->second;
        if (const auto* p = params::find(key))
            return static_cast<float>(p->defaultValue);
        if (const auto* s = gui::screens::utility::findSetting(key))
            return s->defaultAt(scope);
        return 0.0f;
    }
    void set(std::string_view key, std::uint16_t scope, float v) override
    {
        vals_[{std::string(key), scope}] = v;
    }

private:
    std::map<std::pair<std::string, std::uint16_t>, float> vals_;
};

struct OutputRig
{
    gui::ScreenRegistry screens;
    gui::BodyRegistry bodies;
    gui::PopupRegistry popups;
    SimpleParamSource values;
    std::unique_ptr<gui::Shell> shell;
    gui::DrawList dl;
    double now = 10000.0;

    OutputRig()
    {
        gui::screens::registerAll(screens, bodies);
        gui::screens::registerPopups(popups);
        gui::ShellConfig cfg;
        cfg.screens = &screens;
        cfg.bodies = &bodies;
        cfg.popups = &popups;
        cfg.values = &values;
        shell = std::make_unique<gui::Shell>(std::move(cfg));
    }

    void frame()
    {
        now += 500.0;
        dl.clear();
        shell->frame(dl, now);
    }
};
} // namespace

TEST_CASE("PR-C0a: Meter::bus(headphone) reports independent L/R and clip from master",
          "[gui][pr-c0a][output][meter]")
{
    gui::EngineFeeds feeds;
    gui::UiState state;

    // Isolated headphone/cue signal: L/R different, no master.
    gui::MeterSnapshot ms {};
    ms.headphonePeak[0] = 0.5f;
    ms.headphonePeak[1] = 0.25f;
    ms.masterPeak[0] = 0.0f;
    ms.masterPeak[1] = 0.0f;
    feeds.supply(ms, {});
    feeds.poll(1000.0, &state, 0);

    const auto hp = gui::Meter::bus("headphone", &feeds, &state, 1000.0);
    const auto master = gui::Meter::bus("master", &feeds, &state, 1000.0);

    CHECK(hp.caption == std::string_view("HP"));
    CHECK(hp.db[0] > -120.0f);
    CHECK(hp.db[1] > -120.0f);
    CHECK(hp.db[0] > hp.db[1]); // L louder than R
    CHECK(master.db[0] <= -120.0f);
    CHECK(master.db[1] <= -120.0f);
    CHECK_FALSE(hp.clip[0]);
    CHECK_FALSE(hp.clip[1]);

    // Clip on headphone is independent and reported.
    gui::MeterSnapshot clipMs {};
    clipMs.headphonePeak[0] = 1.0f;
    clipMs.headphonePeak[1] = 0.1f;
    clipMs.masterPeak[0] = 0.0f;
    clipMs.masterPeak[1] = 0.0f;
    feeds.supply(clipMs, {});
    feeds.poll(1016.0, &state, 0);
    const auto hpClip = gui::Meter::bus("headphone", &feeds, &state, 1016.0);
    CHECK(hpClip.clip[0]);
    CHECK_FALSE(hpClip.clip[1]);
    const auto masterAfter = gui::Meter::bus("master", &feeds, &state, 1016.0);
    CHECK_FALSE(masterAfter.clip[0]);
    CHECK_FALSE(masterAfter.clip[1]);
}

TEST_CASE("PR-C0a: OutputScreen dirty detects master R, headphone L/R, peak/clip hold and decay-to-silence frame",
          "[gui][pr-c0a][output][dirty]")
{
    OutputRig r;
    REQUIRE(r.shell->open("mixer.output"));
    r.frame();
    r.frame();

    // Baseline silence: settle.
    gui::MeterSnapshot silent {};
    r.shell->feeds().supply(silent, {});
    r.frame();
    r.frame();
    // After silence frames, should not be dirty.
    // (decay has settled to silence)
    r.frame();
    CHECK_FALSE(r.shell->dirty(r.now));

    // Master R-only activity must make OutputScreen dirty.
    gui::MeterSnapshot masterR {};
    masterR.masterPeak[0] = 0.0f;
    masterR.masterPeak[1] = 0.4f;
    r.shell->feeds().supply(masterR, {});
    r.frame();
    CHECK(r.shell->feeds().master().db[1] > -120.0f);
    CHECK(r.shell->dirty(r.now));

    // Headphone L-only activity (no master) must make OutputScreen dirty.
    gui::MeterSnapshot hpL {};
    hpL.headphonePeak[0] = 0.3f;
    hpL.headphonePeak[1] = 0.0f;
    r.shell->feeds().supply(hpL, {});
    r.frame();
    CHECK(r.shell->feeds().headphone().db[0] > -120.0f);
    CHECK(r.shell->feeds().master().db[0] <= -120.0f);
    CHECK(r.shell->dirty(r.now));

    // Headphone R-only activity (no master) must make OutputScreen dirty.
    gui::MeterSnapshot hpR {};
    hpR.headphonePeak[0] = 0.0f;
    hpR.headphonePeak[1] = 0.25f;
    r.shell->feeds().supply(hpR, {});
    r.frame();
    CHECK(r.shell->feeds().headphone().db[1] > -120.0f);
    CHECK(r.shell->dirty(r.now));

    // Peak/clip hold: supply a clip then silence; clip latch should keep dirty true.
    gui::MeterSnapshot hpClip {};
    hpClip.headphonePeak[0] = 1.0f;
    hpClip.headphonePeak[1] = 0.0f;
    r.shell->feeds().supply(hpClip, {});
    r.frame();
    CHECK(r.shell->dirty(r.now));

    // Silence after clip: clip hold / peak hold / decay keep it dirty for a while.
    r.shell->feeds().supply(silent, {});
    r.frame();
    CHECK(r.shell->dirty(r.now)); // hold/decay frame

    // Eventually decays to silence and dirty becomes false (final decay-to-silence frame observed).
    bool sawDirty = false;
    bool sawClean = false;
    for (int i = 0; i < 120; ++i)
    {
        r.shell->feeds().supply(silent, {});
        r.now += 100.0;
        r.dl.clear();
        r.shell->frame(r.dl, r.now);
        const bool d = r.shell->dirty(r.now);
        sawDirty = sawDirty || d;
        sawClean = sawClean || ! d;
        if (sawClean)
            break;
    }
    CHECK(sawDirty);
    CHECK(sawClean);
    // Once clean and still silent, stays clean.
    r.shell->feeds().supply(silent, {});
    r.now += 100.0;
    r.dl.clear();
    r.shell->frame(r.dl, r.now);
    CHECK_FALSE(r.shell->dirty(r.now));
}
