#include "platform/linux/input/KeyBindings.h"

#include <charconv>

namespace platform::linux_desktop
{
namespace
{
using hal::Control;
constexpr int kFunctionKeys = 12;

bool reserved(int code) noexcept
{
    return code == kKeyLeft || code == kKeyRight || code == kKeyUp || code == kKeyDown || code == ',' || code == '.';
}

// The codes the default map is scanned in: printable keys (KeyMap's normalised, lower-case form), F1–F12, the
// named keys. The first key of a control is its row's key.
std::vector<int> scanOrder()
{
    std::vector<int> codes;
    for (int c = ' '; c < 127; ++c)
        if (! (c >= 'A' && c <= 'Z'))
            codes.push_back(c);
    for (int f = 0; f < kFunctionKeys; ++f)
        codes.push_back(kKeyF1 + f);
    for (int c : {kKeyHome, kKeyEscape, kKeyReturn, kKeyDelete, kKeyBackspace})
        codes.push_back(c);
    return codes;
}
} // namespace

std::string keyName(int code)
{
    switch (code)
    {
    case 0: return "\xE2\x80\x94"; // —
    case ' ': return "SPACE";
    case kKeyLeft: return "LEFT";
    case kKeyRight: return "RIGHT";
    case kKeyUp: return "UP";
    case kKeyDown: return "DOWN";
    case kKeyReturn: return "RETURN";
    case kKeyEscape: return "ESC";
    case kKeyHome: return "HOME";
    case kKeyDelete: return "DEL";
    case kKeyBackspace: return "BACKSPACE";
    default: break;
    }
    if (code >= kKeyF1 && code < kKeyF1 + kFunctionKeys)
        return "F" + std::to_string(code - kKeyF1 + 1);
    if (code >= 'a' && code <= 'z')
        return std::string(1, static_cast<char>(code - 'a' + 'A'));
    if (code > ' ' && code < 127)
        return std::string(1, static_cast<char>(code));
    return "#" + std::to_string(code);
}

KeyBindings::KeyBindings()
{
    for (int code : scanOrder())
        if (const auto c = defaultControl(code); c != Control::Count)
            defaults_.try_emplace(c, code);
}

int KeyBindings::keyOf(Control c) const
{
    if (const auto it = overrides_.find(c); it != overrides_.end())
        return it->second;
    const auto d = defaults_.find(c);
    if (d == defaults_.end())
        return 0;
    for (const auto& [other, code] : overrides_)
        if (code == d->second && other != c)
            return 0; // its key went to another control
    return d->second;
}

std::vector<hal::KeyBindings::Row> KeyBindings::rows() const
{
    std::vector<Row> out;
    for (const auto& [c, code] : defaults_) // std::map: the controls' order
    {
        const int now = keyOf(c);
        out.push_back({c, keyName(now), now != code});
    }
    return out;
}

bool KeyBindings::capture(Control c)
{
    if (! defaults_.contains(c))
        return false;
    capturing_ = c;
    return true;
}

void KeyBindings::bind(Control c, int code)
{
    std::erase_if(overrides_, [&](const auto& o) { return o.second == code && o.first != c; });
    if (defaults_.at(c) == code)
        overrides_.erase(c);
    else
        overrides_[c] = code;
    ++revision_;
}

void KeyBindings::reset(Control c)
{
    const auto d = defaults_.find(c);
    if (d == defaults_.end())
        return;
    bind(c, d->second);
    if (capturing_ == c)
        capturing_ = Control::Count;
}

bool KeyBindings::offer(int code, unsigned mods)
{
    if (capturing_ == Control::Count)
        return false;
    if (code == kKeyEscape)
    {
        capturing_ = Control::Count; // cancelled
        return true;
    }
    if (reserved(code) || (mods & (kModCmd | kModCtrl)) != 0)
        return true; // refused: still waiting
    bind(capturing_, code);
    capturing_ = Control::Count;
    return true;
}

Control KeyBindings::resolve(int code, unsigned mods, Control fallback)
{
    if ((mods & (kModCmd | kModCtrl)) != 0)
        return fallback; // combinations are not remappable
    for (const auto& [c, k] : overrides_)
        if (k == code)
            return c;
    if (fallback != Control::Count && overrides_.contains(fallback))
        return Control::Count; // the control moved to another key
    return fallback;
}

std::string KeyBindings::save() const
{
    std::string out;
    for (const auto& [c, code] : overrides_)
        out += (out.empty() ? "" : ",") + std::string(hal::nameOf(c)) + "=" + std::to_string(code);
    return out;
}

void KeyBindings::restore(std::string_view text)
{
    overrides_.clear();
    while (! text.empty())
    {
        const auto comma = text.find(',');
        const auto item = text.substr(0, comma);
        text = comma == std::string_view::npos ? std::string_view {} : text.substr(comma + 1);
        const auto eq = item.find('=');
        if (eq == std::string_view::npos)
            continue;
        const auto c = hal::controlFromName(item.substr(0, eq));
        int code = 0;
        const auto v = item.substr(eq + 1);
        const bool parsed = std::from_chars(v.data(), v.data() + v.size(), code).ec == std::errc {};
        if (! c || ! defaults_.contains(*c) || ! parsed || code <= 0 || reserved(code) || code == kKeyEscape)
            continue;
        bind(*c, code);
    }
    ++revision_;
}
} // namespace platform::linux_desktop
