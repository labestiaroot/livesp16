// BPM/QUANTIZE under AUDIO IN sync (v2, BpmQuantizeView::audioSync): the AUDIO INPUT BPM box shows the followed grid's
// tempo (and BAR once beat 1 is marked), TAP is BEAT 1 and sends sync.beatOne (on screen and the TAP key), disabled
// while the grid is searching; the BPM field shows the AUDIO badge. Renders the frame into the artifacts folder.
#include "snapshot/Fixture.h"
#include "snapshot/Snapshot.h"

#include "gui/screens/bpmquantize/BpmQuantizeView.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <cmath>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace
{
using hal::Control;
using Kind = hal::ControlEvent::Kind;

struct BpmFixture
{
    gui::ScreenRegistry screens;
    gui::BodyRegistry bodies;
    gui::PopupRegistry popups;
    snapshot::TableSource values;
    struct RecordedCmd
    {
        std::string id;
        int a = 0;
        int b = 0;
        int c = 0;
    };
    gui::screens::BpmQuantizeView bpm;
    std::map<std::string, const void*, std::less<>> views;
    std::vector<std::string> sent; // command ids
    std::vector<RecordedCmd> cmds;
    std::unique_ptr<gui::Shell> shell;
    gui::DrawList dl;
    double now = 10000;

    BpmFixture()
    {
        gui::screens::registerAll(screens, bodies);
        gui::screens::registerPopups(popups);
        views["bpmQuantize"] = &bpm;
        gui::ShellConfig cfg;
        cfg.screens = &screens;
        cfg.bodies = &bodies;
        cfg.popups = &popups;
        cfg.values = &values;
        cfg.measure = &snapshot::measure;
        cfg.commands = [this](const gui::UiCommand& c)
        {
            sent.push_back(std::string(c.id));
            cmds.push_back({std::string(c.id), c.a, c.b, c.c});
            return true;
        };
        cfg.views = [this](std::string_view n) -> const void*
        {
            const auto it = views.find(n);
            return it == views.end() ? nullptr : it->second;
        };
        shell = std::make_unique<gui::Shell>(std::move(cfg));
        snapshot::homeTracks(shell->state());
        settle();
    }
    ~BpmFixture() { shell.reset(); }
    BpmFixture(const BpmFixture&) = delete;
    BpmFixture& operator= (const BpmFixture&) = delete;

    void settle()
    {
        for (int i = 0; i < 2; ++i)
        {
            now += 1000;
            dl.clear();
            shell->frame(dl, now);
        }
    }
    void send(hal::ControlEvent e)
    {
        now += 1;
        shell->dispatch(e, now);
        settle();
    }
    void tap(float x, float y)
    {
        const auto lx = static_cast<std::int16_t>(std::lround(x / gui::touch::kToCanvas));
        const auto ly = static_cast<std::int16_t>(std::lround(y / gui::touch::kToCanvas));
        send({Kind::Touch, Control::Screen, gui::touch::kDown, 0, 0, lx, ly});
        send({Kind::Touch, Control::Screen, gui::touch::kUp, 0, 0, lx, ly});
    }
    bool drewText(std::string_view t) const
    {
        for (const auto& c : dl.commands())
            if (c.op == gui::DrawCmd::Op::Text && dl.textOf(c) == t)
                return true;
        return false;
    }
    std::uint32_t textColourIn(std::string_view t, gui::RectF region) const
    {
        for (const auto& c : dl.commands())
            if (c.op == gui::DrawCmd::Op::Text && dl.textOf(c) == t && c.rect.x >= region.x &&
                c.rect.x <= region.right() && c.rect.y >= region.y && c.rect.y <= region.bottom())
                return c.argb;
        return 0;
    }
    long count(std::string_view id) const { return std::count(sent.begin(), sent.end(), id); }
};
} // namespace

