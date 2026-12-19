// BROWSE (browse/Commands.md, LIB-001…018): the library tree of the app's SampleLibrary flattened into view "browse",
// the preview through the SampleHost's PreviewService (installed into the engine's preview voice), loads through
// TrackSamples::loadFile and domain/SampleEdits (one undo step), unload. Listings are read synchronously
// (SampleLibrary::listNow): a folder opens in the frame it is asked for. FILTER TYPE = TEXT lists the hits of
// SampleLibrary::searchNow over every location (LIB-014) for the command "browse.search.<text>" (the search dialog's
// GO). The browse.* preferences are a parameter layer (no catalogue rows), so the screen, its strip and the SETTING
// popup read and write the same values. The tree is the app's, so it outlives the screen: coming back to BROWSE (from
// another screen or track) reopens the folders that were open, listed afresh, with the focus where it was; a search
// keeps that tree for the way back to FOLDER. DELETE removes a file of a writable location after a confirmation.
#include "app/SampleVolumes.h"
#include "app/views/track/TrackShared.h"

#include "app/EngineHost.h"
#include "app/SampleHost.h"
#include "app/SettingsValues.h"
#include "domain/SampleEdits.h"
#include "edit/CommandBus.h"
#include "gui/core/Popup.h"
#include "gui/core/ScreenHost.h"
#include "gui/screens/browse/BrowseView.h"
#include "model/Project.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <string>
#include <system_error>
#include <vector>

namespace app::track
{
namespace
{
namespace fs = std::filesystem;
namespace lib = services::library;
using Row = gui::TreeRowModel;

enum Setting : int
{
    kFilterType,
    kSort,
    kPreview,
    kPreviewVolume,
    kPreviewMonitor,
    kLoadTo
};
constexpr int kSettings = 7; // … LOAD TO, INFO (read-only)
constexpr bool isPersistent(int k) noexcept
{
    return k == kSort || k == kPreview || k == kPreviewVolume || k == kPreviewMonitor || k == kLoadTo;
}
constexpr std::array<std::string_view, kSettings> kKeys = {
    {"browse.filterType", "browse.sort", "browse.preview", "browse.previewVolume", "browse.previewMonitor", "browse.loadTo",
     "browse.info"}};
constexpr std::array<float, kSettings> kDefaults = {{0, 0, 1, 50, 0, 0, 0}};
constexpr std::string_view kFilterLabels[] = {"FOLDER", "TEXT"};
constexpr std::string_view kSortLabels[] = {"A\xE2\x86\x92Z", "Z\xE2\x86\x92"
                                                              "A"};
constexpr std::string_view kOffOnLabels[] = {"OFF", "ON"};
constexpr std::string_view kLoadToLabels[] = {"TRACK", "SLICES", "FOLDER \xE2\x86\x92 TRACKS"};
constexpr std::string_view kPreviewMonitorLabels[] = {"Master + Headphones", "Headphones"};

template <std::size_t N> int formatLabel(const std::string_view (&labels)[N], float v, char* buf, int n) noexcept
{
    const auto i = static_cast<std::size_t>(std::clamp(static_cast<int>(std::lround(v)), 0, static_cast<int>(N) - 1));
    return std::snprintf(buf, static_cast<std::size_t>(n > 0 ? n : 0), "%.*s", static_cast<int>(labels[i].size()),
                         labels[i].data());
}
int formatFilter(const void*, float v, char* buf, int n) noexcept { return formatLabel(kFilterLabels, v, buf, n); }
int formatSort(const void*, float v, char* buf, int n) noexcept { return formatLabel(kSortLabels, v, buf, n); }
int formatOffOn(const void*, float v, char* buf, int n) noexcept { return formatLabel(kOffOnLabels, v, buf, n); }
int formatLoadTo(const void*, float v, char* buf, int n) noexcept { return formatLabel(kLoadToLabels, v, buf, n); }
int formatPreviewMonitor(const void*, float v, char* buf, int n) noexcept
{
    return formatLabel(kPreviewMonitorLabels, v, buf, n);
}
int formatInt(const void*, float v, char* buf, int n) noexcept
{
    return std::snprintf(buf, static_cast<std::size_t>(n > 0 ? n : 0), "%d", static_cast<int>(std::lround(v)));
}
gui::ColumnSpec column(std::string_view label, gui::ColumnSpec::Kind kind, float hi,
                       int (*format)(const void*, float, char*, int) noexcept)
{
    gui::ColumnSpec c;
    c.label = label;
    c.kind = kind;
    c.minValue = 0;
    c.maxValue = hi;
    c.format = format;
    return c;
}
const std::array<gui::ColumnSpec, kSettings> kColumns = {
    {column("FILTER TYPE", gui::ColumnSpec::Kind::Enum, 1, &formatFilter),
     column("SORT", gui::ColumnSpec::Kind::Enum, 1, &formatSort),
     column("PREVIEW", gui::ColumnSpec::Kind::Bool, 1, &formatOffOn),
     column("PREVIEW VOLUME", gui::ColumnSpec::Kind::Integer, 127, &formatInt),
     column("PREVIEW MONITOR", gui::ColumnSpec::Kind::Enum, 1, &formatPreviewMonitor),
     column("LOAD TO", gui::ColumnSpec::Kind::Enum, 2, &formatLoadTo),
     column("INFO", gui::ColumnSpec::Kind::Integer, 0, &formatInt)}};

enum LoadTo : int
{
    kToTrack,
    kToSlices,
    kFolderToTracks
};

struct Node
{
    std::string name, alias;
    fs::path file;
    int level = 0;
    bool folder = false, open = false, message = false, removable = false, readable = true;
    bool deletable = false; // a file of a writable location (DELETE)
    float seconds = 0;
};

struct BrowsePart : std::enable_shared_from_this<BrowsePart>
{
    explicit BrowsePart(Shared& s) : sh(s) {}
    Shared& sh;
    std::vector<Node> nodes;
    std::vector<Row> rows;
    std::vector<gui::screens::BrowseRowInfo> info;
    gui::screens::BrowseView view;
    std::string freeSpace;
    int focus = -1;
    // The load in flight: its row, scene and track (−1 = none).
    int loadingRow = -1, loadingScene = -1, loadingTrack = -1;
    int pendingLoads = 0;
    std::array<float, kSettings> values = kDefaults;
    std::string query, title; // FILTER TYPE = TEXT: the last search ("" = FOLDER)
    // What the tree shows, by alias: its open folders (parents first) and the focused row. Kept across visits.
    struct TreeState
    {
        std::vector<std::string> open;
        std::string focus;
    };
    TreeState folderTree;  // the FOLDER tree while a search shows its hits
    bool visited = false;  // browse.open ran once: later entries resume the tree

