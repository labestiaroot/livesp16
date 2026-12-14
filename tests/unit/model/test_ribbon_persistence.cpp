// model::RibbonItem & model::RibbonSettings reflection tags 1..9 and defaults.
#include "model/Project.h"
#include "model/Reflect.h"

#include <catch_amalgamated.hpp>

#include <map>
#include <string_view>

TEST_CASE("model.ribbon: RibbonItem reflection tags 1..9 and defaults", "[model][ribbon]")
{
    STATIC_REQUIRE(model::reflectionComplete<model::RibbonItem>());
    STATIC_REQUIRE(model::fieldCount<model::RibbonItem>() == 9);
    STATIC_REQUIRE(model::reflectionComplete<model::RibbonSettings>());
    STATIC_REQUIRE(model::fieldCount<model::RibbonSettings>() == 3);

    std::map<std::uint64_t, std::string_view> tags;
    model::forEachField<model::RibbonItem>([&](const auto& f) { tags.emplace(f.tag, f.name); });
    REQUIRE(tags.size() == 9);
    CHECK(tags[1] == "target");
    CHECK(tags[2] == "top");
    CHECK(tags[3] == "bottom");
    CHECK(tags[4] == "kind");
    CHECK(tags[5] == "clapId");
    CHECK(tags[6] == "scope");
    CHECK(tags[7] == "ccNo");
    CHECK(tags[8] == "channel");
    CHECK(tags[9] == "flags");

    model::RibbonItem a {};
    model::RibbonItem b {};
    CHECK(a == b);
    CHECK(a.kind == 0);
    CHECK(a.clapId == 0u);
    CHECK(a.scope == 0u);
    CHECK(a.ccNo == 0u);
    CHECK(a.channel == 0u);
    CHECK(a.flags == 0u);

    b.kind = 2;
    b.clapId = 7;
    b.scope = 100;
    b.ccNo = 74;
    b.channel = 3;
    b.flags = 1;
    CHECK(a != b);
}
