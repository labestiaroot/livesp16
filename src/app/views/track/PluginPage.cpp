// The PLUGIN page and a PLUGIN track's encoders (freesp16 PR #16's OPEN UI; plan §10.2): view "plugin.page" (the
// selected track's plug-in in the current scene, gui/screens/plugin/PluginView.h) and the commands of
// gui/screens/plugin/Commands.md, over the live instance app/PluginHost holds for that slot: its parameters through
// clap::RemoteControls (the plug-in's pages of 8, an org.sixteen.screen/1 plug-in's knob bank, or the host's pages of
// six; edit gestures), its org.sixteen.screen/2 or /1 canvas through clap::PluginScreen (open while the page is shown,
// rendered in the frame hook when due; the view hands over the pixels, a serial and the rectangles that changed). The
// part holds a reference to the instance it follows (PluginInstrument::retain), so its controls and canvas never
// outlive it, and lets go when the slot's instance changes (another track or scene, SELECT PLUGIN, a restart of the
// slot, the scene leaving the engine's window). Message thread.
//
// PRESETS: the view "plugin.presets" (gui/screens/plugin/PluginPresets.h) is a source over app/PluginPresets for the
// selected track's plug-in in the current scene; a list binds what follows (a load, a save) to the plug-in it listed.
#include "app/PluginHost.h"
#include "app/PluginPresets.h"
#include "app/views/track/TrackShared.h"

#include "gui/screens/plugin/PluginPresets.h"
#include "gui/screens/plugin/PluginView.h"
#include "model/Project.h"
#include "plugin/clap/PluginScreen.h"
#include "plugin/clap/RemoteControls.h"

#include <algorithm>
#include <array>
#include <memory>
#include <string>
#include <vector>

namespace app::track
{
namespace
{
using gui::screens::PluginPageView;
using Status = PluginPageView::Status;
constexpr int kSlots = PluginPageView::kSlots;
static_assert(kSlots == plugin::clap::RemoteControls::kSlots);

struct Page
{
    explicit Page(Shared& s) : sh(s) { dirty.reserve(SIXTEEN_SCREEN_MAX_DIRTY); }
    ~Page() { drop(); }
    Page(const Page&) = delete;
    Page& operator= (const Page&) = delete;

    Shared& sh;
    plugin::adapters::PluginInstrument* node = nullptr; // retained while followed
    std::unique_ptr<plugin::clap::RemoteControls> controls;
    std::unique_ptr<plugin::clap::PluginScreen> screen;
    bool shown = false; // the PLUGIN page is on screen (plugin.screen)
    std::uint32_t nowMs = 0, restarts = 0, paramsSeen = 0;
    int pageSeen = -1, pagesSeen = -1;
    std::array<clap_id, kSlots> idsSeen {};
    bool textsValid = false;
    std::uint64_t serial = 0, changes = 1;
    std::vector<gui::ImageRect> dirty;
    std::array<std::string, kSlots> names, values;
    std::string name, vendor, pageName;
    PluginPageView view;

    plugin::adapters::PluginInstrument* liveNode() const
    {
        auto* host = sh.ctx.plugins;
        if (host == nullptr)
            return nullptr;
        return host->tracks().live(sh.scene(), sh.track()) ? host->tracks().node(sh.scene(), sh.track()) : nullptr;
    }

    void drop()
    {
        if (node == nullptr)
            return;
        screen.reset();   // closes the canvas while the instance is whole
        controls.reset(); // ends open gestures
        node->release();
        node = nullptr;
        serial += 2; // what shows next is drawn and uploaded whole
        dirty.clear();
        textsValid = false;
        ++changes;
    }

    void follow()
    {
        auto* now = liveNode();
        if (now == node)
            return;
        drop();
        if (now == nullptr)
            return;
        now->retain();
        node = now;
        auto& inst = node->instance();
        controls = std::make_unique<plugin::clap::RemoteControls>(inst);
        screen = std::make_unique<plugin::clap::PluginScreen>(inst);
        restarts = inst.restarts();
        if (shown)
            screen->open();
        ++changes;
    }

