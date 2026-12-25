// The v2 side of the snapshot comparison: a Shell with every screen, a table ParamSource over the parameter catalogue
// (catalogue defaults and the default project's pad colours, as v1's fixture read its ParamRegistry defaults) and v1's demo tracks (v1
// tests/snapshot/frame/Fixture.h homeTracks), settled with two frames one second apart as v1's capture did.
#pragma once

#include "gui/core/Columns.h"
#include "gui/core/CommandIds.h"
#include "gui/core/Shell.h"
#include "gui/screens/Screens.h"
#include "gui/screens/utility/SettingsColumns.h"
#include "params/Params.h"
#include "snapshot/Snapshot.h"

#include <algorithm>
#include <map>
#include <memory>
#include <string>
#include <utility>

namespace snapshot
{
// Values by (key, scope); unset values read the catalogue default, or for the UTILITY settings (keys outside the
// catalogue, gui/screens/utility/SettingsColumns.h) the setting's default.
class TableSource final : public gui::ParamSource
{
public:
    const gui::ColumnSpec* spec(std::string_view key) const override
    {
        if (const auto* c = gui::columns::find(key))
            return c;
        const auto* s = gui::screens::utility::findSetting(key); // the UTILITY settings (not catalogue parameters)
        return s != nullptr ? &s->column : nullptr;
    }
    float get(std::string_view key, std::uint16_t scope) const override
    {
        const auto* p = params::find(key);
        if (p == nullptr)
        {
            const auto* s = gui::screens::utility::findSetting(key);
            if (s == nullptr)
                return 0;
            if (const auto it = values_.find({std::string(key), scope}); it != values_.end())
                return it->second;
            return s->defaultAt(scope);
        }
        if (const auto it = values_.find({std::string(key), scopeOf(*p, scope)}); it != values_.end())
            return it->second;
        if (key == "track.colour") // the default project's: track t has palette colour t (model::makeDefault)
            return static_cast<float>(scope & (base::kTracks - 1));
        return static_cast<float>(p->defaultValue);
    }
    void set(std::string_view key, std::uint16_t scope, float v) override
    {
        if (const auto* p = params::find(key))
            values_[{std::string(key), scopeOf(*p, scope)}] = static_cast<float>(p->clamp(static_cast<double>(v)));
        else if (const auto* s = gui::screens::utility::findSetting(key))
            values_[{std::string(key), scope}] = s->column.clamp(v);
    }

private:
    static std::uint16_t scopeOf(const params::ParamSpec& p, std::uint16_t scope) noexcept
    {
        switch (p.scope)
        {
        case params::ParamScope::Track:
            return scope;
        case params::ParamScope::Project:
            return 0;
        default:
            return static_cast<std::uint16_t>(scope & 0xf0); // the scene bits
        }
    }
    std::map<std::pair<std::string, std::uint16_t>, float> values_;
};

inline void homeTracks(gui::UiState& s)
{
    struct T
    {
        int n;
        std::string_view type, name, stretch, loop;
    };
    static constexpr T tracks[] = {{1, "SMPL", "Kick_01", "OFF", "\xE2\x86\x92"},
                                   {2, "SMPL", "Snare_01", "OFF", "\xE2\x86\x92"},
                                   {3, "SMPL", "Hat_Closed_01", "OFF", "\xE2\x86\x92"},
                                   {5, "SMPL", "Beat_120bpm_2bar", "M.TMP", "\xE2\x9F\xB2"},
                                   {6, "SMPL", "Bass_120bpm_2bar", "M.TMP", "\xE2\x9F\xB2"},
                                   {10, "MIDI", "MIDI CH.10", "", ""},
                                   {11, "THRU", "SOURCE \xC2\xB7 LINE IN", "", ""}};
    for (const auto& t : tracks)
    {
        auto& x = s.tracks[static_cast<std::size_t>(t.n - 1)];
        x.hasContent = true;
        x.typeBadge = t.type;
        x.name = t.name;
        x.stretchBadge = t.stretch;
        x.loopGlyph = t.loop;
        x.levelDb = t.n == 1 || t.n == 5 ? -25.0f : -120.0f;
    }
}

struct ShellFixture
{
    gui::ScreenRegistry screens;
    gui::BodyRegistry bodies;
    gui::PopupRegistry popups;
    TableSource values;
    std::unique_ptr<gui::Shell> shell;
    gui::DrawList dl;
    double now = 10000;
    std::vector<std::string> log;
    std::vector<gui::UiCommand> cmds;
    std::map<std::string, const void*, std::less<>> views; // demo view structs by name (the screens' fixtures)

    ShellFixture()
    {
        gui::screens::registerAll(screens, bodies);
        gui::screens::registerPopups(popups);
        gui::ShellConfig cfg;
        cfg.screens = &screens;
        cfg.bodies = &bodies;
        cfg.popups = &popups;
        cfg.values = &values;
        cfg.measure = &snapshot::measure;
        cfg.log = [this](const std::string& l) { log.push_back(l); };
        cfg.commands = [this](const gui::UiCommand& c)
        {
            cmds.push_back(c);
            if (c.id == gui::cmd::kRackSetVolume && shell != nullptr && c.a >= 0 &&
                c.a < static_cast<int>(shell->state().racks.size()))
            {
                shell->state().racks[static_cast<std::size_t>(c.a)].volume = std::clamp(c.b, 0, 127);
                return true;
            }
            return false;
        };
        cfg.views = [this](std::string_view n) -> const void* {
            const auto it = views.find(n);
            return it == views.end() ? nullptr : it->second;
        };
        shell = std::make_unique<gui::Shell>(std::move(cfg));
        homeTracks(shell->state());
        settle();
    }
    // The shell first: a screen's teardown may still read the views, the values and the log.
    ~ShellFixture() { shell.reset(); }
    ShellFixture(const ShellFixture&) = delete;
    ShellFixture& operator= (const ShellFixture&) = delete;
    gui::DrawList& settle(int frames = 2)
    {
        for (int i = 0; i < frames; ++i)
        {
            now += 1000;
            dl.clear();
            shell->frame(dl, now);
        }
        return dl;
    }
    // Renders the settled frame and compares it with golden `name`; true = pixel-identical.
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
