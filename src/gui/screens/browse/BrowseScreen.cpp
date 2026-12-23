// BROWSE (07-ui-design/screens/browse.md; UI-310…315, UI-346, UID-675…686; v1 ui/screens/browse). Template
// rail+content with the dense six-item rail, context bar trackContext. ListTable tree of the library's locations
// (virtualised, 9 rows); push on a folder expands / collapses, push on a file loads it onto the selected track (inline
// progress, never blocking, UID-686); SHIFT + turn jumps folder to folder (LIB-017); PREVIEW on plays the focused file
// (UI-313); the assigned file is accent with ✓; USB marks removable files; UNLOAD acts at once with a toast, undoable
// (UID-683); DELETE (alert-coloured) removes the focused file after a confirmation. FILTER TYPE = TEXT opens the
// search dialog. BACK goes up a folder (closes the focused row's folder, or the open folder under the focus; a search
// goes back to FOLDER) and leaves the screen only from the closed roots. Entering resumes the tree as it was left.
// The compact rail is the shell's; every item runs this screen's action (RailOwner: FILTER TYPE list, PREVIEW,
// SETTING popup, ASSIGNED SAMPLE, UNLOAD, DELETE) and its state (value, on, disabled).
// v1 drove the library itself (m1::BrowseSource, async lists); here the domain's library adapter keeps the tree in the
// "browse" view (BrowseView.h) and the screen asks with UiCommands (browse/Commands.md).
// The browse.* preferences (FILTER TYPE, SORT, PREVIEW, PREVIEW VOLUME, LOAD TO; INFO read-only) have no catalogue
// row: screen-local columns, read through the ParamSource when it knows the key, else kept here with v1's defaults.
#include "gui/screens/browse/BrowseView.h"

#include "gui/core/Layout.h"
#include "gui/core/Owners.h"
#include "gui/core/Touch.h"
#include "gui/core/TouchGesture.h"
#include "gui/core/UiState.h"
#include "gui/screens/Screens.h"
#include "gui/widgets/Button.h"
#include "gui/widgets/OptionSelector.h"
#include "gui/widgets/ParamColumn.h"
#include "gui/widgets/RailItem.h"
#include "gui/widgets/Toggle.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>

