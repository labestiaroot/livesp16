// BROWSE against v1's frame (tests/snapshot/v1/track_browse.dl): no library (no "browse" view: "Library not
// available"), the dense rail (FILTER TYPE FOLDER, PREVIEW on, ASSIGNED SAMPLE / UNLOAD / DELETE disabled) and the
// BROWSE strip with v1's preference defaults. Then BACK up the folders, entry and DELETE over a demo tree.
#include "snapshot/Screens.h"

#include "gui/core/Layout.h"
#include "gui/screens/browse/BrowseView.h"
#include "hal/Controls.h"

#include <algorithm>
#include <memory>
#include <string>
#include <vector>

TEST_CASE("snapshot.track_browse: BROWSE is v1's frame pixel for pixel", "[snapshot]")
{
    snapshot::ShellFixture fx;
    snapshot::checkScreen(fx, "track.browse", "track_browse");
}

namespace
{
using Kind = hal::ControlEvent::Kind;
using Row = gui::TreeRowModel;

// The library adapter's side, kept small: a tree, its toggles (closing a folder drops its rows) and the commands.
struct BrowseFixture
{
    snapshot::ShellFixture fx;
    std::vector<std::string> sent;
    std::vector<Row> rows;
    std::vector<gui::screens::BrowseRowInfo> info;
    gui::screens::BrowseView view;

    BrowseFixture()
    {
        rows = {{0, Row::Kind::OpenFolder, "Samples", {}, {}, false, false, false},
                {1, Row::Kind::OpenFolder, "Drums", {}, {}, false, false, false},
                {2, Row::Kind::File, "kick.wav", {}, {}, false, false, false},
                {2, Row::Kind::File, "snare.wav", {}, {}, false, false, false},
                {1, Row::Kind::ClosedFolder, "Loops", {}, {}, false, false, false}};
        info = {{}, {}, {true, 0.1f, true}, {true, 0.1f, true}, {}};
        publish();
        gui::ShellConfig cfg; // the fixture's shell, with this command handler
        cfg.screens = &fx.screens;
        cfg.bodies = &fx.bodies;
        cfg.popups = &fx.popups;
        cfg.values = &fx.values;
        cfg.measure = &snapshot::measure;
        cfg.views = [this](std::string_view n) -> const void* { return n == "browse" ? &view : nullptr; };
        cfg.commands = [this](const gui::UiCommand& c) {
            sent.push_back(std::string(c.id) + " " + std::to_string(c.a));
            if (c.id == "browse.toggle" && rows[static_cast<std::size_t>(c.a)].kind == Row::Kind::OpenFolder)
            {
                const auto at = rows.begin() + c.a;
                auto end = at + 1;
                while (end != rows.end() && end->level > at->level)
                    ++end;
                info.erase(info.begin() + c.a + 1, info.begin() + (end - rows.begin()));
                rows.erase(at + 1, end);
                rows[static_cast<std::size_t>(c.a)].kind = Row::Kind::ClosedFolder;
                publish();
            }
            return true;
        };
        fx.shell = std::make_unique<gui::Shell>(std::move(cfg));
        snapshot::homeTracks(fx.shell->state());
        fx.settle();
    }
    void publish()
    {
        view.rows = rows;
        view.info = info;
    }
    void send(hal::Control c, Kind k, int v = 0)
    {
        hal::ControlEvent e;
        e.control = c;
        e.kind = k;
        e.value = static_cast<std::int16_t>(v);
        fx.shell->dispatch(e, fx.now);
        fx.settle();
    }
    void back() { send(hal::Control::Back, Kind::Press); }
    bool sentLast(std::string_view s) const { return ! sent.empty() && sent.back() == s; }
    bool sentAny(std::string_view s) const { return std::find(sent.begin(), sent.end(), s) != sent.end(); }
    std::string_view screen() const { return fx.shell->current().id; }
};
} // namespace

TEST_CASE("BROWSE: BACK goes up a folder, entry resumes the tree, DELETE asks the app", "[snapshot]")
{
    BrowseFixture b;
    REQUIRE(b.fx.shell->open("track.menu"));
    REQUIRE(b.fx.shell->open("track.browse"));
    b.fx.settle();
    CHECK(b.sentAny("browse.resume 0")); // as left, not the roots

    // On kick (inside Drums): BACK closes Drums and focuses it.
    b.send(hal::Control::Selector, Kind::Turn, 2);
    CHECK(b.sentAny("browse.focus 2"));
    b.back();
    CHECK(b.screen() == "track.browse");
    CHECK(b.sentAny("browse.toggle 1"));
    CHECK(b.sentAny("browse.focus 1"));
    // On Drums (closed, inside Samples): Samples closes; then at the closed roots BACK leaves.
    b.back();
    CHECK(b.screen() == "track.browse");
    CHECK(b.sentAny("browse.toggle 0"));
    REQUIRE(b.rows.size() == 1);
    b.back();
    CHECK(b.screen() == "track.menu");
}

TEST_CASE("BROWSE: DELETE under UNLOAD is enabled on a deletable file only", "[snapshot]")
{
    BrowseFixture b;
    REQUIRE(b.fx.shell->open("track.browse"));
    b.fx.settle();
    // PR-D2 D-12/D-13: track.browse is a floating modal with rail items at {104, 188 + 76*i, 160, 68}
    // and ListTable at {280, 188, 896, 464}.
    const gui::RectF r {104.0f, 188.0f + 76.0f * 5.0f, 160.0f, 68.0f};
    auto tapDelete = [&] {
        for (const auto phase : {gui::touch::kDown, gui::touch::kUp})
        {
            hal::ControlEvent e;
            e.control = hal::Control::Screen;
            e.kind = Kind::Touch;
            e.value = phase;
            e.x = static_cast<std::int16_t>((r.x + r.w / 2) / gui::touch::kToCanvas);
            e.y = static_cast<std::int16_t>((r.y + r.h / 2) / gui::touch::kToCanvas);
            b.fx.shell->dispatch(e, b.fx.now);
            b.fx.settle();
        }
    };
    b.send(hal::Control::Selector, Kind::Turn, 3); // snare.wav
    tapDelete();
    CHECK(b.sentLast("browse.delete 3"));
    b.sent.clear();
    const float rowX = 280.0f + 40.0f, rowY = 188.0f + gui::ListTable::kHeaderH + gui::ListTable::kRowH / 2;
    for (const auto phase : {gui::touch::kDown, gui::touch::kUp}) // the Samples folder: not deletable
    {
        hal::ControlEvent e;
        e.control = hal::Control::Screen;
        e.kind = Kind::Touch;
        e.value = phase;
        e.x = static_cast<std::int16_t>(rowX / gui::touch::kToCanvas);
        e.y = static_cast<std::int16_t>(rowY / gui::touch::kToCanvas);
        b.fx.shell->dispatch(e, b.fx.now);
        b.fx.settle();
    }
    REQUIRE(b.sentAny("browse.focus 0"));
    tapDelete();
    CHECK_FALSE(b.sentAny("browse.delete 0"));
}