TEST_CASE("BPM/QUANTIZE under AUDIO IN sync: the followed tempo, BEAT 1, BAR", "[gui][popup][sync]")
{
    BpmFixture fx;
    fx.shell->state().syncBadge = "AUDIO";
    fx.shell->state().bpm.format("%.1f", 128.0);
    fx.bpm.audioSync = true;
    fx.bpm.syncState = 0; // searching
    REQUIRE(fx.shell->open("bpmQuantize"));
    fx.settle();
    CHECK(fx.drewText("BEAT 1"));
    CHECK_FALSE(fx.drewText("TAP"));
    CHECK(fx.drewText("AUDIO"));
    fx.tap(288, 244); // BEAT 1 while searching: nothing to mark
    CHECK(fx.count("sync.beatOne") == 0);

    fx.bpm.syncState = 1; // locked
    fx.bpm.syncBpm = 127.96f;
    fx.settle();
    CHECK(fx.drewText("128.0"));
    fx.tap(288, 244);
    CHECK(fx.count("sync.beatOne") == 1);
    fx.send({Kind::Press, Control::ExtTap, 100}); // the TAP key too
    CHECK(fx.count("sync.beatOne") == 2);
    CHECK(fx.values.get("project.tempo", 0) == Catch::Approx(120.0f)); // never the tap tempo

    fx.bpm.barMarked = true;
    fx.now += 1000; // past the TAP flash
    fx.settle();
    CHECK(fx.drewText("BAR"));
    snapshot::writePpm(snapshot::render(fx.dl), std::string(APP_ARTIFACT_DIR) + "/bpm-audio-sync.ppm");

    fx.bpm.syncState = 2; // holding: still BEAT 1
    fx.settle();
    fx.tap(288, 244);
    CHECK(fx.count("sync.beatOne") == 3);
}

TEST_CASE("BPM/QUANTIZE without AUDIO IN sync: TAP is TAP (the tap tempo), no beat-1 command", "[gui][popup][sync]")
{
    BpmFixture fx;
    REQUIRE(fx.shell->open("bpmQuantize"));
    fx.settle();
    CHECK(fx.drewText("TAP"));
    CHECK_FALSE(fx.drewText("BEAT 1"));
    fx.tap(288, 244);
    CHECK(fx.count("sync.beatOne") == 0);
}

TEST_CASE("BPM/QUANTIZE external clock nudge: ◀ / ▶ / RESET unlocked under syncBadge, offset line2, internal idle "
          "disabled",
          "[gui][popup][sync]")
{
    const auto& pal = gui::tokens::dark;
    constexpr gui::RectF kNudgeRow {472, 328, 568, 88};

    // 1. Internal idle (syncBadge empty, nudgeOffsetMs == 0): RESET is disabled and ignores taps.
    {
        BpmFixture fx;
        REQUIRE(fx.shell->open("bpmQuantize"));
        fx.settle();
        CHECK(fx.textColourIn("RESET", kNudgeRow) == pal.text3);
        CHECK(fx.textColourIn("\xE2\x97\x80", kNudgeRow) == pal.text1);
        CHECK(fx.textColourIn("\xE2\x96\xB6", kNudgeRow) == pal.text1);
        fx.tap(756, 372); // kReset center
        CHECK(fx.count("transport.nudgeReset") == 0);
    }

    // 2. External clock sync (syncBadge = "MIDI CLOCK"): ◀, ▶, and RESET are unlocked; offset renders line2.
    {
        BpmFixture fx;
        fx.shell->state().syncBadge = "MIDI CLOCK";
        fx.shell->state().bpm.format("%.1f", 125.0);
        REQUIRE(fx.shell->open("bpmQuantize"));
        fx.settle();
        CHECK(fx.drewText("MIDI CLOCK"));
        CHECK(fx.textColourIn("\xE2\x97\x80", kNudgeRow) == pal.text1);
        CHECK(fx.textColourIn("RESET", kNudgeRow) == pal.text1);
        CHECK(fx.textColourIn("\xE2\x96\xB6", kNudgeRow) == pal.text1);

        // Hardware ExtNudgeDown / ExtNudgeUp dispatch transport.nudge (-1 / 0 / +1 / 0).
        fx.send({Kind::Press, Control::ExtNudgeDown, 1});
        fx.send({Kind::Release, Control::ExtNudgeDown, 0});
        fx.send({Kind::Press, Control::ExtNudgeUp, 1});
        fx.send({Kind::Release, Control::ExtNudgeUp, 0});

        // Touching kSlower (◀) and kFaster (▶) also dispatches transport.nudge.
        fx.tap(564, 372);
        fx.tap(948, 372);

        std::vector<int> nudgeDirs;
        for (const auto& cmd : fx.cmds)
            if (cmd.id == "transport.nudge")
                nudgeDirs.push_back(cmd.a);
        CHECK(nudgeDirs == std::vector<int> {-1, 0, 1, 0, -1, 0, 1, 0});

        // Tapping RESET dispatches transport.nudgeReset.
        fx.tap(756, 372);
        CHECK(fx.count("transport.nudgeReset") == 1);

        // Non-zero nudgeOffsetMs renders signed millisecond line2 on RESET button.
        fx.bpm.nudgeOffsetMs = 12.34f;
        fx.settle();
        CHECK(fx.drewText("+12.3 ms"));

        fx.bpm.nudgeOffsetMs = -7.5f;
        fx.settle();
        CHECK(fx.drewText("-7.5 ms"));
    }
}