namespace gui::screens
{
namespace
{
namespace L = layout;
using Kind = hal::ControlEvent::Kind;

// The strip's settings (v1 core/params/catalogue/library.cpp).
enum Setting : int
{
    kFilterType,
    kSort,
    kPreview,
    kPreviewVolume,
    kPreviewMonitor,
    kLoadTo,
    kInfo,
    kSettings
};
constexpr std::array<std::string_view, kSettings> kSettingKeys = {
    {"browse.filterType", "browse.sort", "browse.preview", "browse.previewVolume", "browse.previewMonitor", "browse.loadTo",
     "browse.info"}};
constexpr std::array<float, kSettings> kSettingDefaults = {{0, 0, 1, 50, 0, 0, 0}};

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
int formatFilter(const void*, float v, char* buf, int n) noexcept
{
    return formatLabel(kFilterLabels, v, buf, n);
}
int formatSort(const void*, float v, char* buf, int n) noexcept
{
    return formatLabel(kSortLabels, v, buf, n);
}
int formatOffOn(const void*, float v, char* buf, int n) noexcept
{
    return formatLabel(kOffOnLabels, v, buf, n);
}
int formatLoadTo(const void*, float v, char* buf, int n) noexcept
{
    return formatLabel(kLoadToLabels, v, buf, n);
}
int formatPreviewMonitor(const void*, float v, char* buf, int n) noexcept
{
    return formatLabel(kPreviewMonitorLabels, v, buf, n);
}
int formatInteger(const void*, float v, char* buf, int n) noexcept
{
    return std::snprintf(buf, static_cast<std::size_t>(n > 0 ? n : 0), "%ld", std::lround(v));
}
// INFO: the focused file's length in seconds (v1 formatLength).
int formatLength(const void*, float seconds, char* buf, int n) noexcept
{
    const auto size = static_cast<std::size_t>(n > 0 ? n : 0);
    if (seconds <= 0)
        return std::snprintf(buf, size, "-");
    if (seconds < 60)
        return std::snprintf(buf, size, "%.2f s", static_cast<double>(seconds));
    const int whole = static_cast<int>(seconds);
    return std::snprintf(buf, size, "%d:%02d", whole / 60, whole % 60);
}

ColumnSpec column(std::string_view label, ColumnSpec::Kind kind, float maxValue,
                  int (*format)(const void*, float, char*, int) noexcept)
{
    ColumnSpec c;
    c.label = label;
    c.kind = kind;
    c.minValue = 0;
    c.maxValue = maxValue;
    c.format = format;
    return c;
}
const std::array<ColumnSpec, kSettings> kColumns = {{
    column("FILTER TYPE", ColumnSpec::Kind::Enum, 1, &formatFilter),
    column("SORT", ColumnSpec::Kind::Enum, 1, &formatSort),
    column("PREVIEW", ColumnSpec::Kind::Enum, 1, &formatOffOn),
    column("PREVIEW VOLUME", ColumnSpec::Kind::Integer, 127, &formatInteger),
    column("PREVIEW MONITOR", ColumnSpec::Kind::Enum, 1, &formatPreviewMonitor),
    column("LOAD TO", ColumnSpec::Kind::Enum, 2, &formatLoadTo),
    column("INFO", ColumnSpec::Kind::Continuous, 86400, &formatLength),
}};

constexpr int kRailFilter = 0, kRailPreview = 1, kRailSetting = 2, kRailAssigned = 3, kRailUnload = 4, kRailDelete = 5;

// PR-D2 D-12/D-13: Centered floating modal over dimmed surface (inner {104,188,1072,464} above KnobStrip).
constexpr RectF kModalInner {104, 188, 1072, 464};
constexpr RectF kModalList {280, 188, 896, 464};
constexpr RectF modalRailItem(int index) noexcept
{
    return {104.0f, 188.0f + 76.0f * static_cast<float>(index), 160.0f, 68.0f};
}
static_assert(L::onGrid(kModalInner) && L::onGrid(kModalList) && L::onGrid(modalRailItem(0)) &&
              L::onGrid(modalRailItem(5)));

class BrowseBody final : public Widget, public RailOwner, public StripOwner, public LeaveGuard
{
public:
    explicit BrowseBody(const BodyArgs& a) : host_(a.host)
    {
        settings_ = kSettingDefaults;
        if (host_ != nullptr)
            host_->command({"browse.resume", host_->state().selectedTrack - 1, 0, 0}); // as left (LIB-018 at first)
    }
    ~BrowseBody() override
    {
        if (host_ != nullptr && previewRow_ >= 0)
            host_->command({"browse.preview", -1, 0, 0}); // leaving stops the preview
    }
    RectF bounds() const noexcept override { return kModalInner; }

    void build(DrawList& dl, const UiContext& ctx) const override
    {
        if (host_ == nullptr)
            return;
        const_cast<BrowseBody*>(this)->sync();
        const auto* v = view();
        ListTableModel m;
        m.title = v != nullptr && ! v->title.empty() ? v->title : std::string_view("FOLDER");
        m.sort = kSortLabels[setting(kSort) >= 0.5f ? 1 : 0];
        m.freeSpace = v != nullptr ? v->freeSpace : std::string_view {};
        m.rows = v != nullptr ? v->rows : std::span<const TreeRowModel>(&kUnavailable, 1);
        m.first = first_;
        m.focused = focus_;
        m.previewing = v != nullptr && v->previewing;
        m.loading = v != nullptr ? v->loading : -1.0f;
        m.loadingRow = v != nullptr ? v->loadingRow : -1;
        ListTable::draw(dl, ctx, m, kModalList);
    }

    bool dirty(double) const override
    {
        const auto* v = view();
        return v != nullptr && (v->loadingRow >= 0 || v->focusSerial != focusSerial_);
    }