    SampleHost* host() const noexcept { return sh.ctx.samples; }
    lib::SampleLibrary& library() const noexcept { return host()->library(); }
    bool validRow(int i) const noexcept { return i >= 0 && i < static_cast<int>(nodes.size()); }

    float getSetting(int k) const
    {
        if (k < 0 || k >= kSettings)
            return 0.0f;
        if (isPersistent(k) && sh.ctx.settings != nullptr)
            return sh.ctx.settings->get(kKeys[static_cast<std::size_t>(k)], 0);
        return values[static_cast<std::size_t>(k)];
    }

    lib::SortOrder sortOrder() const
    {
        return getSetting(kSort) >= 0.5f ? lib::SortOrder::ZToA : lib::SortOrder::AToZ;
    }

    Node nodeOf(const lib::Entry& e, int level) const
    {
        Node n;
        n.name = e.name;
        n.alias = e.aliasPath;
        n.file = e.file;
        n.level = level;
        n.folder = e.folder;
        n.removable = e.removable;
        n.readable = e.readable;
        n.deletable = ! e.folder && ! library().isReadOnly(e.file);
        n.seconds = e.rate > 0 && e.frames > 0 ? static_cast<float>(static_cast<double>(e.frames) / e.rate) : 0.0f;
        return n;
    }

