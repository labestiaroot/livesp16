// Contextual Deep Copy/Delete popups (PR-TWL-03B): track.copyToTrack, track.copyToScene, scene.copyToScene,
// confirm.deleteTrack, confirm.deleteScene — open, deterministic 1280x768 & 800x480 render, touch interaction,
// and exact UiCommand emission.
#include "snapshot/Fixture.h"

#include "gui/core/Touch.h"
#include "gui/widgets/Message.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

namespace
{
struct CopyPopupFixture
{
    gui::ScreenRegistry screens;
    gui::BodyRegistry bodies;
    gui::PopupRegistry popups;
    snapshot::TableSource values;
    std::vector<std::string> sent;
    std::unique_ptr<gui::Shell> shell;
    gui::DrawList dl;
    double now = 10000.0;

    CopyPopupFixture()
    {
        gui::screens::registerAll(screens, bodies);
        gui::screens::registerPopups(popups);
        gui::ShellConfig cfg;
        cfg.screens = &screens;
        cfg.bodies = &bodies;
        cfg.popups = &popups;
        cfg.values = &values;
        cfg.measure = &snapshot::measure;
        cfg.commands = [this](const gui::UiCommand& c)
        {
            sent.push_back(std::string(c.id) + " " + std::to_string(c.a) + " " + std::to_string(c.b) + " " +
                           std::to_string(c.c));
            return true;
        };
        shell = std::make_unique<gui::Shell>(std::move(cfg));
        snapshot::homeTracks(shell->state());
        settle();
    }
    ~CopyPopupFixture() { shell.reset(); }
    CopyPopupFixture(const CopyPopupFixture&) = delete;
    CopyPopupFixture& operator=(const CopyPopupFixture&) = delete;

    void settle(int frames = 2)
    {
        for (int i = 0; i < frames; ++i)
        {
            now += 1000.0;
            dl.clear();
            shell->frame(dl, now);
        }
    }

    void tap(float cx, float cy)
    {
        hal::ControlEvent e;
        e.kind = hal::ControlEvent::Kind::Touch;
        e.control = hal::Control::Screen;
        e.x = static_cast<std::int16_t>(std::lround(cx / gui::touch::kToCanvas));
        e.y = static_cast<std::int16_t>(std::lround(cy / gui::touch::kToCanvas));
        e.value = gui::touch::kDown;
        shell->dispatch(e, now);
        e.value = gui::touch::kUp;
        shell->dispatch(e, now);
        settle();
    }

    void tapRect(gui::RectF r) { tap(r.x + r.w * 0.5f, r.y + r.h * 0.5f); }

    std::vector<std::string> texts() const
    {
        std::vector<std::string> out;
        for (const auto& c : dl.commands())
            if (c.op == gui::DrawCmd::Op::Text)
                out.emplace_back(dl.textOf(c));
        return out;
    }

    bool hasText(std::string_view t) const
    {
        const auto list = texts();
        return std::find(list.begin(), list.end(), t) != list.end();
    }

    void checkDeterministic(std::string_view tag) const
    {
        const auto a1280 = snapshot::render(dl, 1280, 768);
        const auto b1280 = snapshot::render(dl, 1280, 768);
        REQUIRE(a1280.px.size() == 1280u * 768u);
        CHECK(snapshot::compare(a1280, b1280, std::string(tag) + "-1280").same());

        const auto a800 = snapshot::render(dl, 800, 480);
        const auto b800 = snapshot::render(dl, 800, 480);
        REQUIRE(a800.px.size() == 800u * 480u);
        CHECK(snapshot::compare(a800, b800, std::string(tag) + "-800").same());
    }
};

constexpr gui::RectF dualSceneCell(int idx0) noexcept
{
    return {112.0f + 128.0f * static_cast<float>(idx0 % 4), 196.0f + 96.0f * static_cast<float>(3 - idx0 / 4), 120.0f,
            84.0f};
}
constexpr gui::RectF dualTrackCell(int idx0) noexcept
{
    return {664.0f + 128.0f * static_cast<float>(idx0 % 4), 196.0f + 96.0f * static_cast<float>(3 - idx0 / 4), 120.0f,
            84.0f};
}
constexpr gui::RectF wideSceneCell(int idx0) noexcept
{
    return {112.0f + 268.0f * static_cast<float>(idx0 % 4), 176.0f + 100.0f * static_cast<float>(3 - idx0 / 4), 252.0f,
            88.0f};
}
constexpr gui::RectF kBtnAllScenes{112.0f, 616.0f, 200.0f, 56.0f};
constexpr gui::RectF kBtnIncludeSeqDual{112.0f, 616.0f, 260.0f, 56.0f};
constexpr gui::RectF kBtnIncludeSeqMulti{332.0f, 616.0f, 260.0f, 56.0f};
constexpr gui::RectF kBtnCancel{804.0f, 616.0f, 172.0f, 56.0f};
constexpr gui::RectF kBtnCommit{996.0f, 616.0f, 172.0f, 56.0f};
} // namespace