    bool handle(const hal::ControlEvent& e, UiContext&) override
    {
        if (host_ == nullptr)
            return false;
        sync();
        if (e.control == hal::Control::Selector && e.kind == Kind::Turn)
        {
            if (host_->state().shift) // SHIFT + turn: folder to folder (LIB-017)
            {
                int i = focus_;
                for (int n = 0; n < std::abs(e.value); ++n)
                {
                    int j = i + (e.value > 0 ? 1 : -1);
                    while (j >= 0 && j < rowCount() && ! isFolder(j))
                        j += e.value > 0 ? 1 : -1;
                    if (j < 0 || j >= rowCount())
                        break;
                    i = j;
                }
                setFocus(i);
            }
            else
                setFocus(focus_ + e.value);
            return true;
        }
        if (e.control == hal::Control::SelectorPush && e.kind == Kind::Press)
        {
            activate(focus_);
            return true;
        }
        if (! touch::isTouch(e))
            return false;
        const float x = touch::x(e), y = touch::y(e);
        if (! std::isfinite(x) || ! std::isfinite(y))
            return false;
        constexpr float kListRowY0 = kModalList.y + ListTable::kHeaderH;
        const RectF listRows{kModalList.x, kListRowY0, kModalList.w,
                             ListTable::kRowH * static_cast<float>(ListTable::kVisible)};
        if (e.value == touch::kDown)
        {
            if (contains(listRows, x, y))
            {
                touchScroll_.begin(y, ListTable::kRowH);
                const int row = first_ + static_cast<int>((y - kListRowY0) / ListTable::kRowH);
                touchRow_ = (row >= 0 && row < rowCount()) ? row : -1;
                return true;
            }
            touchScroll_.cancel();
            touchRow_ = -1;
            return contains(bounds(), x, y);
        }
        if (e.value == touch::kDrag)
        {
            if (! touchScroll_.active())
                return false;
            const auto sr = touchScroll_.move(y, host_->state().shift);
            if (sr.dragging && sr.deltaRows != 0)
            {
                const int maxFirst = std::max(0, rowCount() - ListTable::kVisible);
                first_ = std::clamp(first_ + sr.deltaRows, 0, maxFirst);
            }
            return true;
        }
        if (e.value == touch::kUp)
        {
            if (! touchScroll_.active())
                return false;
            const auto sr = touchScroll_.end();
            const int row = touchRow_;
            touchRow_ = -1;
            if (sr.wasCleanTap && row >= 0 && row < rowCount())
            {
                if (row == focus_)
                    activate(row); // click the focused row = load / expand (UI-341)
                else
                    setFocus(row);
            }
            return true;
        }
        return false;
    }

    // --- RailOwner: every item is this screen's action inside the floating modal ---
    bool railRect(int index, const RailItemSpec&, RectF& rect) const override
    {
        rect = modalRailItem(index);
        return true;
    }
    bool railDraw(int index, const RailItemSpec& item, const RailItemState& st, DrawList& dl,
                  const UiContext& ctx) const override
    {
        const auto r = modalRailItem(index);
        switch (item.kind)
        {
        case RailItemSpec::Kind::Option:
            OptionSelector::draw(dl, ctx, r, {item.label, st.value, st.disabled, st.pressed, st.focused});
            break;
        case RailItemSpec::Kind::Toggle:
            Toggle::draw(dl, ctx, r, {item.label, st.on, st.disabled, st.pressed, st.focused, st.onColour});
            break;
        case RailItemSpec::Kind::Button:
            Button::draw(dl, ctx, r,
                         {item.label, st.destructive ? ButtonStyle::Destructive : ButtonStyle::Plain, st.disabled,
                          st.pressed, st.focused});
            break;
        }
        return true;
    }
    bool railActivate(int index, const RailItemSpec&, float, float) override
    {
        if (host_ == nullptr)
            return false;
        railAction(index);
        return true;
    }
    void railState(int index, const RailItemSpec&, RailItemState& st) const override
    {
        if (host_ == nullptr)
            return;
        const auto* v = view();
        const bool empty = v == nullptr || v->assignedEmpty;
        switch (index)
        {
        case kRailFilter:
            st.value = kFilterLabels[filterText() ? 1 : 0];
            break;
        case kRailPreview:
            st.on = setting(kPreview) >= 0.5f;
            break;
        case kRailAssigned:
            st.disabled = empty || filterText();
            break;
        case kRailUnload:
            st.disabled = empty;
            break;
        case kRailDelete:
            st.destructive = true;
            st.disabled = ! deletable(focus_);
            break;
        default:
            break;
        }
    }

