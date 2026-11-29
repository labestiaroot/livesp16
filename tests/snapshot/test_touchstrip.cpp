// TOUCH STRIP SETTING (USER1 / USER2) against v1's frames (tests/snapshot/v1/utility_touchStrip_user1.dl, …user2.dl):
// the default project's ribbon (every place empty), the strip not touched; the knob strip's BOTTOM / TOP VALUE disabled.
#include "snapshot/Fixture.h"

#include "gui/screens/touchstrip/TouchStripView.h"

#include <catch_amalgamated.hpp>

namespace
{
void checkSet(std::string_view id, std::string_view golden)
{
    static const gui::screens::touchstrip::TouchStripView view {}; // the default project: no place assigned
    snapshot::ShellFixture fx;
    fx.views[std::string(gui::screens::touchstrip::kTouchStripView)] = &view;
    REQUIRE(fx.shell->open(id));
    const auto d = fx.against(golden);
    INFO(golden << ": differing " << d.differing << " in [" << d.x0 << "," << d.y0 << " – " << d.x1 << "," << d.y1
                << "]");
    CHECK(d.sameBelowStatusRow()); // the breadcrumb names the UTILITY category
}
} // namespace

TEST_CASE("snapshot.touchstrip: TOUCH STRIP SETTING (USER1) is v1's frame below the breadcrumb", "[snapshot]")
{
    checkSet("utility.touchStrip.user1", "utility_touchStrip_user1");
}
TEST_CASE("snapshot.touchstrip: TOUCH STRIP SETTING (USER2) is v1's frame below the breadcrumb", "[snapshot]")
{
    checkSet("utility.touchStrip.user2", "utility_touchStrip_user2");
}
