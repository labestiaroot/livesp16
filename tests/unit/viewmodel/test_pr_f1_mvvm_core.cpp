// PR-F1 forensic: ViewModel purity & alias parity, typed RouteId route names.
#include "viewmodel/ArrangerView.h"
#include "viewmodel/MixerView.h"
#include "viewmodel/SceneManagerView.h"
#include "viewmodel/DeviceMatrixView.h"

#include "gui/screens/arranger/ArrangerView.h"
#include "gui/screens/mixer/MixerView.h"
#include "gui/screens/scenemanager/SceneManagerView.h"
#include "gui/screens/home/DeviceChainView.h"

#include "params/Ids.h"
#include "base/Limits.h"

#include <catch_amalgamated.hpp>

#include <cstddef>
#include <functional>
#include <span>
#include <string_view>
#include <type_traits>

TEST_CASE("pr_f1: ArrangerView constructs standalone with defaults and round-trips fields", "[pr_f1][viewmodel][mvvm]")
{
    viewmodel::ArrangerView v;
    REQUIRE(v.rows.size() == 0);
    REQUIRE(v.playing == -1);
    REQUIRE(v.remaining == 0);
    REQUIRE_FALSE(v.clipboardHasRow);

    v.playing = 7;
    v.remaining = 3;
    v.clipboardHasRow = true;
    REQUIRE(v.playing == 7);
    REQUIRE(v.remaining == 3);
    REQUIRE(v.clipboardHasRow);

    STATIC_REQUIRE(std::is_same_v<gui::screens::ArrangerView, viewmodel::ArrangerView>);
    STATIC_REQUIRE(std::is_same_v<gui::screens::ArrangerRow, viewmodel::ArrangerRow>);
}

TEST_CASE("pr_f1: MixerView constructs standalone with defaults and round-trips fields", "[pr_f1][viewmodel][mvvm]")
{
    viewmodel::MixerView v;
    REQUIRE(v.sendFx == std::string_view("NONE"));
    REQUIRE(v.sendBFx == std::string_view("NONE"));
    REQUIRE(v.masterFx == std::string_view("NONE"));
    REQUIRE(v.busPage == 0);
    REQUIRE(v.sendADevices == 0);
    REQUIRE(v.sendBDevices == 0);
    REQUIRE(v.masterDevices == 0);

    v.sendFx = "SENDX";
    v.sendBFx = "SENDBX";
    v.masterFx = "MASTERX";
    v.busPage = 2;
    v.sendADevices = 4;
    v.sendBDevices = 5;
    v.masterDevices = 6;
    REQUIRE(v.sendFx == std::string_view("SENDX"));
    REQUIRE(v.sendBFx == std::string_view("SENDBX"));
    REQUIRE(v.masterFx == std::string_view("MASTERX"));
    REQUIRE(v.busPage == 2);
    REQUIRE(v.sendADevices == 4);
    REQUIRE(v.sendBDevices == 5);
    REQUIRE(v.masterDevices == 6);

    STATIC_REQUIRE(std::is_same_v<gui::screens::MixerView, viewmodel::MixerView>);
}

TEST_CASE("pr_f1: SceneManagerView constructs standalone with defaults and round-trips fields", "[pr_f1][viewmodel][mvvm]")
{
    viewmodel::SceneManagerView v;
    REQUIRE(v.scenes.size() == 0);
    REQUIRE(v.pendingScene == -1);
    REQUIRE(v.pendingPattern == -1);
    REQUIRE_FALSE(v.queueHandled);
    REQUIRE(v.revision == 0);
    REQUIRE_FALSE(static_cast<bool>(v.setName));

    v.pendingScene = 2;
    v.pendingPattern = 4;
    v.queueHandled = true;
    v.revision = 9;
    bool called = false;
    v.setName = [&called](int scene0, std::string_view name) {
        called = true;
        REQUIRE(scene0 == 1);
        REQUIRE(name == "renamed");
    };
    REQUIRE(v.pendingScene == 2);
    REQUIRE(v.pendingPattern == 4);
    REQUIRE(v.queueHandled);
    REQUIRE(v.revision == 9);
    REQUIRE(static_cast<bool>(v.setName));
    v.setName(1, "renamed");
    REQUIRE(called);

    STATIC_REQUIRE(std::is_same_v<gui::screens::SceneManagerView, viewmodel::SceneManagerView>);
    STATIC_REQUIRE(std::is_same_v<gui::screens::ScenePattern, viewmodel::ScenePattern>);
    STATIC_REQUIRE(std::is_same_v<gui::screens::SceneSlot, viewmodel::SceneSlot>);
}