    // --- StripOwner: the browse.* columns ---
    const ColumnSpec* stripSpec(std::string_view key) const override
    {
        for (int k = 0; k < kSettings; ++k)
            if (key == kSettingKeys[static_cast<std::size_t>(k)])
                return &kColumns[static_cast<std::size_t>(k)];
        return nullptr;
    }
    void stripColumn(int column0, ParamColumnModel& c) const override
    {
        if (column0 < 0 || column0 >= kSettings || c.spec != &kColumns[static_cast<std::size_t>(column0)])
            return;
        c.value = column0 == kInfo ? info() : setting(column0);
        auto& text = columnText_[static_cast<std::size_t>(column0)];
        const int len = c.spec->formatValue(c.value, text.data(), static_cast<int>(text.size()));
        c.valueText = {text.data(), static_cast<std::size_t>(std::max(0, len))};
    }
    bool stripTurn(int column0, const ColumnSpec& spec, int detents, bool fine) override
    {
        if (column0 < 0 || column0 >= kSettings || &spec != &kColumns[static_cast<std::size_t>(column0)])
            return false;
        if (column0 != kInfo) // INFO: the focused file's length, never stored (no detents)
            setSetting(column0, spec.step(setting(column0), detents, fine));
        return true;
    }

    // --- LeaveGuard: BACK goes up a folder before it leaves ---
    bool mayLeave(std::string_view target) override { return ! target.empty() || host_ == nullptr || ! goUp(); }

private:
    static constexpr TreeRowModel kUnavailable {0, TreeRowModel::Kind::Message, "Library not available", {}, {},
                                                false, false, true};

    const BrowseView* view() const noexcept { return host_->viewAs<BrowseView>("browse"); }
    int rowCount() const noexcept
    {
        const auto* v = view();
        return v != nullptr ? static_cast<int>(v->rows.size()) : 0;
    }
    bool isFolder(int i) const noexcept
    {
        const auto k = view()->rows[static_cast<std::size_t>(i)].kind;
        return k == TreeRowModel::Kind::ClosedFolder || k == TreeRowModel::Kind::OpenFolder;
    }
    bool loadable(int i) const noexcept
    {
        const auto* v = view();
        return v != nullptr && i >= 0 && i < static_cast<int>(v->info.size()) &&
               v->info[static_cast<std::size_t>(i)].loadable;
    }
    bool deletable(int i) const noexcept
    {
        const auto* v = view();
        return v != nullptr && i >= 0 && i < static_cast<int>(v->info.size()) &&
               v->info[static_cast<std::size_t>(i)].deletable;
    }
    float info() const noexcept
    {
        const auto* v = view();
        return v != nullptr && focus_ >= 0 && focus_ < static_cast<int>(v->info.size())
                   ? v->info[static_cast<std::size_t>(focus_)].seconds
                   : 0.0f;
    }
    float setting(int k) const
    {
        const auto key = kSettingKeys[static_cast<std::size_t>(k)];
        if (host_->values().spec(key) != nullptr)
            return host_->values().get(key, 0);
        return settings_[static_cast<std::size_t>(k)];
    }
    void setSetting(int k, float v)
    {
        const auto key = kSettingKeys[static_cast<std::size_t>(k)];
        if (host_->values().spec(key) != nullptr)
            host_->values().set(key, 0, v);
        else
            settings_[static_cast<std::size_t>(k)] = v;
        host_->command({"browse.setting", k, static_cast<int>(std::lround(v)), 0});
        if (k == kPreview)
            previewNow();
    }
    bool filterText() const { return setting(kFilterType) >= 0.5f; }

    // The domain's focus requests (entry, ASSIGNED SAMPLE) and a list that changed under the focus.
    void sync()
    {
        const auto* v = view();
        if (v == nullptr)
            return;
        if (v->focusSerial != focusSerial_)
        {
            focusSerial_ = v->focusSerial;
            if (v->focusRow >= 0)
                setFocus(v->focusRow);
        }
        if (focus_ >= rowCount())
            setFocus(rowCount() - 1);
    }

    void setFocus(int i)
    {
        const int n = rowCount();
        if (n == 0)
            return;
        focus_ = std::clamp(i, 0, n - 1);
        first_ = ListTable::scrollFor(focus_, first_, n);
        host_->command({"browse.focus", focus_, 0, 0}); // the free space of its location (LIB-004)
        previewNow();
    }
    // PREVIEW on: the focused file plays; moving away (or a folder) stops it (UI-313).
    void previewNow()
    {
        const int next = setting(kPreview) >= 0.5f && loadable(focus_) ? focus_ : -1;
        if (next != previewRow_)
        {
            previewRow_ = next;
            host_->command({"browse.preview", next, 0, 0});
        }
    }

