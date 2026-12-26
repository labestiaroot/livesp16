// The popups the Track area's screens open (setslice, setscale, ampenvelope, lfo, motion, browse and sampling
// Commands.md; v1 registered them next to each screen): lists over a parameter's enum (SCALE, SHAPE), SETTING popups
// over a few parameters (AMP ENVELOPE's and the LFO's SETTING), and the lists the app's views feed (GRID SLICE,
// DESTINATION, ADD PARAMETER, FILTER TYPE) whose choice is a UiCommand. Every value goes through the host's
// ParamSource or a command; nothing here knows the model.
//
// v2 differs from v1: the SCALE list has no per-row degree strip yet and BROWSE's SETTING shows PREVIEW MONITOR as a
// fixed row (the preview always plays on MAIN).
#include "gui/core/CommandIds.h"
#include "gui/core/Popup.h"
#include "gui/core/ScreenHost.h"
#include "gui/core/UiState.h"
#include "gui/popups/Popups.h"
#include "gui/screens/TrackInfo.h"
#include "gui/screens/lfo/LfoView.h"
#include "gui/screens/motion/MotionView.h"
#include "gui/screens/playback/SampleView.h"
#include "gui/screens/sampling/SamplingView.h"
#include "gui/screens/setslice/SliceView.h"
#include "gui/widgets/Dialog.h"
#include "gui/widgets/ListPopup.h"
#include "gui/widgets/Message.h"
#include "gui/widgets/SettingPopup.h"
#include "params/Params.h"