TEST_CASE(
    "copy target popups: track.copyToTrack renders, picks scene/track, toggles INCLUDE SEQ, and emits track.copyTo",
    "[snapshot][popups]")
{
    CopyPopupFixture fx;
    fx.shell->state().focusedScene = 0;
    fx.shell->state().selectedTrack = 1;
    REQUIRE(fx.shell->open("track.copyToTrack"));
    fx.settle();
    REQUIRE(fx.shell->popupDepth() == 1);
    CHECK(fx.hasText("COPY TRACK TO"));
    CHECK(fx.hasText("INCLUDE SEQ: ON"));
    fx.checkDeterministic("copyToTrack");

    // Cancel leaves zero commands.
    fx.tapRect(kBtnCancel);
    CHECK(fx.shell->popupDepth() == 0);
    CHECK(fx.sent.empty());

    // Reopen, pick R06 (idx 5), T12 (idx 11), toggle INCLUDE SEQ: OFF, commit.
    REQUIRE(fx.shell->open("track.copyToTrack"));
    fx.settle();
    fx.tapRect(kBtnIncludeSeqDual);
    CHECK(fx.hasText("INCLUDE SEQ: OFF"));
    fx.tapRect(dualSceneCell(5));
    fx.tapRect(dualTrackCell(11));
    fx.tapRect(kBtnCommit);
    CHECK(fx.shell->popupDepth() == 0);
    REQUIRE(fx.sent.size() == 1);
    CHECK(fx.sent[0] == "track.copyTo 0 91 0"); // 5 * 16 + 11 = 91
}

TEST_CASE("copy target popups: track.copyToScene renders, toggles cells / ALL SCENES / INCLUDE SEQ, and emits "
          "track.copyToScenes",
          "[snapshot][popups]")
{
    CopyPopupFixture fx;
    fx.shell->state().focusedScene = 0;
    fx.shell->state().selectedTrack = 1;
    REQUIRE(fx.shell->open("track.copyToScene"));
    fx.settle();
    REQUIRE(fx.shell->popupDepth() == 1);
    CHECK(fx.hasText("COPY TRACK TO RACKS"));
    CHECK(fx.hasText("SELECTED: 0"));
    fx.checkDeterministic("copyToScene");

    // APPLY while SELECTED: 0 does not close or emit.
    fx.tapRect(kBtnCommit);
    CHECK(fx.shell->popupDepth() == 1);
    CHECK(fx.sent.empty());

    // Tap source scene (idx 0) is ignored; tap R03 (idx 2) selects 1.
    fx.tapRect(wideSceneCell(0));
    CHECK(fx.hasText("SELECTED: 0"));
    fx.tapRect(wideSceneCell(2));
    CHECK(fx.hasText("SELECTED: 1"));

    // ALL SCENES toggles all 15 non-source scenes (0xFFFE = 65534), toggle again clears, toggle again selects 15.
    fx.tapRect(kBtnAllScenes);
    CHECK(fx.hasText("SELECTED: 15"));
    fx.tapRect(kBtnAllScenes);
    CHECK(fx.hasText("SELECTED: 0"));
    fx.tapRect(kBtnAllScenes);
    CHECK(fx.hasText("SELECTED: 15"));

    fx.tapRect(kBtnIncludeSeqMulti);
    CHECK(fx.hasText("INCLUDE SEQ: OFF"));
    fx.tapRect(kBtnCommit);
    CHECK(fx.shell->popupDepth() == 0);
    REQUIRE(fx.sent.size() == 1);
    CHECK(fx.sent[0] == "track.copyToScenes 0 65534 0");
}

