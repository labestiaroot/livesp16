#include "platform/shared/linux/audio/AlsaCards.h"

#include <algorithm>
#include <cstdlib>
#include <cstdio>
#include <iterator>

namespace platform::shared::linux_alsa
{
namespace
{
std::string_view trim(std::string_view s)
{
    while (! s.empty() && (s.front() == ' ' || s.front() == '\t' || s.front() == '\r'))
        s.remove_prefix(1);
    while (! s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r'))
        s.remove_suffix(1);
    return s;
}

std::string_view nextLine(std::string_view& text)
{
    const auto eol = text.find('\n');
    const std::string_view line = text.substr(0, eol);
    text = eol == std::string_view::npos ? std::string_view() : text.substr(eol + 1);
    return line;
}

unsigned toUnsigned(std::string_view s)
{
    s = trim(s);
    unsigned v = 0;
    for (const char c : s)
    {
        if (c < '0' || c > '9')
            break;
        v = v * 10 + static_cast<unsigned>(c - '0');
    }
    return v;
}
} // namespace

std::string readProcText(const std::string& path)
{
    // stdio, not istreambuf_iterator: GCC 13 at -O3 flags a potential null dereference inside <streambuf> for that.
    std::string out;
    if (std::FILE* f = std::fopen(path.c_str(), "re"))
    {
        char chunk[4096];
        for (std::size_t n; (n = std::fread(chunk, 1, sizeof chunk, f)) > 0;)
            out.append(chunk, n);
        std::fclose(f);
    }
    return out;
}

std::string AlsaCard::usbPath() const
{
    const auto at = longName.rfind(" at ");
    if (at == std::string::npos)
        return {};
    auto rest = std::string_view(longName).substr(at + 4);
    return std::string(trim(rest.substr(0, rest.find(','))));
}

std::vector<AlsaCard> parseAlsaCards(std::string_view text)
{
    std::vector<AlsaCard> cards;
    while (! text.empty())
    {
        const std::string_view line = nextLine(text);
        // "<index> [<id>]: <driver> - <name>"; the second line of a card starts with its long name, not a digit.
        const auto open = line.find('['), close = line.find(']');
        if (open == std::string_view::npos || close == std::string_view::npos || close < open)
        {
            if (! cards.empty() && cards.back().longName.empty() && ! trim(line).empty())
                cards.back().longName = std::string(trim(line));
            continue;
        }
        const auto head = trim(line.substr(0, open));
        if (head.empty() || head.find_first_not_of("0123456789") != std::string_view::npos)
            continue;
        const auto colon = line.find(':', close);
        if (colon == std::string_view::npos)
            continue;
        AlsaCard card;
        card.index = std::atoi(std::string(head).c_str());
        card.id = std::string(trim(line.substr(open + 1, close - open - 1)));
        const auto rest = trim(line.substr(colon + 1));
        const auto dash = rest.find(" - ");
        card.driver = std::string(trim(dash == std::string_view::npos ? rest : rest.substr(0, dash)));
        card.name = std::string(dash == std::string_view::npos ? std::string_view() : trim(rest.substr(dash + 3)));
        if (! card.id.empty())
            cards.push_back(std::move(card));
    }
    return cards;
}

bool UsbAltset::has(unsigned rate) const noexcept
{
    if (continuous && rate >= minRate && rate <= maxRate)
        return true;
    return std::find(rates.begin(), rates.end(), rate) != rates.end();
}

UsbStream parseUsbStream(std::string_view text)
{
    UsbStream s;
    std::vector<UsbAltset>* dir = nullptr;
    UsbAltset* cur = nullptr;
    while (! text.empty())
    {
        const auto line = trim(nextLine(text));
        if (line == "Playback:")
            dir = &s.playback, cur = nullptr;
        else if (line == "Capture:")
            dir = &s.capture, cur = nullptr;
        else if (dir == nullptr)
            continue;
        else if (line.starts_with("Altset"))
            cur = &dir->emplace_back();
        else if (cur == nullptr)
            continue;
        else if (line.starts_with("Channels:"))
            cur->channels = toUnsigned(line.substr(9));
        else if (line.starts_with("Format:"))
            cur->format = std::string(trim(line.substr(7)));
        else if (line.starts_with("Rates:"))
        {
            auto rest = trim(line.substr(6));
            if (const auto dash = rest.find(" - "); dash != std::string_view::npos) // "8000 - 96000 (continuous)"
            {
                cur->minRate = toUnsigned(rest.substr(0, dash));
                cur->maxRate = toUnsigned(rest.substr(dash + 3));
                cur->continuous = true;
                continue;
            }
            while (! rest.empty())
            {
                const auto comma = rest.find(',');
                if (const unsigned r = toUnsigned(rest.substr(0, comma)); r > 0)
                    cur->rates.push_back(r);
                rest = comma == std::string_view::npos ? std::string_view() : trim(rest.substr(comma + 1));
            }
        }
    }
    return s;
}

std::vector<hal::RateLayout> rateLayouts(const UsbStream& stream, std::span<const unsigned> candidates)
{
    auto most = [](const std::vector<UsbAltset>& alts, unsigned rate) {
        unsigned n = 0;
        for (const auto& a : alts)
            if (a.has(rate))
                n = std::max(n, a.channels);
        return static_cast<int>(n);
    };
    std::vector<hal::RateLayout> out;
    for (const unsigned rate : candidates)
    {
        hal::RateLayout l;
        l.rate = rate;
        l.inputChannels = most(stream.capture, rate);
        l.outputChannels = most(stream.playback, rate);
        if (l.inputChannels == 0 && l.outputChannels == 0)
            continue;
        for (const auto* alts : {&stream.playback, &stream.capture})
            for (const auto& a : *alts)
                if (a.has(rate))
                {
                    const auto f = a.format == "S16_LE"    ? hal::SampleFormat::S16
                                   : a.format == "S24_3LE" ? hal::SampleFormat::S24_3LE
                                   : a.format == "S24_LE"  ? hal::SampleFormat::S24
                                                           : hal::SampleFormat::S32;
                    if (std::find(l.formats.begin(), l.formats.end(), f) == l.formats.end())
                        l.formats.push_back(f);
                }
        out.push_back(std::move(l));
    }
    return out;
}
} // namespace platform::shared::linux_alsa