#include <array>
#include <bit>
#include <cmath>
#include <cstdio>
#include <memory>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace gui::popups
{
namespace
{
using screens::setTrackParam;
using screens::trackParam;

int track0(const ScreenHost& h) noexcept
{
    return (const_cast<ScreenHost&>(h).state().selectedTrack - 1) & (base::kTracks - 1);
}

// ---- lists over a catalogue enum (the spec's argument = the key; the shell binds the choice to it)
void enumItems(std::string_view key, std::vector<ListItem>& out)
{
    const auto* p = params::find(key);
    if (p == nullptr)
        return;
    const int lo = static_cast<int>(p->minValue);
    for (std::size_t i = 0; i < p->enumLabels.size(); ++i)
        out.push_back({p->enumLabels[i], {}, {}, lo + static_cast<int>(i)});
}
constexpr ListSpec kScaleList{
    .id = "scale.type", .title = "SCALE", .source = &enumItems, .argument = "scale.type", .binds = "scale.type"};
constexpr ListSpec kMidiScaleList{.id = "midi.scale.type",
                                  .title = "SCALE",
                                  .source = &enumItems,
                                  .argument = "midi.scale.type",
                                  .binds = "midi.scale.type"};
constexpr ListSpec kLfoShapeList{
    .id = "lfo.shape", .title = "SHAPE", .source = &enumItems, .argument = "lfo.shape", .binds = "lfo.shape"};

// ---- SETTING popups over track parameters: enum rows step the labels, numeric rows the parameter's column.
struct SettingKey
{
    std::string_view label, key;
};

std::unique_ptr<PopupWidget> settingOf(ScreenHost& h, std::string_view title, std::span<const SettingKey> keys)
{
    SettingRequest req;
    req.title = title;
    const int t = h.state().selectedTrack;
    for (const auto& k : keys)
    {
        SettingRow row;
        row.label = k.label;
        const auto* p = params::find(k.key);
        const float v = trackParam(h, k.key, t, 0);
        if (p != nullptr && ! p->enumLabels.empty())
        {
            row.options.assign(p->enumLabels.begin(), p->enumLabels.end());
            row.current = std::clamp(static_cast<int>(std::lround(v - static_cast<float>(p->minValue))), 0,
                                     static_cast<int>(row.options.size()) - 1);
        }
        else
        {
            row.spec = h.values().spec(k.key);
            row.value = v;
            row.disabled = row.spec == nullptr;
        }
        req.rows.push_back(std::move(row));
    }
    req.onCommit = [&h, keys, t](int row, int option, float value)
    {
        if (row < 0 || row >= static_cast<int>(keys.size()))
            return;
        const auto key = keys[static_cast<std::size_t>(row)].key;
        const auto* p = params::find(key);
        if (p != nullptr && ! p->enumLabels.empty())
            setTrackParam(h, key, t, static_cast<float>(option) + static_cast<float>(p->minValue));
        else
            setTrackParam(h, key, t, value);
    };
    return std::make_unique<SettingPopup>(std::move(req));
}

constexpr SettingKey kEnvSetting[] = {
    {"HOLD", "env.hold"},    {"ATTACK CURVE", "env.attackCurve"}, {"RELEASE CURVE", "env.releaseCurve"},
    {"SYNC", "env.sync"},    {"RETRIGGER", "env.retrigger"},      {"VELOCITY SENS", "env.velocitySensitive"},
    {"BYPASS", "env.bypass"}};
constexpr SettingKey kLfoSetting[] = {{"MODE", "lfo.triggerMode"},
                                      {"TRIGGER ON", "lfo.triggerOn"},
                                      {"RANDOM START", "lfo.randomSeeds"},
                                      {"SYNC TABLE", "lfo.syncTable"}};

std::unique_ptr<PopupWidget> makeEnvSetting(const PopupSpec& s, ScreenHost& h)
{
    return settingOf(h, s.title, kEnvSetting);
}
std::unique_ptr<PopupWidget> makeLfoSetting(const PopupSpec& s, ScreenHost& h)
{
    return settingOf(h, s.title, kLfoSetting);
}

// ---- GRID SLICE: 2 … 64; a count change that discards edited points asks first (UI-296).
constexpr std::array<int, 6> kGridCounts{2, 4, 8, 16, 32, 64}; // lint-ok: GRID SLICE's rows (SLC-001)
constexpr std::string_view kGridLabels[] = {"2", "4", "8", "16", "32", "64"};

std::unique_ptr<PopupWidget> makeSliceGrid(const PopupSpec& s, ScreenHost& h)
{
    ListRequest req;
    req.title = s.title;
    const auto* v = h.viewAs<screens::SliceView>("slices");
    const int now = v != nullptr ? v->gridCount : screens::SliceView{}.gridCount;
    const int edited = v != nullptr ? std::popcount(v->edited) : 0;
    for (std::size_t i = 0; i < kGridCounts.size(); ++i)
    {
        req.items.push_back({kGridLabels[i], {}, {}, kGridCounts[i]});
        if (kGridCounts[i] == now)
            req.current = static_cast<int>(i);
    }
    req.items.push_back({"AUTO SLICE", {}, {}, 0});
    const int t = track0(h), sc = h.state().activeScene();
    req.onChoose = [&h, now, edited, t, sc](int, const ListItem& it)
    {
        if (it.value == 0)
        {
            if (edited == 0)
            {
                h.command({cmd::kSliceAuto, sc, t, 50});
                return;
            }
            MessageRequest m;
            m.icon = glyph::Kind::Caution;
            m.title = "AUTO SLICE";
            char line[64];
            std::snprintf(line, sizeof line, "Reset %d moved slice point%s?", edited, edited == 1 ? "" : "s");
            m.lines.emplace_back(line);
            m.buttons = {{"CANCEL", ButtonStyle::Plain}, {"AUTO SLICE", ButtonStyle::Destructive}};
            m.defaultButton = 0;
            m.onResult = [&h, sc, t](int button)
            {
                if (button == 1)
                    h.command({cmd::kSliceAuto, sc, t, 50});
            };
            h.showMessage(std::move(m));
            return;
        }
        if (it.value == now)
            return;
        if (edited == 0)
        {
            h.command({cmd::kSliceSetCount, t, it.value});
            return;
        }
        MessageRequest m;
        m.icon = glyph::Kind::Caution;
        m.title = "GRID SLICE";
        char line[64];
        std::snprintf(line, sizeof line, "Reset %d moved slice point%s?", edited, edited == 1 ? "" : "s");
        m.lines.emplace_back(line);
        m.buttons = {{"CANCEL", ButtonStyle::Plain}, {"RESET", ButtonStyle::Destructive}};
        m.defaultButton = 0;
        const int count = it.value;
        m.onResult = [&h, t, count](int button)
        {
            if (button == 1)
                h.command({cmd::kSliceSetCount, t, count});
        };
        h.showMessage(std::move(m));
    };
    return std::make_unique<ListPopup>(std::move(req));
}

// ---- LFO DESTINATION: the app's auto-discovered list, grouped by module (FX1..FX3, INST, MIXER, etc.).
std::string_view targetGroup(int id) noexcept
{
    if (id < 0)
        return {};
    const int fx1 = static_cast<int>(params::ParamId::Fx1P1);
    const int fx2 = static_cast<int>(params::ParamId::Fx2P1);
    const int fx3 = static_cast<int>(params::ParamId::Fx3P1);
    if (id >= fx1 && id < fx1 + base::kKnobs)
        return "FX1";
    if (id >= fx2 && id < fx2 + base::kKnobs)
        return "FX2";
    if (id >= fx3 && id < fx3 + base::kKnobs)
        return "FX3";
    return params::spec(static_cast<params::ParamId>(id)).group;
}

std::unique_ptr<PopupWidget> makeLfoDestination(const PopupSpec& s, ScreenHost& h)
{
    const auto* v = h.viewAs<screens::LfoTargetsView>("lfo.targets");
    if (v == nullptr)
        return nullptr;
    ListRequest req;
    req.title = s.title;
    req.grouped = true;
    auto owned = std::make_shared<std::vector<std::pair<std::string, std::string>>>();
    owned->reserve(v->targets.size());
    req.items.reserve(v->targets.size());
    for (std::size_t i = 0; i < v->targets.size(); ++i)
    {
        const auto& target = v->targets[i];
        const std::string_view group = ! target.group.empty() ? target.group : targetGroup(target.id);
        const auto& [name, grp] = owned->emplace_back(target.name, group);
        req.items.push_back({name, grp, {}, static_cast<int>(i)});
    }
    req.current = v->none ? 0 : v->current;
    const int t = track0(h);
    req.onChoose = [&h, t, owned](int, const ListItem& it) { h.command({cmd::kLfoSetTarget, t, 0, it.value}); };
    req.onCancel = [owned]() {};
    return std::make_unique<ListPopup>(std::move(req));
}

// ---- MOTION › ADD PARAMETER: the slots without a lane, by group.
std::unique_ptr<PopupWidget> makeAddParameter(const PopupSpec& s, ScreenHost& h)
{
    const auto* v = h.viewAs<screens::MotionView>("motion");
    if (v == nullptr)
        return nullptr;
    ListRequest req;
    req.title = s.title;
    req.grouped = true;
    const std::uint64_t taken = v->lanes | v->added;
    for (const auto& slot : v->slots)
    {
        if ((taken >> slot.slot & 1u) != 0)
            continue;
        std::string_view label = slot.key;
        if (const auto* p = params::find(slot.key))
            label = p->label;
        else if (const auto* c = h.values().spec(slot.key))
            label = c->label;
        req.items.push_back({label, slot.group, {}, slot.slot});
    }
    if (req.items.empty())
        req.items.push_back({"No more parameters", {}, {}, -1, false});
    const int t = track0(h);
    req.onChoose = [&h, t](int, const ListItem& it)
    {
        if (it.value >= 0)
            h.command({cmd::kMotionAddLane, t, it.value});
    };
    return std::make_unique<ListPopup>(std::move(req));
}

// ---- BROWSE: FILTER TYPE (TEXT asks for the search text) and SETTING.
void searchDialog(ScreenHost& h)
{
    DialogRequest d;
    d.title = "Search samples";
    d.prompt = "Search for:";
    d.buttons = {{"CANCEL", ButtonStyle::Plain}, {"GO", ButtonStyle::Primary}};
    d.onResult = [&h](int button, std::string_view text)
    {
        if (button != 1 || text.empty())
            return;
        const std::string id =
            std::string(cmd::kBrowseSearchPrefix) + std::string(text); // the text rides on the id (UiCommand has none)
        h.command({id});
    };
    h.showDialog(std::move(d));
}

std::unique_ptr<PopupWidget> makeFilterType(const PopupSpec& s, ScreenHost& h)
{
    ListRequest req;
    req.title = s.title;
    req.items = {{"FOLDER", {}, {}, 0}, {"TEXT", {}, {}, 1}};
    req.current = h.values().spec("browse.filterType") != nullptr && h.values().get("browse.filterType", 0) >= 0.5f;
    req.onChoose = [&h](int, const ListItem& it)
    {
        if (it.value == 0)
        {
            h.values().set("browse.filterType", 0, 0.0f);
            h.command({cmd::kBrowseSetting, 0, 0});
        }
        else
            searchDialog(h);
    };
    return std::make_unique<ListPopup>(std::move(req));
}

constexpr std::string_view kPreviewMonitor[] = {"MASTER + HEADPHONES", "HEADPHONES"};

std::unique_ptr<PopupWidget> makeBrowseSetting(const PopupSpec& s, ScreenHost& h)
{
    SettingRequest req;
    req.title = s.title;
    SettingRow monitor;
    monitor.label = "PREVIEW MONITOR";
    monitor.options.assign(std::begin(kPreviewMonitor), std::end(kPreviewMonitor));
    const int mon = std::clamp(static_cast<int>(std::lround(h.values().get("browse.previewMonitor", 0))), 0, 1);
    monitor.current = mon;
    req.rows.push_back(std::move(monitor));
    SettingRow volume;
    volume.label = "PREVIEW VOLUME";
    volume.spec = h.values().spec("browse.previewVolume");
    volume.value = volume.spec != nullptr ? h.values().get("browse.previewVolume", 0) : 50.0f;
    volume.disabled = volume.spec == nullptr;
    req.rows.push_back(std::move(volume));
    req.onCommit = [&h](int row, int option, float value)
    {
        if (row == 0)
        {
            h.values().set("browse.previewMonitor", 0, static_cast<float>(option));
            h.command({cmd::kBrowseSetting, 4, option});
            return;
        }
        if (row != 1)
            return;
        h.values().set("browse.previewVolume", 0, value);
        h.command({cmd::kBrowseSetting, 3, static_cast<int>(std::lround(value))});
    };
    return std::make_unique<SettingPopup>(std::move(req));
}

// ---- SAMPLING/EDIT: the unsaved take's leave question (UID-784).
std::unique_ptr<PopupWidget> makeSamplingDiscard(const PopupSpec&, ScreenHost& h)
{
    MessageRequest m;
    m.icon = glyph::Kind::Caution;
    m.title = "Unsaved recording";
    m.lines = {"Discard the recording?"};
    m.buttons = {{"CANCEL", ButtonStyle::Plain},
                 {"DISCARD", ButtonStyle::Destructive},
                 {"SAVE\xE2\x80\xA6", ButtonStyle::Primary}};
    m.defaultButton = 0;
    const int t = track0(h), scene = h.state().activeScene();
    m.onResult = [&h, t, scene](int button)
    {
        if (button == 1)
            h.command({cmd::kSamplingDiscard, t, scene});
        else if (button == 2)
            h.command({cmd::kSamplingKeep, t, scene});
    };
    return std::make_unique<Message>(std::move(m));
}
// ---- SAMPLING/EDIT: the EDIT list (UID-781) and SAVE SELECTION (UID-780, SMP-009) over the selected track.
int scene0(const ScreenHost& h) noexcept
{
    return const_cast<ScreenHost&>(h).state().activeScene();
}

std::unique_ptr<PopupWidget> makeSaveSelection(const PopupSpec& s, ScreenHost& h)
{
    DialogRequest d;
    d.title.assign(s.title);
    d.prompt = "Save selection as:";
    const auto sample = screens::sampleOf(h, h.state().selectedTrack);
    d.text = sample.name.empty() ? std::string("SELECTION") : std::string(sample.name) + " SEL";
    d.buttons = {
        {"CANCEL", ButtonStyle::Plain}, {"SAVE & REPLACE", ButtonStyle::Primary}, {"SAVE", ButtonStyle::Plain}};
    d.validate = [](std::string_view text) -> std::string
    {
        if (text.empty())
            return "Enter a name";
        if (text.find_first_of("/\\:") != std::string_view::npos)
            return "A name cannot contain / \\ or :";
        return {};
    };
    const int t = track0(h), sc = scene0(h);
    d.onResult = [&h, t, sc](int button, std::string_view text)
    {
        if ((button != 1 && button != 2) || text.empty())
            return;
        const std::string id =
            std::string(cmd::kSamplingSaveSelectionPrefix) + std::string(text); // the name rides on the id
        h.command({id, t, sc, button == 1 ? 1 : 0});
    };
    return std::make_unique<Dialog>(std::move(d));
}

constexpr std::string_view kEditRows[] = {"SAVE SELECTION", "NORMALIZE", "FADE IN", "FADE OUT"};
constexpr std::string_view kEditCommands[] = {"", cmd::kSamplingNormalize, cmd::kSamplingFadeIn, cmd::kSamplingFadeOut};

std::unique_ptr<PopupWidget> makeEditList(const PopupSpec& s, ScreenHost& h)
{
    SettingRequest req;
    req.title = s.title;
    const bool empty = screens::sampleOf(h, h.state().selectedTrack).empty();
    for (const auto label : kEditRows)
    {
        SettingRow row;
        row.label = label;
        row.action = true;
        row.disabled = empty;
        req.rows.push_back(std::move(row));
    }
    const int t = track0(h), sc = scene0(h);
    req.onCommit = [&h, t, sc](int row, int, float)
    {
        if (row == 0)
            h.open("sampling.saveSelection");
        else if (row > 0 && row < static_cast<int>(std::size(kEditCommands)))
            h.command({kEditCommands[static_cast<std::size_t>(row)], t, sc});
    };
    return std::make_unique<SettingPopup>(std::move(req));
}

// ---- PLAYBACK: offline sample editor (sample.trim / normalize / fadeIn / fadeOut / reverse).
constexpr std::string_view kSampleEditRows[] = {"TRIM", "NORMALIZE", "FADE IN", "FADE OUT", "REVERSE"};
constexpr std::string_view kSampleEditCommands[] = {cmd::kSampleTrim, cmd::kSampleNormalize, cmd::kSampleFadeIn,
                                                    cmd::kSampleFadeOut, cmd::kSampleReverse};

std::unique_ptr<PopupWidget> makeSampleEdit(const PopupSpec& s, ScreenHost& h)
{
    SettingRequest req;
    req.title = s.title;
    const bool empty = screens::sampleOf(h, h.state().selectedTrack).empty();
    for (const auto label : kSampleEditRows)
    {
        SettingRow row;
        row.label = label;
        row.action = true;
        row.disabled = empty;
        req.rows.push_back(std::move(row));
    }
    const int t = track0(h), sc = scene0(h);
    req.onCommit = [&h, t, sc](int row, int, float)
    {
        if (row >= 0 && row < static_cast<int>(std::size(kSampleEditCommands)))
            h.command({kSampleEditCommands[static_cast<std::size_t>(row)], t, sc, 0});
    };
    return std::make_unique<SettingPopup>(std::move(req));
}
} // namespace

void registerTrackScreenPopups(PopupRegistry& r)
{
    using K = PopupSpec::Kind;
    r.add({.kind = K::List, .id = "scale.type", .title = "SCALE", .list = &kScaleList});
    r.add({.kind = K::List, .id = "midi.scale.type", .title = "SCALE", .list = &kMidiScaleList});
    r.add({.kind = K::List, .id = "lfo.shape", .title = "SHAPE", .list = &kLfoShapeList});
    r.add({.kind = K::Setting, .id = "env.setting", .title = "SETTING", .create = &makeEnvSetting});
    r.add({.kind = K::Setting, .id = "lfo.setting", .title = "SETTING", .create = &makeLfoSetting});
    r.add({.kind = K::List, .id = "slice.grid", .title = "GRID SLICE", .create = &makeSliceGrid});
    r.add({.kind = K::List, .id = "lfo.destination", .title = "DESTINATION", .create = &makeLfoDestination});
    r.add({.kind = K::List, .id = "motion.addParameter", .title = "ADD PARAMETER", .create = &makeAddParameter});
    r.add({.kind = K::List, .id = "browse.filterType", .title = "FILTER TYPE", .create = &makeFilterType});
    r.add({.kind = K::Setting, .id = cmd::kBrowseSetting, .title = "SETTING", .create = &makeBrowseSetting});
    r.add({.kind = K::Message,
           .id = cmd::kSamplingDiscard,
           .title = "Unsaved recording",
           .create = &makeSamplingDiscard});
    r.add({.kind = K::Setting, .id = "sampling.editList", .title = "EDIT", .create = &makeEditList});
    r.add({.kind = K::Dialog, .id = "sampling.saveSelection", .title = "SAVE SELECTION", .create = &makeSaveSelection});
    r.add({.kind = K::Setting, .id = "playback.sampleEdit", .title = "EDIT SAMPLE", .create = &makeSampleEdit});
}
} // namespace gui::popups
