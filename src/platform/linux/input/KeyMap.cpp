// Default keyboard map (03-ui/control-surface.md UI-120…122). See KeyMap.h.
#include "platform/linux/input/KeyMap.h"

#include <cstring>

namespace platform::linux_desktop
{
namespace
{
using hal::Control;

// Shifted US symbols and capitals → the key position they share (UI-120 maps positions).
int normalise(int code) noexcept
{
    if (code >= 'A' && code <= 'Z')
        return code - 'A' + 'a';
    constexpr const char* from = "!@#$%^&*()_+{}<>~:\"";
    constexpr const char* to = "1234567890-=[],.`;'";
    if (code > 0 && code < 128)
        if (const char* p = std::strchr(from, code); p != nullptr && *p != 0)
            return to[p - from];
    return code;
}

// Plain keys (no Command/Control): one control each.
Control plainControl(int code) noexcept
{
    switch (code)
    {
    case '1': return hal::pad(13);
    case '2': return hal::pad(14);
    case '3': return hal::pad(15);
    case '4': return hal::pad(16);
    case 'q': return hal::pad(9);
    case 'w': return hal::pad(10);
    case 'e': return hal::pad(11);
    case 'r': return hal::pad(12);
    case 'a': return hal::pad(5);
    case 's': return hal::pad(6);
    case 'd': return hal::pad(7);
    case 'f': return hal::pad(8);
    case 'z': return hal::pad(1);
    case 'x': return hal::pad(2);
    case 'c': return hal::pad(3);
    case 'v': return hal::pad(4);
    case '5': return hal::step(1);
    case '6': return hal::step(2);
    case '7': return hal::step(3);
    case '8': return hal::step(4);
    case '9': return hal::step(5);
    case '0': return hal::step(6);
    case '-': return hal::step(7);
    case '=': return hal::step(8);
    case 't': return hal::step(9);
    case 'y': return hal::step(10);
    case 'u': return hal::step(11);
    case 'i': return hal::step(12);
    case 'o': return hal::step(13);
    case 'p': return hal::step(14);
    case '[': return hal::step(15);
    case ']': return hal::step(16);
    case ' ': return Control::Play;
    case 'b': return Control::Stop;
    case 'g': return Control::Rec;
    case 'n': return Control::ExtTap;
    case 'm': return Control::ExtCue;
    case 'j': return Control::ExtErase;
    case 'k': return Control::ExtAccent;
    // Ours: NUDGE (SYN-005, held) has no key in UI-120; the two keys right of L (US layout).
    case ';': return Control::ExtNudgeDown;
    case '\'': return Control::ExtNudgeUp;
    case '`': return Control::Home;
    case kKeyHome: return Control::Home;
    case kKeyEscape: return Control::Back;
    case kKeyReturn: return Control::SelectorPush;
    case kKeyDelete:
    case kKeyBackspace: return Control::ExtClear;
    default: break;
    }
    if (code >= kKeyF1 && code < kKeyF1 + 12)
    {
        constexpr Control f[] = {Control::Bar1,         Control::Bar2,         Control::Bar3,
                                 Control::Bar4,         Control::PadModeTrack, Control::PadModeMute,
                                 Control::PadModeSlice, Control::PadModeScale, Control::Scene,
                                 Control::Pattern,      Control::StripMode,    Control::StripHold};
        return f[code - kKeyF1];
    }
    return Control::Count;
}

Control commandControl(int code, unsigned mods) noexcept
{
    switch (code)
    {
    case '1': return Control::ExtMixer;
    case '2': return Control::ExtBrowse;
    case '3': return Control::ExtUtility;
    case '4': return Control::ExtProject;
    case 'c': return Control::ExtCopy;
    case 'v': return Control::ExtPaste;
    case 'z': return (mods & kModShift) != 0 ? Control::ExtRedo : Control::ExtUndo;
    default: return Control::Count;
    }
}
} // namespace

hal::Control defaultControl(int code) noexcept
{
    return plainControl(normalise(code));
}

void KeyMap::press(int code, Control c, std::int16_t value, std::int64_t t, std::vector<hal::ControlEvent>& out)
{
    if (heldCount_ < static_cast<int>(held_.size()))
        held_[static_cast<std::size_t>(heldCount_++)] = {code, c};
    out.push_back({hal::ControlEvent::Kind::Press, c, value, hal::kSourceKeyboard, t});
}

void KeyMap::turn(Control c, int detents, bool fine, std::int64_t t, std::vector<hal::ControlEvent>& out)
{
    using Kind = hal::ControlEvent::Kind;
    const bool wrap = fine && ! shift_;
    if (wrap)
        out.push_back({Kind::Press, Control::Shift, 0, hal::kSourceKeyboard, t});
    out.push_back({Kind::Turn, c, static_cast<std::int16_t>(detents), hal::kSourceKeyboard, t});
    if (wrap)
        out.push_back({Kind::Release, Control::Shift, 0, hal::kSourceKeyboard, t});
}

void KeyMap::releaseAll(std::int64_t t, std::vector<hal::ControlEvent>& out)
{
    while (heldCount_ > 0)
        out.push_back({hal::ControlEvent::Kind::Release, held_[static_cast<std::size_t>(--heldCount_)].control, 0,
                       hal::kSourceKeyboard, t});
    accent_ = false;
    if (shift_)
    {
        shift_ = false;
        out.push_back({hal::ControlEvent::Kind::Release, Control::Shift, 0, hal::kSourceKeyboard, t});
    }
}

void KeyMap::modifiers(unsigned mods, std::int64_t t, std::vector<hal::ControlEvent>& out)
{
    const bool shift = (mods & kModShift) != 0;
    if (shift == shift_)
        return;
    shift_ = shift;
    out.push_back({shift ? hal::ControlEvent::Kind::Press : hal::ControlEvent::Kind::Release, Control::Shift, 0,
                   hal::kSourceKeyboard, t});
}

bool KeyMap::key(int code, unsigned mods, bool down, bool repeat, std::int64_t t, std::vector<hal::ControlEvent>& out)
{
    code = normalise(code);
    modifiers(mods, t, out);
    if (! down)
    {
        for (int i = 0; i < heldCount_; ++i)
        {
            auto& h = held_[static_cast<std::size_t>(i)];
            if (h.code != code)
                continue;
            const auto c = h.control;
            h = held_[static_cast<std::size_t>(--heldCount_)];
            if (c == Control::ExtAccent)
                accent_ = false;
            out.push_back({hal::ControlEvent::Kind::Release, c, 0, hal::kSourceKeyboard, t});
            return true;
        }
        return false;
    }

    if (resolver_ != nullptr && ! repeat && ! textMode_ && resolver_->offer(code, mods))
        return true; // KEYBOARD MAP's capture, Ctrl + \ (virtual panel)

    // Text popup open (UI-122): only Esc and Return keep their meaning.
    if (textMode_)
    {
        if (code != kKeyEscape && code != kKeyReturn)
            return false;
        bool isDown = false;
        for (int i = 0; i < heldCount_; ++i)
            isDown = isDown || held_[static_cast<std::size_t>(i)].code == code;
        if (! repeat && ! isDown)
            press(code, plainControl(code), 0, t, out);
        return true;
    }

    // Encoders: repeats allowed (a held arrow keeps turning).
    if (code == kKeyUp || code == kKeyDown)
    {
        turn(hal::knob(column_), code == kKeyUp ? 1 : -1, (mods & kModAlt) != 0, t, out);
        return true;
    }
    if (code == kKeyLeft || code == kKeyRight)
    {
        column_ = code == kKeyLeft ? (column_ > 1 ? column_ - 1 : 1) : (column_ < 6 ? column_ + 1 : 6);
        return true;
    }
    if ((code == ',' || code == '.') && (mods & (kModCmd | kModCtrl)) == 0)
    {
        turn(Control::Selector, code == '.' ? 1 : -1, false, t, out);
        return true;
    }
    if ((mods & kModCtrl) != 0 && code >= '1' && code <= '6')
    {
        column_ = code - '0';
        return true;
    }

    Control c = (mods & kModCmd) != 0 ? commandControl(code, mods)
              : (mods & kModCtrl) != 0 ? Control::Count
                                       : plainControl(code);
    if (resolver_ != nullptr) // the user's key map
        c = resolver_->resolve(code, mods, c);
    if (c == Control::Count)
        return false;
    if (repeat)
        return true; // UI-121: auto-repeat ignored for pads and buttons
    for (int i = 0; i < heldCount_; ++i)
        if (held_[static_cast<std::size_t>(i)].code == code)
            return true; // already down (a repeat that did not say so)
    if (hal::isPad(c))
    {
        const int velocity = accent_ ? 127 : velocity_;
        press(code, c, static_cast<std::int16_t>(velocity), t, out);
        return true;
    }
    if (c == Control::ExtAccent)
        accent_ = true;
    press(code, c, 0, t, out);
    return true;
}
} // namespace platform::linux_desktop