TEST_CASE("pr_f1: DeviceMatrixView constructs standalone with defaults and round-trips fields", "[pr_f1][viewmodel][mvvm]")
{
    viewmodel::DeviceMatrixView v;
    REQUIRE(v.selectedRack == 0);
    REQUIRE(v.activeChains == 0);
    REQUIRE(v.maxChains == base::kMaxActiveTrackChains);
    REQUIRE(v.totalActiveDevices == 0);
    REQUIRE(v.assignMode == 0);
    REQUIRE(v.headphoneSource == 0);
    REQUIRE(v.fxMode == 0);
    REQUIRE(v.targetScope == viewmodel::DeviceScope::Track);
    REQUIRE(v.targetRack == 0);
    REQUIRE(v.targetBus == 0);
    REQUIRE(v.targetUnit == 0);
    REQUIRE(v.changes == 0);
    REQUIRE_FALSE(v.afs.active);

    v.selectedRack = 3;
    v.activeChains = 5;
    v.totalActiveDevices = 7;
    v.assignMode = 1;
    v.headphoneSource = 2;
    v.fxMode = 2;
    v.targetScope = viewmodel::DeviceScope::Master;
    v.targetRack = 4;
    v.targetBus = 5;
    v.targetUnit = 6;
    v.changes = 11;
    v.afs.active = true;
    v.afs.targetKind = 1;
    v.afs.rack = 2;
    v.afs.track = 3;
    v.afs.postFx = false;
    v.tracks[1][2].occupied = true;
    v.tracks[1][2].bypass = true;
    v.racks[0][1].isPlugin = true;
    v.sendA[0].available = false;
    v.master[1].effect = {};
    v.trackOutputs[0].hasContent = true;
    v.rackOutputs[1].isThru = true;

    REQUIRE(v.selectedRack == 3);
    REQUIRE(v.activeChains == 5);
    REQUIRE(v.totalActiveDevices == 7);
    REQUIRE(v.assignMode == 1);
    REQUIRE(v.headphoneSource == 2);
    REQUIRE(v.fxMode == 2);
    REQUIRE(v.targetScope == viewmodel::DeviceScope::Master);
    REQUIRE(v.targetRack == 4);
    REQUIRE(v.targetBus == 5);
    REQUIRE(v.targetUnit == 6);
    REQUIRE(v.changes == 11);
    REQUIRE(v.afs.active);
    REQUIRE(v.afs.targetKind == 1);
    REQUIRE(v.afs.rack == 2);
    REQUIRE(v.afs.track == 3);
    REQUIRE_FALSE(v.afs.postFx);
    REQUIRE(v.tracks[1][2].occupied);
    REQUIRE(v.tracks[1][2].bypass);
    REQUIRE(v.racks[0][1].isPlugin);
    REQUIRE_FALSE(v.sendA[0].available);
    REQUIRE(v.trackOutputs[0].hasContent);
    REQUIRE(v.rackOutputs[1].isThru);

    STATIC_REQUIRE(std::is_same_v<gui::screens::DeviceMatrixView, viewmodel::DeviceMatrixView>);
    STATIC_REQUIRE(std::is_same_v<gui::screens::DeviceScope, viewmodel::DeviceScope>);
    STATIC_REQUIRE(std::is_same_v<gui::screens::DeviceMatrixSlot, viewmodel::DeviceMatrixSlot>);
}

TEST_CASE("pr_f1: params::routeName returns non-empty for every RouteId", "[pr_f1][params][route]")
{
    for (std::size_t i = 0; i < params::kRouteCount; ++i)
    {
        const auto id = static_cast<params::RouteId>(i);
        INFO(i);
        const auto name = params::routeName(id);
        REQUIRE_FALSE(name.empty());
    }
}