    void frame(double ms)
    {
        nowMs = static_cast<std::uint32_t>(static_cast<std::uint64_t>(std::max(0.0, ms)));
        follow();
        if (node == nullptr)
            return;
        if (const auto r = node->instance().restarts(); r != restarts) // ports or parameters may have changed
        {
            restarts = r;
            controls->refresh();
            textsValid = false;
        }
        controls->idle(nowMs); // gestures that paused end; the plug-in's page changes
        if (! screen->isOpen() || sh.screenBlank()) // (blanked: what it asks for renders when the screen wakes)
            return;
        const auto d = screen->frame(nowMs);
        if (d.empty())
            return;
        dirty.clear();
        for (const auto& r : d)
            dirty.push_back({static_cast<std::uint16_t>(r.x), static_cast<std::uint16_t>(r.y), r.width, r.height});
        ++serial;
    }

    // The slots' names and value texts, again when a value, the page or its parameters changed.
    void texts()
    {
        auto& inst = node->instance();
        const auto* page = controls->page();
        std::array<clap_id, kSlots> ids {};
        ids.fill(CLAP_INVALID_ID);
        if (page != nullptr)
            ids = page->params;
        if (textsValid && inst.paramsChanged() == paramsSeen && controls->pageIndex() == pageSeen &&
            controls->pageCount() == pagesSeen && ids == idsSeen)
            return;
        textsValid = true;
        paramsSeen = inst.paramsChanged();
        pageSeen = controls->pageIndex();
        pagesSeen = controls->pageCount();
        idsSeen = ids;
        pageName = page != nullptr ? page->name : std::string {};
        view.shiftSlots = false;
        for (int k = 0; k < kSlots; ++k)
        {
            const auto i = static_cast<std::size_t>(k);
            auto& slot = view.slots[i];
            slot = {};
            const auto* p = ids[i] != CLAP_INVALID_ID ? inst.param(ids[i]) : nullptr;
            if (p == nullptr || p->hidden())
            {
                names[i].clear();
                values[i].clear();
                continue;
            }
            const double v = inst.value(p->id), range = p->maxValue - p->minValue;
            names[i] = p->name.empty() ? std::string("?") : p->name;
            values[i] = inst.valueText(p->id, v);
            slot.name = names[i];
            slot.value = values[i];
            slot.norm = range > 0 ? static_cast<float>(std::clamp((v - p->minValue) / range, 0.0, 1.0)) : 0.0f;
            slot.stepped = p->stepped();
            slot.bipolar = p->minValue < 0 && p->maxValue > 0;
            view.shiftSlots = view.shiftSlots || k >= base::kKnobs;
        }
        ++changes;
    }

    const PluginPageView* fill()
    {
        auto* host = sh.ctx.plugins;
        if (host == nullptr)
            return nullptr;
        follow();
        const auto& track =
            sh.project().scenes[static_cast<std::size_t>(sh.scene())].tracks[static_cast<std::size_t>(sh.track())];
        const bool chosen = track.type == model::TrackType::Plugin && ! track.plugin.id.empty();
        Status status = Status::None;
        if (chosen && node != nullptr)
            status = Status::Live;
        else if (chosen)
            status = ! host->scanned() || host->scanning() ||
                             (host->tracks().mounted(sh.scene(), sh.track()) &&
                              ! host->tracks().failed(sh.scene(), sh.track()))
                         ? Status::Loading
                         : Status::Missing;
        if (status != view.status)
            ++changes;
        view.status = status;
        view.error = {};
        if (status == Status::Missing)
            view.error = host->scanner() != nullptr && host->scanner()->plugin(track.plugin.id) != nullptr
                             ? std::string_view("COULD NOT START")
                             : std::string_view("NOT INSTALLED");
        if (node != nullptr)
        {
            const auto& info = node->instance().info();
            if (name != info.name || vendor != info.vendor)
            {
                name = info.name.empty() ? info.id : info.name;
                vendor = info.vendor;
                ++changes;
            }
            texts();
            view.page = controls->pageIndex();
            view.pages = controls->pageCount();
            view.pageName = pageName;
            view.hasScreen = screen->available();
            view.screenOpen = screen->isOpen();
        }
        else
        {
            const auto shownName = track.plugin.name.empty() ? track.plugin.id : track.plugin.name;
            if (name != shownName)
            {
                name = shownName;
                vendor.clear();
                ++changes;
            }
            view.page = view.pages = 0;
            view.pageName = {};
            view.slots = {};
            view.shiftSlots = view.hasScreen = view.screenOpen = false;
        }
        view.name = name;
        view.vendor = vendor;
        view.screen = {};
        if (view.screenOpen)
            view.screen = {screen->pixels(), screen->width(), screen->height(), screen->stride(), serial, dirty};
        view.changes = changes;
        return &view;
    }

