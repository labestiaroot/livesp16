// The screen graph walker (v1 ui/shell/Router.h; UID-206/300): HOME is the root, BACK goes to the parent, the
// breadcrumb is the parent chain's titles; focus is remembered per screen (UI-009). Popup ids are handed to the
// presenter (the shell's popup stack).
#pragma once

#include "gui/core/ScreenSpec.h"

#include <array>
#include <cstdint>
#include <span>
#include <string_view>

namespace gui
{
class PopupPresenter
{
public:
    virtual ~PopupPresenter() = default;
    virtual bool present(std::string_view popupId) = 0; // false: no such popup
    virtual bool popupOpen() const = 0;
    virtual void dismissTop() = 0; // BACK: cancel the top popup
    virtual void dismissAll() = 0; // HOME: close every popup without applying
};

class Navigator
{
public:
    static constexpr std::size_t kMaxDepth = 8;
    static constexpr std::size_t kMaxHistory = 64;
    static constexpr std::size_t kMaxMemory = 64; // explicit LRU eviction when full (oldest at index 0)
    static constexpr std::string_view kRoot = "home";

    explicit Navigator(const ScreenRegistry& screens);
    void setPresenter(PopupPresenter* p) noexcept { presenter_ = p; }

    bool open(std::string_view screenId); // false: unknown screen (and not a popup the presenter knows)
    void back();                          // closes the top popup first, then pops visited history (parent fallback)
    void home();

    const ScreenSpec& current() const;
    bool hasCurrent() const noexcept { return current_ != nullptr; }
    std::span<const std::string_view> breadcrumb() const noexcept { return {titles_.data(), depth_}; }
    std::span<const std::string_view> path() const noexcept { return {ids_.data(), depth_}; }
    std::span<const std::string_view> history() const noexcept { return {history_.data(), historyCount_}; }
    const ScreenSpec* resolve(std::string_view id) const noexcept { return screens_.find(id); }

    int focusOf(std::string_view id) const noexcept;            // remembered focus, −1 = none
    void rememberFocus(int focus) noexcept;                     // for the current screen
    std::uint32_t changes() const noexcept { return changes_; } // bumped on every screen change
    int lastDirection() const noexcept { return direction_; }   // +1 deeper, −1 back up, 0 home / jump

private:
    void setCurrent(const ScreenSpec*, int direction);
    void pushHistory(std::string_view id) noexcept;
    void eraseHistory(std::string_view id) noexcept;

    const ScreenRegistry& screens_;
    PopupPresenter* presenter_ = nullptr;
    const ScreenSpec* current_ = nullptr;
    std::array<std::string_view, kMaxDepth> titles_ {}, ids_ {};
    std::size_t depth_ = 0;
    std::array<std::string_view, kMaxHistory> history_ {};
    std::size_t historyCount_ = 0;
    struct Memory
    {
        std::string_view id;
        int focus;
    };
    // Ordered least-recently-used [0] .. most-recently-used [memoryCount_ - 1]; evicts index 0 when full.
    std::array<Memory, kMaxMemory> memory_ {};
    std::size_t memoryCount_ = 0;
    std::uint32_t changes_ = 0;
    int direction_ = 0;
};
} // namespace gui