    // FILTER TYPE = TEXT: the hits as one flat list (or the one message row).
    void search(std::string_view text)
    {
        if (query.empty()) // leaving FOLDER: its tree comes back with it
            folderTree = treeState();
        query = text;
        nodes.clear();
        focus = -1;
        values[kFilterType] = 1;
        for (const auto& e : library().searchNow(text))
            if (! e.folder)
                nodes.push_back(nodeOf(e, 0));
        if (nodes.empty())
        {
            Node none;
            none.name = "No samples match \"" + query + "\"";
            none.message = true;
            nodes.push_back(std::move(none));
        }
        title = "TEXT: \"" + query + "\"";
        view.focusRow = 0;
        ++view.focusSerial;
    }

    void roots()
    {
        nodes.clear();
        for (const auto& e : library().listNow("", sortOrder()))
            nodes.push_back(nodeOf(e, 0));
        focus = -1;
    }

    void expand(int i)
    {
        if (! validRow(i) || ! nodes[static_cast<std::size_t>(i)].folder || nodes[static_cast<std::size_t>(i)].open)
            return;
        auto& n = nodes[static_cast<std::size_t>(i)];
        n.open = true;
        std::vector<Node> children;
        for (const auto& e : library().listNow(n.alias, sortOrder()))
            children.push_back(nodeOf(e, n.level + 1));
        if (children.empty())
        {
            Node empty;
            empty.name = "Empty";
            empty.level = n.level + 1;
            empty.message = true;
            children.push_back(std::move(empty));
        }
        nodes.insert(nodes.begin() + i + 1, std::make_move_iterator(children.begin()),
                     std::make_move_iterator(children.end()));
    }

    void collapse(int i)
    {
        if (! validRow(i))
            return;
        auto& n = nodes[static_cast<std::size_t>(i)];
        n.open = false;
        auto end = nodes.begin() + i + 1;
        while (end != nodes.end() && end->level > n.level)
            ++end;
        nodes.erase(nodes.begin() + i + 1, end);
    }

    TreeState treeState() const
    {
        TreeState t;
        for (const auto& n : nodes)
            if (n.folder && n.open)
                t.open.push_back(n.alias);
        if (validRow(focus))
            t.focus = nodes[static_cast<std::size_t>(focus)].alias;
        return t;
    }

    // The roots listed afresh, `t`'s folders reopened where they still exist; the focus on its row, else on `fallback`
    // (clamped). The screen is asked to focus it.
    void restore(const TreeState& t, int fallback = 0)
    {
        roots();
        for (const auto& alias : t.open)
            if (const int i = find(alias); i >= 0)
                expand(i);
        int f = t.focus.empty() ? -1 : find(t.focus);
        if (f < 0)
            f = std::clamp(fallback, 0, std::max(0, static_cast<int>(nodes.size()) - 1));
        view.focusRow = f;
        ++view.focusSerial;
        focusRow(f);
    }

    // browse.resume: the tree as it was left (the first entry opens down to the track's file, as browse.open).
    void resume(int track)
    {
        if (! visited)
        {
            open(track); // open() syncs the persisted preview state itself
            return;
        }
        syncPreviewState(); // SSOT-09 (B2): the engine and the preview service follow the settings from frame 0
        if (! query.empty()) // TEXT: the hits stay, the focus too
        {
            view.focusRow = std::max(0, focus);
            ++view.focusSerial;
            return;
        }
        restore(treeState(), focus);
    }

    int find(std::string_view alias) const noexcept
    {
        for (std::size_t i = 0; i < nodes.size(); ++i)
            if (nodes[i].alias == alias)
                return static_cast<int>(i);
        return -1;
    }

    // The track's assigned file, as an alias path ("" = none).
    std::string assignedPath(int scene, int track) const
    {
        const auto& p = sh.project();
        const auto& id = p.scenes[static_cast<std::size_t>(scene)].tracks[static_cast<std::size_t>(track)].playback.sample;
        if (id.empty())
            return {};
        const auto* ref = p.sample(id);
        return ref != nullptr ? ref->path : std::string {};
    }

    // browse.open: the roots, then down to the track's file (LIB-018).
    void open(int track)
    {
        visited = true;
        syncPreviewState(); // SSOT-09 (B2): the engine and the preview service follow the settings from frame 0
        roots();
        const std::string path = assignedPath(sh.scene(), track & (base::kTracks - 1));
        int target = -1;
        for (std::size_t at = path.find('/'); ! path.empty(); at = path.find('/', at + 1))
        {
            const int i = find(std::string_view(path).substr(0, at));
            if (at == std::string::npos)
            {
                target = i;
                break;
            }
            if (i >= 0)
                expand(i);
        }
        if (target >= 0)
        {
            view.focusRow = target;
            ++view.focusSerial;
            focusRow(target);
        }
    }