    bool command(const gui::UiCommand& c)
    {
        follow();
        if (c.id == "plugin.screen")
        {
            shown = c.a != 0;
            if (screen != nullptr && shown && ! screen->isOpen())
                screen->open();
            else if (screen != nullptr && ! shown)
                screen->close();
            serial += 2;
            dirty.clear();
            ++changes;
            return true;
        }
        if (node == nullptr)
            return false; // nothing runs on the selected track
        if (c.id == "plugin.turn")
        {
            const int knob = c.a;
            const bool shift = (c.c & 1) != 0;
            if (shift && controls->paramFor(knob, true) != nullptr)
                return controls->turn(knob, true, c.b, nowMs); // SHIFT: slots 7–8
            return controls->turn(knob, false, c.b, nowMs, shift);
        }
        if (c.id == "plugin.page")
        {
            const int to = std::clamp(controls->pageIndex() + c.a, 0, std::max(0, controls->pageCount() - 1));
            if (to == controls->pageIndex() || ! controls->selectPage(to))
                return false;
            ++changes;
            return true;
        }
        if (! screen->isOpen())
            return false;
        bool used = false;
        if (c.id == "plugin.touch")
            used = screen->touch(c.a, c.b, c.c);
        else if (c.id == "plugin.selector")
            used = screen->selectorTurn(c.a);
        else if (c.id == "plugin.push")
            used = screen->selectorPush();
        controls->syncScreenBank(); // an org.sixteen.screen/1 plug-in may name other encoders' parameters now
        return used;
    }
};

// The PRESETS source of the selected track's instrument (PluginHost::presetSlot), made with the host.
struct Presets
{
    explicit Presets(Shared& s) : sh(s) {}
    Shared& sh;
    std::unique_ptr<PresetSource> source;
    gui::screens::PluginPresetsView view;

    const gui::screens::PluginPresetsView* fill()
    {
        auto* host = sh.ctx.plugins;
        if (host == nullptr)
            return nullptr;
        if (source == nullptr)
        {
            source = std::make_unique<PresetSource>(host->presets(),
                                                    [this, host] { return host->presetSlot(sh.scene(), sh.track()); });
            view.source = source.get();
        }
        return &view;
    }
};
} // namespace

void registerPluginPage(UiRouter& r, Shared& sh)
{
    auto presets = std::make_shared<Presets>(sh);
    r.addView(params::RouteId::PluginPresets, [presets] { return static_cast<const void*>(presets->fill()); });
    auto part = std::make_shared<Page>(sh);
    r.addView(params::RouteId::PluginPage, [part] { return static_cast<const void*>(part->fill()); });
    r.addFrame([part](double nowMs) { part->frame(nowMs); });
    for (const char* id :
         {"plugin.screen", "plugin.turn", "plugin.page", "plugin.touch", "plugin.selector", "plugin.push"})
        r.addCommand(id, [part](const gui::UiCommand& c) { return part->command(c); });
}
} // namespace app::track