    void activate(int i)
    {
        if (i < 0 || i >= rowCount())
            return;
        if (isFolder(i))
        {
            host_->command({"browse.toggle", i, static_cast<int>(std::lround(setting(kSort))), 0});
            return;
        }
        if (loadable(i)) // inline progress in the view; a failure is the domain's "Can't load" message
            host_->command({"browse.load", host_->state().selectedTrack - 1, i,
                            static_cast<int>(std::lround(setting(kLoadTo)))});
    }

    // BACK: a search goes back to FOLDER; an open folder under the focus closes; a row inside a folder closes that
    // folder and focuses it. False: at the roots with nothing to close (BACK leaves).
    bool goUp()
    {
        sync();
        if (filterText())
        {
            setSetting(kFilterType, 0);
            return true;
        }
        if (focus_ < 0 || focus_ >= rowCount())
            return false;
        const auto rows = view()->rows;
        const int level = rows[static_cast<std::size_t>(focus_)].level;
        int folder = focus_; // an open folder under the focus (just opened): that one
        if (rows[static_cast<std::size_t>(focus_)].kind != TreeRowModel::Kind::OpenFolder)
        {
            if (level == 0)
                return false;
            while (folder > 0 && rows[static_cast<std::size_t>(folder)].level >= level)
                --folder;
        }
        host_->command({"browse.toggle", folder, static_cast<int>(std::lround(setting(kSort))), 0});
        setFocus(folder);
        return true;
    }

    void railAction(int i)
    {
        const auto* v = view();
        const int t0 = host_->state().selectedTrack - 1;
        switch (i)
        {
        case kRailFilter: // FILTER TYPE: FOLDER / TEXT (TEXT opens the search dialog `browse.search`)
            host_->open("browse.filterType");
            break;
        case kRailPreview:
            setSetting(kPreview, setting(kPreview) >= 0.5f ? 0.0f : 1.0f);
            break;
        case kRailSetting: // PREVIEW MONITOR, PREVIEW VOLUME
            host_->open("browse.setting");
            break;
        case kRailAssigned: // ASSIGNED SAMPLE: collapse to the roots, then open down to it (LIB-018)
            if (v != nullptr && ! v->assignedEmpty && ! filterText())
                host_->command({"browse.open", t0, 0, 0});
            break;
        case kRailUnload: // UNLOAD: at once, undoable, with a toast (UID-683)
            if (v != nullptr && ! v->assignedEmpty)
            {
                host_->command({"browse.unload", t0, 0, 0});
                host_->showToast("Unloaded");
            }
            break;
        case kRailDelete: // DELETE: the app asks first (DELETE SAMPLE)
            if (deletable(focus_))
                host_->command({"browse.delete", focus_, 0, 0});
            break;
        default:
            break;
        }
    }

    ScreenHost* host_;
    int focus_ = 0, first_ = 0, previewRow_ = -1;
    std::uint32_t focusSerial_ = 0;
    std::array<float, kSettings> settings_ {};
    mutable std::array<std::array<char, 32>, kSettings> columnText_ {};
    touch::TouchScroll touchScroll_{};
    int touchRow_ = -1;
};

std::unique_ptr<Widget> makeListTable(const ScreenSpec&, const BodyArgs& a)
{
    return std::make_unique<BrowseBody>(a);
}

constexpr RailItemSpec kBrowseRail[] = {{RailItemSpec::Kind::Option, "FILTER TYPE"},
                                        {RailItemSpec::Kind::Toggle, "PREVIEW"},
                                        {RailItemSpec::Kind::Button, "SETTING"},
                                        {RailItemSpec::Kind::Button, "ASSIGNED SAMPLE"},
                                        {RailItemSpec::Kind::Button, "UNLOAD"},
                                        {RailItemSpec::Kind::Button, "DELETE"}};
} // namespace

void registerBrowse(ScreenRegistry& screens, BodyRegistry& bodies)
{
    bodies.add("ListTable", &makeListTable);
    screens.add(ScreenSpec {.id = "track.browse",
                            .title = "BROWSE",
                            .parent = "track.menu",
                            .body = BodyTemplate::RailContent,
                            .contextBar = ContextBarKind::TrackContext,
                            .rail = kBrowseRail,
                            .bodyComponent = "ListTable",
                            .strip = {"BROWSE",
                                      {"browse.filterType", "browse.sort", "browse.preview", "browse.previewVolume",
                                       "browse.loadTo", "browse.info"}},
                            .modal = true});
}
} // namespace gui::screens
