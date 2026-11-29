// The screens' command / view router: exact ids win over prefixes, the longest prefix wins, unknown ids and views
// answer false / null, frame hooks run in order.
#include "app/UiRouter.h"

#include <catch_amalgamated.hpp>

#include <string>
#include <vector>

TEST_CASE("UiRouter: exact and prefix commands, views, frame hooks")
{
    app::UiRouter r;
    std::vector<std::string> seen;
    r.addCommand("arranger.", [&](const gui::UiCommand& c) {
        seen.push_back("prefix:" + std::string(c.id));
        return true;
    });
    r.addCommand("arranger.row.", [&](const gui::UiCommand& c) {
        seen.push_back("long:" + std::string(c.id));
        return c.a > 0;
    });
    r.addCommand("arranger.clear", [&](const gui::UiCommand&) {
        seen.push_back("exact");
        return true;
    });
    CHECK(r.command({"arranger.copy", 1}));
    CHECK(r.command({"arranger.clear"}));
    CHECK_FALSE(r.command({"arranger.row.edit", 0})); // the handler refuses
    CHECK(r.command({"arranger.row.edit", 2}));
    CHECK_FALSE(r.command({"scene.copy"}));
    CHECK(r.hasCommand("arranger.anything"));
    CHECK_FALSE(r.hasCommand("scene.copy"));
    CHECK(seen == std::vector<std::string> {"prefix:arranger.copy", "exact", "long:arranger.row.edit",
                                            "long:arranger.row.edit"});

    int value = 7;
    r.addView("demo", [&] { return static_cast<const void*>(&value); });
    CHECK(r.view("demo") == &value);
    CHECK(r.view("missing") == nullptr);

    std::vector<int> order;
    r.addFrame([&](double) { order.push_back(1); });
    r.addFrame([&](double) { order.push_back(2); });
    r.frame(0);
    CHECK(order == std::vector<int> {1, 2});
}
