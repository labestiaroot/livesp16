// Popup descriptors (v1 ui/descriptors/PopupSpec.h + ListSpec.h; popups-and-feedback.md UID-900…916): list / setting /
// grid / modal / dialog / message / toast, with sizes and positions from gui/core/Layout.h "Popups". The shell dims
// the frame with the scrim and rebinds the knob strip (UID-125) while a popup is open.
//
// v2: the registry is filled explicitly (gui/screens/Screens.h registerPopups), not by static registrars. A popup a
// feature builds itself (SELECT FX's effect grid, the AS-1 bank list) carries its factory in the entry (`create`);
// without one the shell builds the generic popup of the spec's kind (a List from its ListSpec's source). A list
// source is a plain function, not a registered name.
//
// Descriptors hold string_views and pointers: register only data with static storage.
#pragma once

#include <cstdint>
#include <memory>
#include <span>
#include <string_view>
#include <vector>

namespace gui
{
class ScreenHost;
class PopupWidget;

struct ListItem
{
    std::string_view label;
    std::string_view group {}; // grouping header ("PLAYBACK"); empty = ungrouped
    std::string_view icon {};  // icon id for the icon column
    int value = 0;             // what selecting the row sets (enum index, …)
    bool enabled = true;
};

// Fills `out` (cleared by the caller) for the spec's argument. Message thread.
using ListSourceFn = void (*)(std::string_view argument, std::vector<ListItem>& out);

struct ListSpec
{
    std::string_view id, title;
    ListSourceFn source = nullptr;
    std::string_view argument {};
    bool grouped = false;
    bool iconColumn = false;
    std::string_view binds {}; // the parameter key the selection writes, if any
};

// A knob-strip column bound while the popup is open (UID-125): encoder n edits parameter `key`.
struct PopupBinding
{
    std::uint8_t column; // 0–5
    std::string_view key;
};

struct PopupSpec;
// Builds the popup a feature populates itself; runs on the message thread when the popup opens (it may allocate) and
// reads what it needs through the host. Null result: the shell falls back to the generic popup of the spec.
using PopupFactory = std::unique_ptr<PopupWidget> (*)(const PopupSpec&, ScreenHost&);

struct PopupSpec
{
    enum class Kind : std::uint8_t
    {
        List,
        Setting,
        Grid,
        Modal,
        Dialog,
        Message,
        Toast
    } kind;
    std::string_view id, title;
    const ListSpec* list = nullptr; // List / Grid
    std::span<const PopupBinding> bindings {};
    std::string_view bodyComponent {}; // Modal: the body's factory key in the BodyRegistry (e.g. "BpmQuantizePanel")
    double autoDismissMs = 0;          // Toast / Message: 0 = until dismissed
    std::string_view featureFlag {};
    PopupFactory create = nullptr;
};

class PopupRegistry
{
public:
    void add(const PopupSpec& p) { popups_.push_back(p); }
    const PopupSpec* find(std::string_view id) const noexcept
    {
        for (const auto& p : popups_)
            if (p.id == id && p.featureFlag.empty())
                return &p;
        for (const auto& p : popups_)
            if (p.id == id)
                return &p;
        return nullptr;
    }
    const std::vector<PopupSpec>& all() const noexcept { return popups_; }

private:
    std::vector<PopupSpec> popups_;
};
} // namespace gui
