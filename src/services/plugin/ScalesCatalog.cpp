#include "services/plugin/ScalesCatalog.h"

#include <algorithm>
#include <cmath>

namespace services::plugin
{
namespace
{
bool hasNul(std::string_view s) noexcept
{
    return s.find('\0') != std::string_view::npos;
}

bool isForbiddenKey(std::string_view k) noexcept
{
    return k == "__proto__" || k == "constructor" || k == "prototype";
}

bool isSafeMidnamStem(std::string_view s) noexcept
{
    if (s.empty() || hasNul(s))
        return false;
    return s.find("..") == std::string_view::npos && s.find('/') == std::string_view::npos &&
           s.find('\\') == std::string_view::npos;
}

bool strictSemitone(const juce::var& v, std::uint8_t& out) noexcept
{
    if (v.isBool())
        return false;
    double d = -1.0;
    if (v.isInt())
        d = static_cast<double>(static_cast<int>(v));
    else if (v.isInt64())
        d = static_cast<double>(static_cast<juce::int64>(v));
    else if (v.isDouble())
        d = static_cast<double>(v);
    else
        return false;
    if (! std::isfinite(d) || std::floor(d) != d || d < 0.0 || d > 11.0)
        return false;
    out = static_cast<std::uint8_t>(d);
    return true;
}

core::Result<std::string> readBounded(const juce::File& file, std::size_t maxBytes)
{
    if (! file.existsAsFile())
        return core::Result<std::string>::failure("File does not exist", file.getFullPathName().toStdString());
    const juce::int64 sz = file.getSize();
    if (sz < 0 || static_cast<std::size_t>(sz) > maxBytes)
        return core::Result<std::string>::failure("File exceeds 1 MiB limit", file.getFullPathName().toStdString());
    juce::MemoryBlock mb;
    if (! file.loadFileAsData(mb))
        return core::Result<std::string>::failure("Failed to read file", file.getFullPathName().toStdString());
    std::string text(static_cast<const char*>(mb.getData()), mb.getSize());
    if (hasNul(text))
        return core::Result<std::string>::failure("File contains NUL bytes", file.getFullPathName().toStdString());
    return text;
}

std::vector<ScaleEntry> builtinBaseScales()
{
    return {
        {"Chromatic", {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11}},
        {"Natural Major", {0, 2, 4, 5, 7, 9, 11}},
        {"Natural Minor", {0, 2, 3, 5, 7, 8, 10}},
        {"Melodic Minor", {0, 2, 3, 5, 7, 9, 11}},
        {"Harmonic Minor", {0, 2, 3, 5, 7, 8, 11}},
        {"Dorian", {0, 2, 3, 5, 7, 9, 10}},
        {"Phrygian", {0, 1, 3, 5, 7, 8, 10}},
        {"Lydian", {0, 2, 4, 6, 7, 9, 11}},
        {"Mixolydian", {0, 2, 4, 5, 7, 9, 10}},
        {"Locrian", {0, 1, 3, 5, 6, 8, 10}},
        {"Pentatonic Major", {0, 2, 4, 7, 9}},
        {"Pentatonic Minor", {0, 3, 5, 7, 10}},
        {"Blues", {0, 3, 5, 6, 7, 10}},
        {"Whole Tone", {0, 2, 4, 6, 8, 10}},
        {"Diminished", {0, 2, 3, 5, 6, 8, 9, 11}},
    };
}
} // namespace

ScalesCatalog::ScalesCatalog() : scales_(builtinBaseScales()) {}

core::Result<void> ScalesCatalog::loadScalesFile(const juce::File& file)
{
    auto text = readBounded(file, kMaxBytes);
    if (! text)
        return core::Result<void>::failure(text.error().message, text.error().detail);
    return loadScalesJson(text.value());
}

core::Result<void> ScalesCatalog::loadScalesJson(std::string_view jsonText)
{
    if (jsonText.empty() || jsonText.size() > kMaxBytes || hasNul(jsonText))
        return core::Result<void>::failure("Invalid scales JSON size or NUL byte");

    juce::var root;
    const auto res =
        juce::JSON::parse(juce::String::fromUTF8(jsonText.data(), static_cast<int>(jsonText.size())), root);
    if (! res.wasOk())
        return core::Result<void>::failure("Malformed scales JSON", res.getErrorMessage().toStdString());

    const auto* arr = root.getArray();
    if (arr == nullptr || arr->isEmpty())
        return core::Result<void>::failure("scales.json root must be a non-empty array");
    if (static_cast<std::size_t>(arr->size()) > kMaxScales)
        return core::Result<void>::failure("scales.json exceeds maximum entry count");

    std::vector<ScaleEntry> parsed;
    parsed.reserve(static_cast<std::size_t>(arr->size()));
    for (int i = 0; i < arr->size(); ++i)
    {
        const auto* obj = arr->getReference(i).getDynamicObject();
        if (obj == nullptr)
            return core::Result<void>::failure("Scale entry must be an object");
        const auto& props = obj->getProperties();
        if (props.contains("__proto__") || props.contains("constructor") || props.contains("prototype"))
            return core::Result<void>::failure("Rejected forbidden prototype key in scales.json");

        const auto& nameVar = props["name"];
        const auto* intArr = props["scale"].getArray();
        if (! nameVar.isString() || intArr == nullptr || intArr->isEmpty() || intArr->size() > 12)
            return core::Result<void>::failure("Invalid scale entry name or intervals");

        ScaleEntry entry;
        entry.name = nameVar.toString().toStdString();
        if (entry.name.empty() || hasNul(entry.name))
            return core::Result<void>::failure("Invalid scale name");

        entry.intervals.reserve(static_cast<std::size_t>(intArr->size()));
        for (int k = 0; k < intArr->size(); ++k)
        {
            std::uint8_t note = 0;
            if (! strictSemitone(intArr->getReference(k), note))
                return core::Result<void>::failure("Invalid semitone in scale", entry.name);
            entry.intervals.push_back(note);
        }
        parsed.push_back(std::move(entry));
    }

    scales_ = std::move(parsed);
    return {};
}

core::Result<void> ScalesCatalog::loadKeymapsFile(const juce::File& file)
{
    auto text = readBounded(file, kMaxBytes);
    if (! text)
        return core::Result<void>::failure(text.error().message, text.error().detail);
    return loadKeymapsJson(text.value());
}

core::Result<void> ScalesCatalog::loadKeymapsJson(std::string_view jsonText)
{
    if (jsonText.empty() || jsonText.size() > kMaxBytes || hasNul(jsonText))
        return core::Result<void>::failure("Invalid keymaps JSON size or NUL byte");

    juce::var root;
    const auto res =
        juce::JSON::parse(juce::String::fromUTF8(jsonText.data(), static_cast<int>(jsonText.size())), root);
    if (! res.wasOk())
        return core::Result<void>::failure("Malformed keymaps JSON", res.getErrorMessage().toStdString());

    const auto* obj = root.getDynamicObject();
    if (obj == nullptr)
        return core::Result<void>::failure("keymaps.json root must be an object");

    const auto& props = obj->getProperties();
    if (static_cast<std::size_t>(props.size()) > kMaxKeymaps)
        return core::Result<void>::failure("keymaps.json exceeds maximum entry count");

    std::vector<std::pair<std::string, std::string>> parsed;
    parsed.reserve(static_cast<std::size_t>(props.size()));
    for (int i = 0; i < props.size(); ++i)
    {
        const std::string key = props.getName(i).toString().toStdString();
        const auto& valVar = props.getValueAt(i);
        if (key.empty() || hasNul(key) || isForbiddenKey(key) || ! valVar.isString())
            return core::Result<void>::failure("Invalid keymap entry", key);
        const std::string val = valVar.toString().toStdString();
        if (! isSafeMidnamStem(val))
            return core::Result<void>::failure("Unsafe midnam target in keymaps.json", val);
        parsed.emplace_back(key, val);
    }

    keymaps_ = std::move(parsed);
    return {};
}

const ScaleEntry* ScalesCatalog::findScale(std::string_view name) const noexcept
{
    for (const auto& s : scales_)
        if (s.name == name)
            return &s;
    return nullptr;
}

std::string ScalesCatalog::resolveKeymap(std::string_view bankOrPresetName) const
{
    if (bankOrPresetName.empty())
        return {};
    for (const auto& [pattern, midnam] : keymaps_)
    {
        if (bankOrPresetName.find(pattern) != std::string_view::npos)
            return midnam;
    }
    return {};
}
} // namespace services::plugin
