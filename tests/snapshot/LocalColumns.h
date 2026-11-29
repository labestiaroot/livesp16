// A snapshot fixture whose values also serve screen-local columns: keys the v2 parameter catalogue does not have yet
// (afs.*, arrangement.row.*) that a screen declares itself (gui/screens/<screen>/…Columns). The app's ParamSource must
// serve them the same way; here a table over the ShellFixture's values, starting at each column's default.
#pragma once

#include "snapshot/Fixture.h"

#include <map>
#include <memory>
#include <string>

namespace snapshot
{
struct LocalColumn
{
    const gui::ColumnSpec* spec = nullptr;
    float defaultValue = 0;
};
using LocalColumnFn = LocalColumn (*)(std::string_view key);

class LocalSource final : public gui::ParamSource
{
public:
    LocalSource(gui::ParamSource& base, LocalColumnFn find) : base_(base), find_(find) {}
    const gui::ColumnSpec* spec(std::string_view key) const override
    {
        if (const auto l = find_(key); l.spec != nullptr)
            return l.spec;
        return base_.spec(key);
    }
    float get(std::string_view key, std::uint16_t scope) const override
    {
        if (const auto l = find_(key); l.spec != nullptr)
        {
            const auto it = local_.find(std::string(key));
            return it != local_.end() ? it->second : l.defaultValue;
        }
        return base_.get(key, scope);
    }
    void set(std::string_view key, std::uint16_t scope, float v) override
    {
        if (const auto l = find_(key); l.spec != nullptr)
            local_[std::string(key)] = l.spec->clamp(v);
        else
            base_.set(key, scope, v);
    }

private:
    gui::ParamSource& base_;
    LocalColumnFn find_;
    std::map<std::string, float> local_;
};

// The ShellFixture's registries, views and demo data, with a shell over LocalSource.
struct LocalFixture
{
    ShellFixture base;
    LocalSource values;
    std::unique_ptr<gui::Shell> shell;
    gui::DrawList dl;
    double now = 10000;
    explicit LocalFixture(LocalColumnFn find) : values(base.values, find)
    {
        gui::ShellConfig cfg;
        cfg.screens = &base.screens;
        cfg.bodies = &base.bodies;
        cfg.popups = &base.popups;
        cfg.values = &values;
        cfg.measure = &snapshot::measure;
        cfg.views = [this](std::string_view n) -> const void* {
            const auto it = base.views.find(n);
            return it == base.views.end() ? nullptr : it->second;
        };
        shell = std::make_unique<gui::Shell>(std::move(cfg));
        homeTracks(shell->state());
        settle();
    }
    const gui::DrawList& settle()
    {
        for (int i = 0; i < 2; ++i)
        {
            now += 1000;
            dl.clear();
            shell->frame(dl, now);
        }
        return dl;
    }
    Diff against(std::string_view name)
    {
        gui::DrawList golden;
        std::string error;
        if (! loadGolden(name, golden, error))
            return Diff {-1, 0, 0, -1, -1};
        const auto& mine = settle();
        const auto d = compare(render(golden), render(mine), name);
        if (! d.same())
            writeDl(mine, std::string(APP_ARTIFACT_DIR) + "/" + std::string(name) + "-v2.dl");
        return d;
    }
};
} // namespace snapshot
