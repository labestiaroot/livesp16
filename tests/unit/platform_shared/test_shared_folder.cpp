// The folder every app on the stick shares (Plugins/), named after none of them: the unit's rule
// (unitSharedFolder) and the rooted storage of the headless platform and the tests (Plugins/ in the data folder).
#include "platform/shared/system/BasicStorage.h"
#include "platform/shared/system/SharedFolder.h"
#include <catch_amalgamated.hpp>

#include <optional>
#include <string>

TEST_CASE("the unit's shared folder: the boot menu's stick root, else /root/data", "[platform_shared][storage]")
{
    CHECK(platform::shared::unitSharedFolder(std::string("/tmp/usb-run")) == "/tmp/usb-run");
    CHECK(platform::shared::unitSharedFolder(std::nullopt) == "/root/data");
    CHECK(platform::shared::unitSharedFolder(std::string()) == "/root/data");
}

TEST_CASE("rooted storage keeps the shared folder in its data folder", "[platform_shared][storage]")
{
    const auto p = platform::shared::rootedPaths("/tmp/rooted");
    CHECK(p.data == "/tmp/rooted/data");
    CHECK(p.shared == p.data);
}