    void focusRow(int i)
    {
        focus = i;
        freeSpace.clear();
        if (! validRow(i))
            return;
        const auto& alias = nodes[static_cast<std::size_t>(i)].alias;
        const auto* loc = library().findLocation(std::string_view(alias).substr(0, alias.find('/')));
        if (loc == nullptr)
            return;
        std::error_code ec;
        const auto space = fs::space(loc->root, ec);
        if (ec)
            return;
        char buf[32];
        const double gb = static_cast<double>(space.available) / (1024.0 * 1024.0 * 1024.0);
        if (gb >= 1.0)
            std::snprintf(buf, sizeof buf, "%.1f GB FREE", gb);
        else
            std::snprintf(buf, sizeof buf, "%d MB FREE", static_cast<int>(gb * 1024.0));
        freeSpace = buf;
    }

    void preview(int i)
    {
        auto& pv = host()->preview();
        if (! validRow(i) || nodes[static_cast<std::size_t>(i)].folder || nodes[static_cast<std::size_t>(i)].message)
        {
            pv.stop();
            pv.focus({});
            return;
        }
        pv.focus(nodes[static_cast<std::size_t>(i)].file);
    }

    // SSOT-09 (B2): push the browse.* preview settings' current values into the preview service and the engine
    // bridge on every entry to BROWSE (open/resume), not only when the user edits them: the PREVIEW VOLUME default
    // (50) and PREVIEW ON must hold on the engine from frame 0, and PREVIEW MONITOR must reach the phones router.
    void syncPreviewState()
    {
        const bool previewOn = getSetting(kPreview) >= 0.5f;
        const int vol = std::clamp(static_cast<int>(std::lround(getSetting(kPreviewVolume))), 0, 127);
        const bool phonesOnly = getSetting(kPreviewMonitor) >= 0.5f;
        if (host() != nullptr)
            host()->preview().setEnabled(previewOn);
        if (sh.ctx.engine == nullptr)
            return;
        sh.ctx.engine->bridge().control(engine::bridge::ControlId::PreviewGain,
                                        static_cast<float>(vol) / 127.0f);
        sh.ctx.engine->bridge().control(engine::bridge::ControlId::PreviewPhonesOnly, 0.0f, phonesOnly);
    }

    void setting(int k, int v)
    {
        if (k < 0 || k >= kSettings || k == kSettings - 1)
            return;
        const float clamped = kColumns[static_cast<std::size_t>(k)].clamp(static_cast<float>(v));
        const int iv = static_cast<int>(std::lround(clamped));
        values[static_cast<std::size_t>(k)] = clamped;
        if (isPersistent(k) && sh.ctx.settings != nullptr)
        {
            const auto key = kKeys[static_cast<std::size_t>(k)];
            if (sh.ctx.settings->get(key, 0) != clamped)
                sh.ctx.settings->set(key, 0, clamped);
        }
        switch (k)
        {
        case kFilterType:
            if (iv == 0 && ! query.empty() && host() != nullptr) // back to FOLDER: the tree it left
            {
                query.clear();
                title.clear();
                restore(folderTree);
            }
            break;
        case kSort:
            break;
        case kPreview:
            if (host() != nullptr)
                host()->preview().setEnabled(iv != 0);
            break;
        case kPreviewVolume:
            if (sh.ctx.engine != nullptr)
                sh.ctx.engine->bridge().control(engine::bridge::ControlId::PreviewGain,
                                                static_cast<float>(std::clamp(iv, 0, 127)) / 127.0f);
            break;
        case kPreviewMonitor:
            if (sh.ctx.engine != nullptr)
                sh.ctx.engine->bridge().control(engine::bridge::ControlId::PreviewPhonesOnly, 0.0f, iv != 0);
            break;
        case kLoadTo:
            break;
        default:
            break;
        }
    }

