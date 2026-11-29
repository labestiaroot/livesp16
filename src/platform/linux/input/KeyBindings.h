// KEYBOARD MAP on the Linux desktop (UI-120 "all keys remappable"): the user's overrides of the default key map, as
// the KeyMap's KeyResolver and the platform's hal::KeyBindings. A control bound to another key no longer answers to
// its default key; a key taken from another control leaves that one without a key ("—"). Plain keys only (no
// Command / Control combinations); the encoder keys (arrows, ',' '.') and Esc are reserved. The overrides are saved
// as "<control>=<code>,…" (KeyMap codes). Message / UI thread.
#pragma once

#include "hal/Input.h"
#include "platform/linux/input/KeyMap.h"

#include <map>

namespace platform::linux_desktop
{
std::string keyName(int code); // "Z", "1", "F1", "SPACE", "ESC", "RETURN", …

class KeyBindings final : public hal::KeyBindings, public KeyResolver
{
public:
    KeyBindings();

    // hal::KeyBindings
    std::vector<Row> rows() const override;
    bool capture(hal::Control c) override;
    void cancelCapture() override { capturing_ = hal::Control::Count; }
    hal::Control capturing() const override { return capturing_; }
    void reset(hal::Control c) override;
    std::string save() const override;
    void restore(std::string_view text) override;
    std::uint64_t revision() const noexcept override { return revision_; }

    // KeyResolver
    bool offer(int code, unsigned mods) override;
    hal::Control resolve(int code, unsigned mods, hal::Control fallback) override;

    // The key `c` answers to now (0 = none).
    int keyOf(hal::Control c) const;

private:
    void bind(hal::Control c, int code);

    std::map<hal::Control, int> defaults_;  // each control's first default key (the scan order of KeyBindings.cpp)
    std::map<hal::Control, int> overrides_; // control → its key, when not the default
    hal::Control capturing_ = hal::Control::Count;
    std::uint64_t revision_ = 0;
};
} // namespace platform::linux_desktop
