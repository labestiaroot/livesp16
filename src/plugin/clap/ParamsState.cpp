#include "plugin/clap/ParamsState.h"

#include <bit>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <system_error>

namespace plugin::clap
{
namespace
{
constexpr int kJuceDecimals = 17; // PR #16: juce::JSON::toString(values, true, 17)
constexpr int kDigits = 17;       // sp16plugins 7.2: up to 17 significant digits

// juce::String's reduceLengthOfFloatString: trailing zeros of the fraction dropped (one kept after the point), the
// exponent's sign '+' and leading zeros dropped, a zero exponent dropped.
std::string reduceFloat(const std::string& s)
{
    const std::size_t end = s.size();
    std::size_t trimStart = end, trimEnd = end, expStart = end, expEnd = end;
    char current = '\0';
    for (std::size_t c = end - 1; c > 0; --c)
    {
        current = s[c];
        if (current == '0' && c + 1 == trimStart)
            --trimStart;
        else if (current == '.')
        {
            if (trimStart == c + 1 && trimStart != end && s[trimStart] == '0')
                ++trimStart;
            break;
        }
        else if (current == 'e' || current == 'E')
        {
            std::size_t next = c + 1;
            if (next != end)
            {
                if (s[next] == '-')
                    ++next;
                expStart = next;
                if (next != end && s[next] == '+')
                    ++next;
                expEnd = next;
            }
            while (next != end && s[next] == '0')
            {
                ++next;
                expEnd = next;
            }
            if (expEnd == end)
                expStart = c;
            trimStart = c;
            trimEnd = trimStart;
        }
    }
    if ((trimStart != trimEnd && current == '.') || expStart != expEnd)
    {
        if (trimStart == trimEnd)
            return s.substr(0, expStart) + s.substr(expEnd);
        if (expStart == expEnd)
            return s.substr(0, trimStart) + s.substr(trimEnd);
        if (trimEnd == expStart)
            return s.substr(0, trimStart) + s.substr(expEnd);
        return s.substr(0, trimStart) + s.substr(trimEnd, expStart - trimEnd) + s.substr(expEnd);
    }
    return s;
}

std::string formatted(double v, std::chars_format format, int decimals)
{
    char buf[64];
    const auto r = std::to_chars(buf, buf + sizeof buf, v, format, decimals);
    return r.ec == std::errc() ? std::string(buf, r.ptr) : std::string("0.0");
}

// juce's serialiseDouble(v, 17) as JSON::writeToStream calls it for a double (PR #16).
std::string juceNumber(double v)
{
    const double a = std::fabs(v);
    if (a >= 1.0e6 || a <= 1.0e-5)
        return reduceFloat(formatted(v, std::chars_format::scientific, kJuceDecimals));
    if (static_cast<double>(static_cast<int>(v)) == v)
        return formatted(v, std::chars_format::fixed, 1);
    return reduceFloat(formatted(v, std::chars_format::fixed, kJuceDecimals));
}

// The significant digits of a number's spelling: its mantissa's digits, leading zeros left out.
int significantDigits(std::string_view s) noexcept
{
    int n = 0;
    bool leading = true;
    for (const char c : s.substr(0, s.find_first_of("eE")))
    {
        if (c < '0' || c > '9')
            continue;
        leading = leading && c == '0';
        n += leading ? 0 : 1;
    }
    return n;
}

// PR #16's spelling where it keeps sp16plugins 7.2's promise (at most 17 significant digits, reading back as the same
// double), so a state saved by either host stays the same bytes; printf's %.17g, without the locale, where it does not
// (JUCE wrote 123.456 as 123.45600000000000307 and 1e-6 as 9.99999999999999955e-7).
std::string jsonNumber(double v)
{
    std::string s = juceNumber(v);
    double back = 0.0;
    const auto r = std::from_chars(s.data(), s.data() + s.size(), back);
    if (r.ec == std::errc() && r.ptr == s.data() + s.size() &&
        std::bit_cast<std::uint64_t>(back) == std::bit_cast<std::uint64_t>(v) && significantDigits(s) <= kDigits)
        return s;
    char buf[64];
    const auto w = std::to_chars(buf, buf + sizeof buf, v, std::chars_format::general, kDigits);
    return w.ec == std::errc() ? std::string(buf, w.ptr) : std::string("0");
}

// Whether a JSON number's spelling names an integer (sp16plugins 7.2: `1.0` and `1e0` name id 1, `1.5` none),
// decided on the decimal digits: a double could round a fraction to a whole number.
bool integralSpelling(std::string_view token) noexcept
{
    const auto marker = token.find_first_of("eE");
    const auto coefficient = token.substr(0, marker);
    const auto lastDigit = coefficient.find_last_of("123456789");
    if (lastDigit == std::string_view::npos)
        return true; // zero
    const auto dot = coefficient.find('.');
    const auto point = dot == std::string_view::npos ? coefficient.size() : dot;
    if (marker == std::string_view::npos)
        return lastDigit < point;
    auto exponent = token.substr(marker + 1);
    const bool negative = exponent.front() == '-';
    if (negative || exponent.front() == '+')
        exponent.remove_prefix(1);
    std::size_t places = 0;
    if (std::from_chars(exponent.data(), exponent.data() + exponent.size(), places).ec != std::errc())
        return ! negative; // a huge exponent: a huge integer, or a fraction
    if (negative)
        return lastDigit < point && places + lastDigit < point;
    return lastDigit < point || places >= lastDigit - point;
}

struct Reader
{
    std::string_view s;
    std::size_t at = 0;
    void space() noexcept
    {
        while (at < s.size() && (s[at] == ' ' || s[at] == '\t' || s[at] == '\n' || s[at] == '\r'))
            ++at;
    }
    bool take(char c) noexcept
    {
        space();
        if (at >= s.size() || s[at] != c)
            return false;
        ++at;
        return true;
    }
    bool digit() const noexcept { return at < s.size() && s[at] >= '0' && s[at] <= '9'; }
    void digits() noexcept
    {
        while (digit())
            ++at;
    }
    // One JSON number (RFC 8259 section 6) and its spelling. A magnitude beyond a double's range reads as an
    // infinity (or a zero), which the caller clamps to the parameter's range.
    bool number(double& v, std::string_view& spelling) noexcept
    {
        space();
        const std::size_t from = at;
        if (at < s.size() && s[at] == '-')
            ++at;
        if (! digit())
            return false;
        if (s[at] == '0')
            ++at;
        else
            digits();
        if (at < s.size() && s[at] == '.')
        {
            ++at;
            if (! digit())
                return false;
            digits();
        }
        if (at < s.size() && (s[at] == 'e' || s[at] == 'E'))
        {
            ++at;
            if (at < s.size() && (s[at] == '+' || s[at] == '-'))
                ++at;
            if (! digit())
                return false;
            digits();
        }
        spelling = s.substr(from, at - from);
        const auto r = std::from_chars(spelling.data(), spelling.data() + spelling.size(), v);
        if (r.ec == std::errc::result_out_of_range)
        {
            // Too large or too small for a double: which one is the magnitude's order (digits before the point
            // plus the exponent) of the first non-zero digit.
            const bool negative = spelling.front() == '-';
            const auto marker = spelling.find_first_of("eE");
            const auto coefficient =
                spelling.substr(negative ? 1 : 0, marker == std::string_view::npos ? std::string_view::npos
                                                                                   : marker - (negative ? 1 : 0));
            const auto first = coefficient.find_first_of("123456789");
            const auto dot = coefficient.find('.');
            const auto point = dot == std::string_view::npos ? coefficient.size() : dot;
            const bool huge = marker != std::string_view::npos ? spelling[marker + 1] != '-'
                                                               : first != std::string_view::npos && first < point;
            v = huge ? std::numeric_limits<double>::infinity() : 0.0;
            v = negative ? -v : v;
            return true;
        }
        return r.ec == std::errc() && r.ptr == spelling.data() + spelling.size();
    }
};
} // namespace

std::string encodeParamsState(std::span<const ParamValue> values)
{
    std::string out(kParamsStatePrefix);
    out += '[';
    bool first = true;
    for (const auto& p : values)
    {
        if (! std::isfinite(p.value))
            continue;
        if (! first)
            out += ", ";
        first = false;
        out += '[';
        out += std::to_string(p.id);
        out += ", ";
        out += jsonNumber(p.value);
        out += ']';
    }
    out += ']';
    return out;
}

bool isParamsState(std::span<const std::byte> bytes) noexcept
{
    return bytes.size() >= kParamsStatePrefix.size() &&
           std::memcmp(bytes.data(), kParamsStatePrefix.data(), kParamsStatePrefix.size()) == 0;
}

bool decodeParamsState(std::string_view text, std::vector<ParamValue>& out)
{
    out.clear();
    if (text.substr(0, kParamsStatePrefix.size()) != kParamsStatePrefix)
        return false;
    Reader r = {text.substr(kParamsStatePrefix.size())};
    const auto fail = [&out]
    {
        out.clear();
        return false;
    };
    if (! r.take('['))
        return fail();
    if (! r.take(']'))
        for (;;)
        {
            double id = 0.0, value = 0.0;
            std::string_view idSpelling, valueSpelling;
            if (! r.take('[') || ! r.number(id, idSpelling) || ! r.take(',') || ! r.number(value, valueSpelling) ||
                ! r.take(']'))
                return fail();
            // Ids that are fractional or outside CLAP's valid range are skipped, not refused.
            if (integralSpelling(idSpelling) && id >= 0.0 && id < static_cast<double>(CLAP_INVALID_ID))
                out.push_back({static_cast<clap_id>(id), value});
            if (r.take(']'))
                break;
            if (! r.take(','))
                return fail();
        }
    r.space();
    return r.at == r.s.size() ? true : fail();
}
} // namespace plugin::clap