    void fail(const std::string& name, const std::string& why) const
    {
        if (sh.ctx.host == nullptr)
            return;
        gui::MessageRequest m;
        m.icon = gui::glyph::Kind::Error;
        m.title = "Can't load";
        m.lines = {name, why};
        m.buttons = {{"OK", gui::ButtonStyle::Primary}};
        sh.ctx.host->showMessage(std::move(m));
    }

    // One file onto one track: decode on the workers, then the model edit (undoable).
    void loadOne(int scene, int track, const fs::path& file, bool slices)
    {
        auto& tracks = host()->tracks();
        auto roots = library().roots();
        roots.bundle = tracks.roots().bundle;
        tracks.setRoots(std::move(roots));
        ++pendingLoads;
        // PR-SSOT-LOOP-1: which document this load belongs to. A completion landing after replaceProject() (OPEN,
        // CREATE NEW, import) is stale: dropped below instead of writing into the new document.
        const std::uint64_t loadGen = sh.bus().generation();
        std::weak_ptr<BrowsePart> self = weak_from_this();
        tracks.loadFile(base::SceneIndex {scene}, base::TrackIndex {track}, file, base::kEngineRate,
                        [self, slices, loadGen, name = file.filename().string()](base::SceneIndex s, base::TrackIndex t,
                                                                         base::Result<lib::SampleHandle> r,
                                                                         const lib::LoadInfo& loaded) {
                            auto part = self.lock();
                            if (! part)
                                return;
                            part->pendingLoads = std::max(0, part->pendingLoads - 1);
                            if (part->pendingLoads == 0)
                                part->loadingRow = part->loadingScene = part->loadingTrack = -1;
                            if (part->sh.bus().generation() != loadGen)
                                return; // the document was replaced while decoding: a stale completion, dropped
                            if (! r)
                            {
                                part->fail(name, r.error().message);
                                return;
                            }
                            domain::SampleLoad load;
                            load.ref = part->host()->tracks().refFor(loaded.file, loaded);
                            load.frames = r.value() ? r.value()->frames : 0;
                            load.loopStart = loaded.loopStart;
                            load.resetSlices = slices;
                            domain::assignSample(part->sh.bus(), s.value(), t.value(), load);
                        });
    }

    // The tracks of the project whose sample is the library file `alias`.
    int tracksUsing(const std::string& alias) const
    {
        const auto& p = sh.project();
        int n = 0;
        for (const auto& scene : p.scenes)
            for (const auto& t : scene.tracks)
                if (! t.playback.sample.empty())
                    if (const auto* ref = p.sample(t.playback.sample); ref != nullptr && ref->path == alias)
                        ++n;
        return n;
    }

    // DELETE: asks first; the file (.wav/.aif/.flac) and its stock ".dat" sidecar go for good.
    bool requestDelete(int row)
    {
        if (! validRow(row) || ! nodes[static_cast<std::size_t>(row)].deletable || sh.ctx.host == nullptr)
            return false;
        const auto& n = nodes[static_cast<std::size_t>(row)];
        gui::MessageRequest m;
        m.icon = gui::glyph::Kind::Caution;
        m.title = "DELETE SAMPLE";
        m.lines = {"Delete " + n.name + "?", "This cannot be undone."};
        if (const int used = tracksUsing(n.alias); used > 0)
            m.lines.insert(m.lines.begin() + 1, used == 1 ? std::string("1 track of this project uses it.")
                                                          : std::to_string(used) + " tracks of this project use it.");
        m.buttons = {{"CANCEL", gui::ButtonStyle::Plain}, {"DELETE", gui::ButtonStyle::Destructive}};
        m.defaultButton = 0;
        std::weak_ptr<BrowsePart> self = weak_from_this();
        m.onResult = [self, alias = n.alias, file = n.file, name = n.name](int button)
        {
            if (auto part = self.lock(); part && button == 1)
                part->erase(alias, file, name);
        };
        sh.ctx.host->showMessage(std::move(m));
        return true;
    }

