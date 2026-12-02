#include "base/Names.h"

#include <array>
#include <string_view>

namespace base
{
namespace
{
// Decodes one code point; false on an invalid or overlong sequence.
bool nextCodePoint(std::string_view s, std::size_t& i, char32_t& out) noexcept
{
    const auto b = [&](std::size_t k) { return static_cast<unsigned char>(s[k]); };
    const unsigned char c = b(i);
    int extra = 0;
    char32_t cp = 0;
    if (c < 0x80)
        cp = c;
    else if ((c & 0xE0) == 0xC0)
        extra = 1, cp = c & 0x1F;
    else if ((c & 0xF0) == 0xE0)
        extra = 2, cp = c & 0x0F; // lint-ok: UTF-8 lead byte bits
    else if ((c & 0xF8) == 0xF0)
        extra = 3, cp = c & 0x07;
    else
        return false;
    if (extra > 0 && i + static_cast<std::size_t>(extra) >= s.size())
        return false; // cut short
    for (int k = 1; k <= extra; ++k)
    {
        const unsigned char cc = b(i + static_cast<std::size_t>(k));
        if ((cc & 0xC0) != 0x80)
            return false;
        cp = (cp << 6) | (cc & 0x3F);
    }
    static constexpr std::array<char32_t, 4> kMin {0, 0x80, 0x800, 0x10000};
    if (cp < kMin[static_cast<std::size_t>(extra)] || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF))
        return false;
    i += static_cast<std::size_t>(extra) + 1;
    out = cp;
    return true;
}
} // namespace

std::optional<std::string_view> validateName(std::string_view name) noexcept
{
    if (name.empty())
        return "Enter a name";
    std::size_t i = 0, count = 0;
    char32_t last = 0;
    bool first = true;
    while (i < name.size())
    {
        char32_t c = 0;
        if (! nextCodePoint(name, i, c))
            return "A name must be valid text";
        if (first && c == U'.')
            return "A name cannot start with \".\"";
        first = false;
        if (c < 0x20 || c == 0x7F)
            return "A name cannot contain control characters";
        if (std::u32string_view(U"/\\:*?\"<>|").find(c) != std::u32string_view::npos)
            return "A name cannot contain / \\ : * ? \" < > |";
        if (++count > kMaxNameLength)
            return "A name can have at most 64 characters";
        last = c;
    }
    if (last == U' ' || last == U'.')
        return "A name cannot end with a space or \".\"";
    return std::nullopt;
}
} // namespace base
