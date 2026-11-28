#include "services/plugin/MidnamParser.h"

#include <algorithm>
#include <cctype>
#include <charconv>

namespace services::plugin
{
namespace
{
bool hasNul(std::string_view s) noexcept
{
    return s.find('\0') != std::string_view::npos;
}

std::string toLowerAscii(std::string_view s)
{
    std::string out(s);
    for (char& c : out)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

bool containsCaseInsensitive(std::string_view haystack, std::string_view needle)
{
    const std::string h = toLowerAscii(haystack);
    const std::string n = toLowerAscii(needle);
    return h.find(n) != std::string::npos;
}

void skipWs(std::string_view s, std::size_t& pos) noexcept
{
    while (pos < s.size() && std::isspace(static_cast<unsigned char>(s[pos])))
        ++pos;
}

bool decodeEntities(std::string_view raw, std::string& out)
{
    out.clear();
    out.reserve(raw.size());
    for (std::size_t i = 0; i < raw.size(); ++i)
    {
        if (raw[i] != '&')
        {
            out.push_back(raw[i]);
            continue;
        }
        const std::size_t semi = raw.find(';', i + 1);
        if (semi == std::string_view::npos || semi - i > 16)
            return false; // malformed or oversized entity
        const std::string_view ent = raw.substr(i + 1, semi - (i + 1));
        if (ent == "amp")
            out.push_back('&');
        else if (ent == "lt")
            out.push_back('<');
        else if (ent == "gt")
            out.push_back('>');
        else if (ent == "quot")
            out.push_back('"');
        else if (ent == "apos")
            out.push_back('\'');
        else if (ent.size() >= 2 && ent[0] == '#')
        {
            unsigned int cp = 0;
            const bool hex = (ent[1] == 'x' || ent[1] == 'X');
            const std::string_view digits = ent.substr(hex ? 2u : 1u);
            if (digits.empty())
                return false;
            const auto r = std::from_chars(digits.data(), digits.data() + digits.size(), cp, hex ? 16 : 10);
            const bool validXmlCtrl = (cp == 0x09u || cp == 0x0Au || cp == 0x0Du);
            if (r.ec != std::errc{} || r.ptr != digits.data() + digits.size() || cp == 0 || cp > 0x7Fu ||
                (cp < 0x20u && ! validXmlCtrl))
                return false; // reject NUL, illegal XML 1.0 control chars, and non-ASCII/oversized numeric entities
            out.push_back(static_cast<char>(cp));
        }
        else
            return false; // reject all custom/external XML entities (XXE / Billion Laughs)
        i = semi;
    }
    return true;
}

bool parseStrictNoteNumber(std::string_view s, int& out) noexcept
{
    if (s.empty())
        return false;
    int val = -1;
    const auto r = std::from_chars(s.data(), s.data() + s.size(), val, 10);
    if (r.ec != std::errc{} || r.ptr != s.data() + s.size())
        return false;
    if (val < 0 || val > 127)
        return false;
    out = val;
    return true;
}

bool parseAttributes(std::string_view attrText, std::vector<std::pair<std::string, std::string>>& attrs)
{
    attrs.clear();
    std::size_t pos = 0;
    while (pos < attrText.size())
    {
        skipWs(attrText, pos);
        if (pos >= attrText.size())
            break;
        const std::size_t nameStart = pos;
        while (pos < attrText.size() && ! std::isspace(static_cast<unsigned char>(attrText[pos])) &&
               attrText[pos] != '=')
            ++pos;
        if (pos == nameStart)
            return false;
        const std::string key(attrText.substr(nameStart, pos - nameStart));
        skipWs(attrText, pos);
        if (pos >= attrText.size() || attrText[pos] != '=')
            return false;
        ++pos;
        skipWs(attrText, pos);
        if (pos >= attrText.size() || (attrText[pos] != '"' && attrText[pos] != '\''))
            return false;
        const char quote = attrText[pos++];
        const std::size_t valStart = pos;
        const std::size_t valEnd = attrText.find(quote, valStart);
        if (valEnd == std::string_view::npos)
            return false;
        const std::string_view rawVal = attrText.substr(valStart, valEnd - valStart);
        if (rawVal.find('<') != std::string_view::npos)
            return false;
        std::string decoded;
        if (! decodeEntities(rawVal, decoded))
            return false;
        if (attrs.size() >= 64)
            return false;
        attrs.emplace_back(key, std::move(decoded));
        pos = valEnd + 1;
    }
    return true;
}
} // namespace

std::array<std::string, 16> MidnamDocument::padBankLabels(int baseNote) const
{
    std::array<std::string, 16> out{};
    for (int i = 0; i < 16; ++i)
    {
        const int note = baseNote + i;
        if (note >= 0 && note <= 127)
            out[static_cast<std::size_t>(i)] = noteLabels[static_cast<std::size_t>(note)];
    }
    return out;
}

core::Result<MidnamDocument> MidnamParser::parseFile(const juce::File& file)
{
    if (! file.existsAsFile())
        return core::Result<MidnamDocument>::failure("MIDNAM file does not exist",
                                                     file.getFullPathName().toStdString());
    const juce::int64 sz = file.getSize();
    if (sz < 0 || static_cast<std::size_t>(sz) > kMaxBytes)
        return core::Result<MidnamDocument>::failure("MIDNAM file exceeds 1 MiB safety limit",
                                                     file.getFullPathName().toStdString());
    juce::MemoryBlock mb;
    if (! file.loadFileAsData(mb) || mb.getSize() > kMaxBytes)
        return core::Result<MidnamDocument>::failure("Failed to read MIDNAM file",
                                                     file.getFullPathName().toStdString());
    std::string text(static_cast<const char*>(mb.getData()), mb.getSize());
    return parseXml(text);
}

core::Result<MidnamDocument> MidnamParser::parseXml(std::string_view xmlText)
{
    if (xmlText.empty() || xmlText.size() > kMaxBytes)
        return core::Result<MidnamDocument>::failure("MIDNAM payload empty or exceeds 1 MiB limit");
    if (hasNul(xmlText))
        return core::Result<MidnamDocument>::failure("MIDNAM payload contains NUL byte");

    // Pre-scan security barrier: zero <!ENTITY>, <!ELEMENT>, <!ATTLIST>, <!NOTATION>, or internal DTD subsets.
    if (containsCaseInsensitive(xmlText, "<!entity") || containsCaseInsensitive(xmlText, "<!element") ||
        containsCaseInsensitive(xmlText, "<!attlist") || containsCaseInsensitive(xmlText, "<!notation"))
        return core::Result<MidnamDocument>::failure("Rejected XML entity/DTD declaration (XXE guard)");

    MidnamDocument doc;
    std::vector<std::string> stack;
    std::vector<std::pair<std::string, std::string>> attrs;
    bool seenRoot = false;
    std::size_t pos = 0;

    while (pos < xmlText.size())
    {
        const std::size_t lt = xmlText.find('<', pos);
        if (lt == std::string_view::npos)
            break;

        if (lt > pos && ! stack.empty())
        {
            const std::string_view textChunk = xmlText.substr(pos, lt - pos);
            std::string decoded;
            if (! decodeEntities(textChunk, decoded))
                return core::Result<MidnamDocument>::failure("Rejected invalid XML entity in element text");
            const std::string& top = stack.back();
            if (top == "Manufacturer")
                doc.manufacturer += decoded;
            else if (top == "Model")
                doc.model += decoded;
        }

        if (xmlText.substr(lt, 4) == "<!--")
        {
            const std::size_t end = xmlText.find("-->", lt + 4);
            if (end == std::string_view::npos)
                return core::Result<MidnamDocument>::failure("Unterminated XML comment");
            pos = end + 3;
            continue;
        }
        if (xmlText.substr(lt, 9) == "<![CDATA[")
        {
            const std::size_t end = xmlText.find("]]>", lt + 9);
            if (end == std::string_view::npos)
                return core::Result<MidnamDocument>::failure("Unterminated CDATA section");
            pos = end + 3;
            continue;
        }
        if (xmlText.substr(lt, 2) == "<?")
        {
            const std::size_t end = xmlText.find("?>", lt + 2);
            if (end == std::string_view::npos)
                return core::Result<MidnamDocument>::failure("Unterminated XML processing instruction");
            pos = end + 2;
            continue;
        }
        if (xmlText.substr(lt, 2) == "<!")
        {
            // Only benign external DOCTYPE declarations without internal subset '[' are allowed.
            const std::size_t gt = xmlText.find('>', lt + 2);
            if (gt == std::string_view::npos)
                return core::Result<MidnamDocument>::failure("Unterminated XML DOCTYPE declaration");
            const std::string_view decl = xmlText.substr(lt, gt - lt + 1);
            if (! containsCaseInsensitive(decl, "<!doctype") || decl.find('[') != std::string_view::npos ||
                decl.substr(2).find('<') != std::string_view::npos)
                return core::Result<MidnamDocument>::failure("Rejected DTD internal subset or unsafe declaration");
            pos = gt + 1;
            continue;
        }

        const std::size_t gt = xmlText.find('>', lt + 1);
        if (gt == std::string_view::npos)
            return core::Result<MidnamDocument>::failure("Unterminated XML tag");

        std::string_view inside = xmlText.substr(lt + 1, gt - (lt + 1));
        if (inside.empty() || inside.find('<') != std::string_view::npos)
            return core::Result<MidnamDocument>::failure("Malformed XML tag");

        if (inside.front() == '/')
        {
            std::string_view closeName = inside.substr(1);
            while (! closeName.empty() && std::isspace(static_cast<unsigned char>(closeName.back())))
                closeName.remove_suffix(1);
            if (stack.empty() || stack.back() != closeName)
                return core::Result<MidnamDocument>::failure("Mismatched XML closing tag", std::string(closeName));
            stack.pop_back();
            pos = gt + 1;
            continue;
        }

        bool selfClosing = false;
        if (inside.back() == '/')
        {
            selfClosing = true;
            inside.remove_suffix(1);
        }

        std::size_t nameEnd = 0;
        while (nameEnd < inside.size() && ! std::isspace(static_cast<unsigned char>(inside[nameEnd])))
            ++nameEnd;
        const std::string tagName(inside.substr(0, nameEnd));
        if (tagName.empty())
            return core::Result<MidnamDocument>::failure("Missing XML tag name");

        if (! seenRoot)
        {
            if (tagName != "MIDINameDocument")
                return core::Result<MidnamDocument>::failure("Expected MIDINameDocument root element", tagName);
            seenRoot = true;
        }
        else if (stack.empty())
            return core::Result<MidnamDocument>::failure("Unexpected extra root XML element", tagName);

        const std::string_view attrText = inside.substr(nameEnd);
        if (! parseAttributes(attrText, attrs))
            return core::Result<MidnamDocument>::failure("Malformed XML attributes", tagName);

        if (tagName == "Note")
        {
            std::string noteName;
            int noteNumber = -1;
            bool hasNumber = false;
            bool hasName = false;
            for (const auto& [k, v] : attrs)
            {
                if (k == "Number")
                {
                    if (! parseStrictNoteNumber(v, noteNumber))
                        return core::Result<MidnamDocument>::failure("Invalid MIDI note number in MIDNAM", v);
                    hasNumber = true;
                }
                else if (k == "Name")
                {
                    noteName = v;
                    hasName = true;
                }
            }
            if (hasNumber && hasName)
            {
                doc.noteLabels[static_cast<std::size_t>(noteNumber)] = noteName;
                doc.notes[noteNumber] = std::move(noteName);
            }
        }

        if (! selfClosing)
        {
            if (stack.size() >= static_cast<std::size_t>(kMaxDepth))
                return core::Result<MidnamDocument>::failure("MIDNAM XML exceeds maximum nesting depth");
            stack.push_back(tagName);
        }
        pos = gt + 1;
    }

    if (! seenRoot || ! stack.empty())
        return core::Result<MidnamDocument>::failure("Incomplete or unclosed MIDINameDocument XML");

    return doc;
}
} // namespace services::plugin