    void erase(const std::string& alias, const fs::path& file, const std::string& name)
    {
        if (host() == nullptr || sh.ctx.host == nullptr)
            return;
        if (host()->preview().playing() == file)
            host()->preview().stop();
        std::error_code ec;
        fs::remove(file, ec);
        if (ec) // H-1: fail gracefully on EROFS / permission errors without corrupting tree state
        {
            gui::MessageRequest m;
            m.icon = gui::glyph::Kind::Error;
            m.title = "Can't delete";
            m.lines = {name, ec.message()};
            m.buttons = {{"OK", gui::ButtonStyle::Primary}};
            sh.ctx.host->showMessage(std::move(m));
            sh.ctx.host->showToast("Can't delete " + name);
            return;
        }
        std::error_code ignored;
        fs::remove(fs::path(file.string() + ".dat"), ignored); // the stock firmware's BPM / bars sidecar
        const int row = find(alias);
        auto t = treeState();
        if (t.focus == alias)
            t.focus.clear(); // the row after it takes the focus
        if (query.empty())
            restore(t, row);
        else if (row >= 0) // TEXT: the hit leaves the list
        {
            nodes.erase(nodes.begin() + row);
            view.focusRow = std::clamp(row, 0, std::max(0, static_cast<int>(nodes.size()) - 1));
            ++view.focusSerial;
        }
        sh.ctx.host->showToast("Deleted " + name);
    }

    bool load(int track, int row, int to)
    {
        if (! validRow(row))
            return false;
        const auto& n = nodes[static_cast<std::size_t>(row)];
        if (n.folder || n.message || ! n.readable)
            return false;
        const int target = to >= 0 ? to : static_cast<int>(std::lround(getSetting(kLoadTo)));
        const int scene = sh.scene(), t0 = track & (base::kTracks - 1);
        host()->preview().stop(); // loading silences the preview (PreviewService)
        loadingRow = row;
        loadingScene = scene;
        loadingTrack = t0;
        if (target != kFolderToTracks)
        {
            loadOne(scene, t0, n.file, target == kToSlices);
            return true;
        }
        // FOLDER → TRACKS: the row's folder's loadable files onto this track and the ones after it.
        int first = row;
        while (first > 0 && nodes[static_cast<std::size_t>(first - 1)].level >= n.level)
            --first;
        int t = t0;
        for (int i = first; i < static_cast<int>(nodes.size()) && t < base::kTracks; ++i)
        {
            const auto& m = nodes[static_cast<std::size_t>(i)];
            if (m.level < n.level)
                break;
            if (m.level == n.level && ! m.folder && ! m.message && m.readable)
                loadOne(scene, t++, m.file, false);
        }
        return true;
    }