TEST_CASE("copy target popups: scene.copyToScene renders, picks target scene, and emits scene.copyTo",
          "[snapshot][popups]")
{
    CopyPopupFixture fx;
    fx.shell->state().focusedScene = 2;
    REQUIRE(fx.shell->open("scene.copyToScene"));
    fx.settle();
    REQUIRE(fx.shell->popupDepth() == 1);
    CHECK(fx.hasText("COPY RACK TO"));
    CHECK(fx.hasText("SOURCE: RACK 03"));
    CHECK(fx.hasText("TARGET: RACK 04"));
    fx.checkDeterministic("copySceneToScene");

    // Source scene cell (idx 2) cannot be chosen; picking R08 (idx 7) updates target.
    fx.tapRect(wideSceneCell(2));
    CHECK(fx.hasText("TARGET: RACK 04"));
    fx.tapRect(wideSceneCell(7));
    CHECK(fx.hasText("TARGET: RACK 08"));
    fx.tapRect(kBtnCommit);
    CHECK(fx.shell->popupDepth() == 0);
    REQUIRE(fx.sent.size() == 1);
    CHECK(fx.sent[0] == "scene.copyTo 2 7 0");
}

TEST_CASE("copy target popups: confirm.deleteTrack and confirm.deleteScene honor CANCEL (0) vs DELETE (1)",
          "[snapshot][popups]")
{
    CopyPopupFixture fx;
    fx.shell->state().focusedScene = 4;
    fx.shell->state().selectedTrack = 7;

    REQUIRE(fx.shell->open("confirm.deleteTrack"));
    fx.settle();
    REQUIRE(fx.shell->popupDepth() == 1);
    CHECK(fx.hasText("DELETE TRACK"));
    fx.checkDeterministic("confirmDeleteTrack");
    auto* msgTrack = dynamic_cast<gui::Message*>(fx.shell->topPopup());
    REQUIRE(msgTrack != nullptr);
    CHECK(msgTrack->focusedButton() == 0); // defaultButton = 0 (CANCEL)
    fx.tapRect(msgTrack->buttonRect(0, snapshot::measure));
    CHECK(fx.shell->popupDepth() == 0);
    CHECK(fx.sent.empty());

    REQUIRE(fx.shell->open("confirm.deleteTrack"));
    fx.settle();
    msgTrack = dynamic_cast<gui::Message*>(fx.shell->topPopup());
    REQUIRE(msgTrack != nullptr);
    fx.tapRect(msgTrack->buttonRect(1, snapshot::measure));
    CHECK(fx.shell->popupDepth() == 0);
    REQUIRE(fx.sent.size() == 1);
    CHECK(fx.sent[0] == "track.delete 4 6 1");

    REQUIRE(fx.shell->open("confirm.deleteScene"));
    fx.settle();
    REQUIRE(fx.shell->popupDepth() == 1);
    CHECK(fx.hasText("DELETE RACK"));
    fx.checkDeterministic("confirmDeleteScene");
    auto* msgScene = dynamic_cast<gui::Message*>(fx.shell->topPopup());
    REQUIRE(msgScene != nullptr);
    CHECK(msgScene->focusedButton() == 0);
    fx.tapRect(msgScene->buttonRect(0, snapshot::measure));
    CHECK(fx.shell->popupDepth() == 0);
    CHECK(fx.sent.size() == 1);

    REQUIRE(fx.shell->open("confirm.deleteScene"));
    fx.settle();
    msgScene = dynamic_cast<gui::Message*>(fx.shell->topPopup());
    REQUIRE(msgScene != nullptr);
    fx.tapRect(msgScene->buttonRect(1, snapshot::measure));
    CHECK(fx.shell->popupDepth() == 0);
    REQUIRE(fx.sent.size() == 2);
    CHECK(fx.sent[1] == "scene.delete 4 0 0");
}
