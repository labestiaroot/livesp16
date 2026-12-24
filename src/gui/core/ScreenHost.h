// What a screen body sees of the application (plan §12.2; v1 ShellApi + ParamAccess + WidgetArgs). Bodies are the
// feature-level components: they get the host (navigation, selection, the strip, notifications), the view state
// (UiState), the feeds and the parameter source; widgets below them get plain models only.
//
// ParamSource: every value a strip column, rail toggle or body reads and writes, by parameter key. `scope` is
// UiState::trackScope(track) (scene in bits 4–7, track in bits 0–3); a scene or project parameter ignores the bits it
// does not use. The app implements it over the model, the parameter catalogue, the effect descriptors and the
// settings; tests use a table.
#pragma once

#include "gui/core/ColumnSpec.h"
#include "gui/core/Popup.h"
#include "gui/core/ScreenSpec.h"
#include "gui/core/TouchGesture.h"
#include "gui/core/Widget.h"
#include "params/Ids.h"

#include <cstdint>
#include <memory>
#include <string_view>
#include <vector>

namespace gui
{
struct UiState;
class EngineFeeds;
class Progress;
class Toast;

class ParamSource
{
public:
    virtual ~ParamSource() = default;
    virtual const ColumnSpec* spec(std::string_view key) const = 0; // null: unknown here
    virtual float get(std::string_view key, std::uint16_t scope) const = 0;
    virtual void set(std::string_view key, std::uint16_t scope, float value) = 0;
    // Model revision for per-frame caches (Core 0): 0 = no revision tracking (always recompute).
    virtual std::uint64_t revision() const noexcept { return 0; }
    // The step lock of `step` (1–16) on the scope's track: false = not locked.
    virtual bool lockOf(std::string_view key, std::uint16_t scope, int step, float& value) const
    {
        (void)key, (void)scope, (void)step, (void)value;
        return false;
    }
    virtual void setLock(std::string_view key, std::uint16_t scope, int step, float value)
    {
        (void)key, (void)scope, (void)step, (void)value;
    }
    virtual bool setLockMulti(std::string_view key, std::uint16_t scope, std::uint64_t stepMask, float value)
    {
        (void)key;
        (void)scope;
        (void)stepMask;
        (void)value;
        return false;
    }
    virtual std::uint8_t lockModeOf(std::string_view key, std::uint16_t scope, int step) const
    {
        (void)key;
        (void)scope;
        (void)step;
        return 0;
    }
    virtual bool cycleLockMode(std::string_view key, std::uint16_t scope, std::uint64_t stepMask, bool allowRing,
                               std::uint8_t* outMode = nullptr)
    {
        (void)key;
        (void)scope;
        (void)stepMask;
        (void)allowRing;
        (void)outMode;
        return false;
    }
    // A column greyed by a rule of the current values (v1 ColumnRules: e.g. LOOP while TRIGGER MODE is GATE).
    virtual bool columnDisabled(std::string_view key, std::uint16_t scope) const
    {
        (void)key, (void)scope;
        return false;
    }
    // An enum's label (rail options, tile badges); empty when the value has none.
    std::string_view label(std::string_view key, std::uint16_t scope, char* buf, int size) const;
};

// An edit a screen asks the application for that is not a parameter value (v1 called the model's commands directly):
// the app's domain layer applies it to the model and reports refusals with a toast. Ids are the domain's command keys
// (e.g. "track.copy": a = scene 0–15, b = track 0–15, c = 1).
struct UiCommand
{
    std::string_view id;
    int a = 0, b = 0, c = 0;
};

class ScreenHost
{
public:
    virtual ~ScreenHost() = default;
    virtual bool open(std::string_view id) = 0;
    bool open(params::RouteId id) { return open(params::routeName(id)); }
    virtual void back() = 0;
    virtual void home() = 0;
    virtual void selectTrack(int track1Based) = 0;
    virtual void bindStrip(const StripSpec*) = 0; // null = the screen's own strip
    virtual void showToast(std::string_view text) = 0;
    virtual void dragColumn(int column0) = 0;   // the running touch turns the column (UID-163)
    virtual bool command(const UiCommand&) = 0; // false: no domain to take it (tests, or unknown)
    // Read-only data a screen shows that is not a parameter value (scene lists, arranger rows, file lists, effect
    // slots): a plain struct the domain / viewmodel layer keeps current, named by the screen that reads it (the
    // struct is declared next to the screen, gui/screens/<screen>/<Name>View.h). Null: none (the screen shows its
    // empty state). Use viewAs<T>(name).
    virtual const void* view(std::string_view name) const = 0;
    template <class T> const T* viewAs(std::string_view name) const { return static_cast<const T*>(view(name)); }
    virtual UiState& state() = 0;
    virtual const EngineFeeds& feeds() const = 0;
    virtual ParamSource& values() = 0;
    virtual const ScreenSpec& current() const = 0;

    // Popups and feedback (v1 ShellApi; popups-and-feedback.md). open(id) also presents a registered popup. The
    // defaults show nothing (a host without a popup stack); the Shell implements them.
    virtual void showList(ListRequest) {}
    // Open the parameter's custom picker or list its enum values in the current track scope.
    virtual void showOptionList(std::string_view key) { open(key); }
    virtual void showSetting(SettingRequest) {}
    virtual void showGrid(GridRequest) {}
    virtual void showMessage(MessageRequest) {}
    virtual void showDialog(DialogRequest) {}
    virtual Progress* showProgress(ProgressRequest) { return nullptr; } // valid until it closes (done() / cancel)
    virtual Toast* showToast(ToastRequest) { return nullptr; }          // replaces the current toast
    // Pushes a popup widget the screen built itself, with the scrim, strip rebinding and input routing of the
    // built-in ones. Returns it (valid until it closes) or null when the nesting depth refuses it (UID-914).
    virtual PopupWidget* showPopup(std::unique_ptr<PopupWidget> popup)
    {
        (void)popup;
        return nullptr;
    }
    // Persistent caution chips in the status row (UI-299, UID-909): one per cause id; `text` must outlive it.
    virtual void setCaution(std::string_view id, std::string_view text) { (void)id, (void)text; }
    virtual void clearCaution(std::string_view id) { (void)id; }

    // Touch gesture pickup mode and global touch overlay (PR-B4A).
    virtual touch::PickupMode touchPickupMode() const { return touch::PickupMode::Relative; }
    virtual void setTouchOverlay(const touch::TouchOverlayState&) {}
    virtual void clearTouchOverlay() {}
};

struct BodyArgs
{
    RectF bounds{};           // canvas lpx, the template's content (or meter) rect
    std::string_view binds{}; // the meter's bus ("master", "send") / popup id
    ScreenHost* host = nullptr;
};
using BodyFactory = std::unique_ptr<Widget> (*)(const ScreenSpec&, const BodyArgs&);

class BodyRegistry
{
public:
    void add(std::string_view name, BodyFactory f) { entries_.push_back({name, f}); }
    BodyFactory find(std::string_view name) const noexcept
    {
        for (const auto& e : entries_)
            if (e.name == name)
                return e.create;
        return nullptr;
    }

private:
    struct Entry
    {
        std::string_view name;
        BodyFactory create;
    };
    std::vector<Entry> entries_;
};
} // namespace gui
