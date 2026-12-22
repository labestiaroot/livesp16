// Popup registry/catalog regression (PR-B2): every registered PopupSpec is enumerable and representative popups
// open/dismiss cleanly through the real shell.
#include "app/GuiHost.h"
#include "edit/CommandBus.h"
#include "gui/screens/Screens.h"
#include "snapshot/Fixture.h"

#include <catch_amalgamated.hpp>

#include <string>
#include <unordered_set>
#include <vector>

namespace
{
bool isOpenablePopupKind(gui::PopupSpec::Kind k) noexcept
{
    return k == gui::PopupSpec::Kind::List || k == gui::PopupSpec::Kind::Setting || k == gui::PopupSpec::Kind::Grid ||
           k == gui::PopupSpec::Kind::Modal || k == gui::PopupSpec::Kind::Dialog || k == gui::PopupSpec::Kind::Message;
}

std::vector<std::string> representativePopupIds(const gui::PopupRegistry& reg)
{
    // One representative per openable kind plus a few known IDs from the capture surface.
    std::vector<std::string> ids;
    std::unordered_set<int> seenKind;
    for (const auto& p : reg.all())
    {
        if (! isOpenablePopupKind(p.kind))
            continue;
        const int k = static_cast<int>(p.kind);
        if (seenKind.insert(k).second)
            ids.emplace_back(p.id);
    }
    for (const char* id : {"bpmQuantize", "track.type", "fx.select", "confirm.deleteTrack"})
    {
        if (const auto* p = reg.find(id); p != nullptr && isOpenablePopupKind(p->kind))
            ids.emplace_back(id);
    }
    // Deduplicate while preserving order.
    std::unordered_set<std::string> seen;
    std::vector<std::string> out;
    for (auto& id : ids)
        if (seen.insert(id).second)
            out.push_back(std::move(id));
    return out;
}
} // namespace

TEST_CASE("popup catalog: registry exposes every PopupSpec with unique non-empty ids", "[snapshot][popup][catalog]")
{
    gui::PopupRegistry reg;
    gui::screens::registerPopups(reg);
    const auto& all = reg.all();

    CHECK(all.size() >= 45);

    std::unordered_set<std::string> ids;
    ids.reserve(all.size());
    for (const auto& p : all)
    {
        INFO("popup id=" << p.id);
        CHECK(! p.id.empty());
        CHECK(ids.insert(std::string(p.id)).second);
        CHECK(reg.find(p.id) == &p);
        // Kind is a defined enum value (List..Toast).
        const auto k = static_cast<int>(p.kind);
        CHECK(k >= static_cast<int>(gui::PopupSpec::Kind::List));
        CHECK(k <= static_cast<int>(gui::PopupSpec::Kind::Toast));
    }
}

TEST_CASE("popup catalog: representative popups open and dismiss cleanly", "[snapshot][popup][catalog]")
{
    snapshot::ShellFixture fx;
    gui::PopupRegistry reg;
    gui::screens::registerPopups(reg);
    const auto reps = representativePopupIds(reg);
    REQUIRE(! reps.empty());

    for (const auto& id : reps)
    {
        INFO("representative popup=" << id);
        // Start from a clean home state.
        fx.shell->home();
        fx.settle();
        const int before = fx.shell->popupDepth();

        const bool opened = fx.shell->open(id);
        fx.settle();
        CHECK(opened);
        CHECK(fx.shell->popupDepth() > before);
        CHECK(fx.shell->topPopup() != nullptr);

        // Dismiss and ensure we return to no-popups state.
        fx.shell->back();
        fx.settle(4);
        fx.shell->home();
        fx.settle(4);
        CHECK(fx.shell->popupDepth() == 0);
    }
}

TEST_CASE("popup catalog: GuiHost exposes the registered screen and popup catalogs", "[snapshot][popup][catalog]")
{
    edit::CommandBus bus;
    app::GuiHost host{bus, nullptr, ""};
    CHECK(host.screens().all().size() >= 54);
    CHECK(host.popups().all().size() >= 45);
}