    const gui::screens::BrowseView* fill()
    {
        if (host() == nullptr)
            return nullptr;
        if (nodes.empty())
            roots();
        rows.resize(nodes.size());
        info.resize(nodes.size());
        const std::string assigned = assignedPath(sh.scene(), sh.track());
        for (std::size_t i = 0; i < nodes.size(); ++i)
        {
            const auto& n = nodes[i];
            auto& r = rows[i];
            r = {};
            r.level = n.level;
            r.kind = n.message ? Row::Kind::Message
                     : n.folder ? (n.open ? Row::Kind::OpenFolder : Row::Kind::ClosedFolder)
                                : Row::Kind::File;
            r.name = n.name;
            const bool internal = n.alias.starts_with(kInternalAlias); // the unit's disk: not a USB volume
            r.usb = n.removable && ! internal;
            // The tree root's locations carry v1's badge: "Samples [INTERNAL]", "Samples [USB]" (addendum p.80).
            if (n.level == 0 && n.folder && ! n.message)
                r.badge = internal ? std::string_view("INTERNAL") : n.removable ? std::string_view("USB") : std::string_view {};
            r.assigned = ! n.folder && ! assigned.empty() && n.alias == assigned;
            r.disabled = ! n.readable;
            info[i] = {! n.folder && ! n.message && n.readable, n.seconds, n.deletable && ! n.message};
        }
        view.rows = rows;
        view.info = info;
        view.title = title;
        view.freeSpace = freeSpace;
        view.assignedEmpty = assigned.empty();
        const auto& pv = host()->preview();
        view.previewing = pv.enabled() && validRow(focus) && ! pv.playing().empty() &&
                          pv.playing() == nodes[static_cast<std::size_t>(focus)].file;
        view.loading = -1;
        view.loadingRow = -1;
        if (loadingTrack >= 0)
        {
            view.loading = host()->tracks().progress(base::SceneIndex {loadingScene}, base::TrackIndex {loadingTrack});
            view.loadingRow = loadingRow;
        }
        return &view;
    }
};
} // namespace

namespace
{
// The browse.* preferences as a parameter layer (project scope; the values live in the part).
class BrowseKeys final : public gui::ParamSource
{
public:
    explicit BrowseKeys(BrowsePart& p) noexcept : part_(p) {}
    const gui::ColumnSpec* spec(std::string_view key) const override
    {
        const int k = index(key);
        return k < 0 ? nullptr : &kColumns[static_cast<std::size_t>(k)];
    }
    float get(std::string_view key, std::uint16_t) const override
    {
        const int k = index(key);
        return k < 0 ? 0.0f : part_.getSetting(k);
    }
    void set(std::string_view key, std::uint16_t, float value) override
    {
        if (! std::isfinite(value))
            return;
        const int k = index(key);
        if (k >= 0 && k != kSettings - 1)
            part_.setting(k, static_cast<int>(std::lround(kColumns[static_cast<std::size_t>(k)].clamp(value))));
    }

private:
    static int index(std::string_view key) noexcept
    {
        for (int k = 0; k < kSettings; ++k)
            if (kKeys[static_cast<std::size_t>(k)] == key)
                return k;
        return -1;
    }
    BrowsePart& part_;
};

struct BrowseHolder
{
    explicit BrowseHolder(Shared& sh) : part(std::make_shared<BrowsePart>(sh)), keys(*part) {}
    std::shared_ptr<BrowsePart> part;
    BrowseKeys keys;
};
} // namespace

void registerBrowse(UiRouter& r, Shared& sh)
{
    // The layer must outlive the router: the holder is kept alive by the router's own handlers.
    auto holder = std::make_shared<BrowseHolder>(sh);
    r.addValues(&holder->keys);
    auto part = holder->part;
    r.addView(params::RouteId::Browse, [holder] { return static_cast<const void*>(holder->part->fill()); });
    auto on = [&r, part](std::string_view id, auto fn) {
        r.addCommand(id, [part, fn](const gui::UiCommand& c) {
            if (part->host() == nullptr)
                return false; // no library: the screen shows "Library not available"
            return fn(*part, c);
        });
    };
    on("browse.open", [](BrowsePart& p, const gui::UiCommand& c) {
        p.open(c.a);
        return true;
    });
    on("browse.resume", [](BrowsePart& p, const gui::UiCommand& c) {
        p.resume(c.a);
        return true;
    });
    on("browse.focus", [](BrowsePart& p, const gui::UiCommand& c) {
        p.focusRow(c.a);
        return true;
    });
    on("browse.preview", [](BrowsePart& p, const gui::UiCommand& c) {
        p.preview(c.a);
        return true;
    });
    on("browse.toggle", [](BrowsePart& p, const gui::UiCommand& c) {
        if (! p.validRow(c.a))
            return false;
        p.setting(kSort, c.b);
        if (p.nodes[static_cast<std::size_t>(c.a)].open)
            p.collapse(c.a);
        else
            p.expand(c.a);
        return true;
    });
    on("browse.load", [](BrowsePart& p, const gui::UiCommand& c) { return p.load(c.a, c.b, c.c); });
    on("browse.unload", [](BrowsePart& p, const gui::UiCommand& c) {
        return domain::unloadSample(p.sh.bus(), p.sh.scene(), c.a & (base::kTracks - 1));
    });
    on("browse.delete", [](BrowsePart& p, const gui::UiCommand& c) { return p.requestDelete(c.a); });
    on("browse.setting", [](BrowsePart& p, const gui::UiCommand& c) {
        p.setting(c.a, c.b);
        return true;
    });
    // The search dialog's GO: the text is the id's tail ("browse.search.kick"); empty = back to FOLDER.
    on("browse.search.", [](BrowsePart& p, const gui::UiCommand& c) {
        const auto text = c.id.substr(std::string_view("browse.search.").size());
        if (text.empty())
        {
            p.setting(kFilterType, 0);
            return true;
        }
        p.search(text);
        return true;
    });
}
} // namespace app::track
