// The model ↔ CBOR mapping of the native format (plan §11.1), generated from model/fields.def:
//   struct            map {tag: value}; a member equal to its default is left out (sparse), unknown tags written back
//   bool/int/enum     integer (bool as CBOR bool)           double/float   float
//   std::string       text                                  optional       absent = none
//   array of scalars  array (all elements)                  array of structs/arrays   map {index: value}, sparse
//   vector            array
// "Default" is the member's default in its struct (MidiTrack::cc1[0] defaults to CC 7, not 0), so a new project is
// a few bytes and a file never stores what a newer build would default differently by accident.
//
// Decoding starts from a default-constructed value and overwrites what the file has. A value of the wrong type or out
// of range keeps the default and adds a warning with its path ("scenes[2].tracks[5].volume"); unknown tags are kept in
// the struct's `unknown`. Nothing here throws or fails: a damaged chunk loses what is damaged, not the project.
#pragma once

#include "model/Reflect.h"
#include "services/store/Cbor.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <type_traits>
#include <vector>

namespace services::store
{
struct DecodeReport
{
    std::vector<std::string> warnings; // "<path>: <what>" (bounded: the first 200)
    int unknownFields = 0;             // tags this build does not know (kept, written back)
    void warn(const std::string& path, const std::string& what)
    {
        if (warnings.size() < 200)
            warnings.push_back(path + ": " + what);
    }
};

namespace codec
{
template <typename T>
struct IsStdArray : std::false_type
{
};
template <typename T, std::size_t N>
struct IsStdArray<std::array<T, N>> : std::true_type
{
};
template <typename T>
struct IsVector : std::false_type
{
};
template <typename T, typename A>
struct IsVector<std::vector<T, A>> : std::true_type
{
};
template <typename T>
struct IsOptional : std::false_type
{
};
template <typename T>
struct IsOptional<std::optional<T>> : std::true_type
{
};

template <typename T>
inline constexpr bool kScalar = std::is_arithmetic_v<T> || std::is_enum_v<T> || std::is_same_v<T, std::string>;

// A default value of T that lives as long as the program (big structs: one heap copy each).
template <typename T>
const T& defaultOf()
{
    static const auto* value = new T {}; // never freed: reachable until exit
    return *value;
}

template <typename T>
cbor::Value encodeValue(const T& v, const T& def);

template <model::Reflected S>
cbor::Value encodeStruct(const S& s, const S& def)
{
    cbor::Value out(cbor::Map {});
    model::forEachField<S>(
        [&](const auto& field)
        {
            const auto& value = s.*(field.member);
            const auto& d = def.*(field.member);
            if (! (value == d))
                out.map().emplace_back(field.tag, encodeValue(value, d));
        });
    if constexpr (model::HasUnknown<S>)
        for (const auto& [tag, bytes] : s.unknown.fields)
            if (auto v = cbor::decode(bytes); v.ok())
                out.map().emplace_back(tag, std::move(v.value()));
    return out;
}

template <typename T>
cbor::Value encodeValue(const T& v, const T& def)
{
    if constexpr (std::is_same_v<T, bool>)
        return cbor::Value(v);
    else if constexpr (std::is_enum_v<T>)
        return cbor::Value(static_cast<long long>(v));
    else if constexpr (std::is_integral_v<T>)
        return cbor::Value(static_cast<long long>(v));
    else if constexpr (std::is_floating_point_v<T>)
        return cbor::Value(static_cast<double>(v));
    else if constexpr (std::is_same_v<T, std::string>)
        return cbor::Value(v);
    else if constexpr (IsOptional<T>::value)
    {
        if (! v)
            return cbor::Value(nullptr);
        return encodeValue(*v, def ? *def : defaultOf<typename T::value_type>());
    }
    else if constexpr (IsStdArray<T>::value)
    {
        using E = typename T::value_type;
        if constexpr (kScalar<E>)
        {
            cbor::Value out(cbor::Array {});
            for (std::size_t i = 0; i < v.size(); ++i)
                out.array().push_back(encodeValue(v[i], def[i]));
            return out;
        }
        else
        {
            cbor::Value out(cbor::Map {});
            for (std::size_t i = 0; i < v.size(); ++i)
                if (! (v[i] == def[i]))
                    out.map().emplace_back(static_cast<long long>(i), encodeValue(v[i], def[i]));
            return out;
        }
    }
    else if constexpr (IsVector<T>::value)
    {
        using E = typename T::value_type;
        cbor::Value out(cbor::Array {});
        for (const auto& e : v)
            out.array().push_back(encodeValue(e, defaultOf<E>()));
        return out;
    }
    else
    {
        static_assert(model::Reflected<T>, "a model member type the codec does not know");
        return encodeStruct(v, def);
    }
}

struct Path
{
    std::string text;
    struct Scope
    {
        Path& p;
        std::size_t size;
        ~Scope() { p.text.resize(size); }
    };
    Scope member(std::string_view name)
    {
        const auto size = text.size();
        if (! text.empty())
            text += '.';
        text += name;
        return {*this, size};
    }
    Scope index(std::size_t i)
    {
        const auto size = text.size();
        text += '[' + std::to_string(i) + ']';
        return {*this, size};
    }
};

template <typename T>
void decodeValue(const cbor::Value& in, T& out, Path& path, DecodeReport& report);

template <model::Reflected S>
void decodeStruct(const cbor::Value& in, S& out, Path& path, DecodeReport& report)
{
    if (! in.isMap())
    {
        report.warn(path.text, "not a map (kept the defaults)");
        return;
    }
    for (const auto& [key, value] : in.asMap())
    {
        if (! key.isInt())
        {
            report.warn(path.text, "a text key (ignored)");
            continue;
        }
        bool known = false;
        model::forEachField<S>(
            [&](const auto& field)
            {
                if (known || field.tag != key.asInt())
                    return;
                known = true;
                const auto scope = path.member(field.name);
                decodeValue(value, out.*(field.member), path, report);
            });
        if (! known)
        {
            ++report.unknownFields;
            if constexpr (model::HasUnknown<S>)
            {
                constexpr std::size_t kMaxUnknownFields = 256;
                if (out.unknown.fields.size() < kMaxUnknownFields)
                    out.unknown.fields.emplace_back(key.asInt(), cbor::encode(value));
                else
                    report.warn(path.text, "unknown fields limit reached (256); extra tags ignored");
            }
        }
    }
}

template <typename T>
constexpr bool isValidEnumValue(std::int64_t v) noexcept
{
    if constexpr (std::is_same_v<T, model::LockSlot>)
        return v >= 0 && v < static_cast<std::int64_t>(model::LockSlot::Count_);
    else if constexpr (std::is_same_v<T, model::QuantizeUnit>)
        return v >= 0 && v <= static_cast<std::int64_t>(model::QuantizeUnit::Pattern);
    else if constexpr (std::is_same_v<T, model::PatternScope>)
        return v >= 0 && v <= static_cast<std::int64_t>(model::PatternScope::Track);
    else
        return true;
}

template <typename T>
void decodeValue(const cbor::Value& in, T& out, Path& path, DecodeReport& report)
{
    if constexpr (std::is_same_v<T, bool>)
    {
        if (in.isBool())
            out = in.asBool();
        else if (in.isInt())
            out = in.asInt() != 0;
        else
            report.warn(path.text, "not a boolean");
    }
    else if constexpr (std::is_enum_v<T> || std::is_integral_v<T>)
    {
        using U = std::conditional_t<std::is_enum_v<T>, std::underlying_type<T>, std::type_identity<T>>;
        using I = typename U::type;
        if (! in.isInt())
        {
            report.warn(path.text, "not an integer");
            return;
        }
        const auto v = in.asInt();
        if constexpr (std::is_unsigned_v<I>)
        {
            if (v < 0 || (sizeof(I) < sizeof(std::int64_t) &&
                          static_cast<std::uint64_t>(v) > static_cast<std::uint64_t>(std::numeric_limits<I>::max())))
            {
                report.warn(path.text, "out of range: " + std::to_string(v));
                return;
            }
        }
        else if (v < static_cast<std::int64_t>(std::numeric_limits<I>::min()) ||
                 v > static_cast<std::int64_t>(std::numeric_limits<I>::max()))
        {
            report.warn(path.text, "out of range: " + std::to_string(v));
            return;
        }
        if constexpr (std::is_enum_v<T>)
        {
            if (! isValidEnumValue<T>(v))
            {
                report.warn(path.text, "invalid enum value: " + std::to_string(v));
                return;
            }
        }
        out = static_cast<T>(v);
    }
    else if constexpr (std::is_floating_point_v<T>)
    {
        if (in.isNumber() && std::isfinite(in.asDouble()))
            out = static_cast<T>(in.asDouble());
        else
            report.warn(path.text, "not a finite number");
    }
    else if constexpr (std::is_same_v<T, std::string>)
    {
        if (in.isText())
            out = in.asText();
        else
            report.warn(path.text, "not text");
    }
    else if constexpr (IsOptional<T>::value)
    {
        if (in.isNull())
            out.reset();
        else
        {
            if (! out)
                out.emplace();
            decodeValue(in, *out, path, report);
        }
    }
    else if constexpr (IsStdArray<T>::value)
    {
        using E = typename T::value_type;
        if constexpr (kScalar<E>)
        {
            if (! in.isArray())
            {
                report.warn(path.text, "not an array");
                return;
            }
            const auto& a = in.asArray();
            if (a.size() != out.size())
                report.warn(path.text, std::to_string(a.size()) + " elements, " + std::to_string(out.size()) +
                                           " expected (the common part is kept)");
            for (std::size_t i = 0; i < a.size() && i < out.size(); ++i)
            {
                const auto scope = path.index(i);
                decodeValue(a[i], out[i], path, report);
            }
        }
        else
        {
            if (! in.isMap())
            {
                report.warn(path.text, "not a map of elements");
                return;
            }
            for (const auto& [key, value] : in.asMap())
            {
                if (! key.isInt() || key.asInt() < 0 || static_cast<std::uint64_t>(key.asInt()) >= out.size())
                {
                    report.warn(path.text, "element index out of range (ignored)");
                    continue;
                }
                const auto i = static_cast<std::size_t>(key.asInt());
                const auto scope = path.index(i);
                decodeValue(value, out[i], path, report);
            }
        }
    }
    else if constexpr (IsVector<T>::value)
    {
        if (! in.isArray())
        {
            report.warn(path.text, "not an array");
            return;
        }
        const auto& a = in.asArray();
        constexpr std::size_t kMaxVectorElements = 65536;
        const std::size_t count = std::min(a.size(), kMaxVectorElements);
        if (a.size() > kMaxVectorElements)
            report.warn(path.text, "array truncated to " + std::to_string(kMaxVectorElements) + " elements");
        out.clear();
        out.reserve(count);
        for (std::size_t i = 0; i < count; ++i)
        {
            out.emplace_back();
            const auto scope = path.index(i);
            decodeValue(a[i], out.back(), path, report);
        }
    }
    else
        decodeStruct(in, out, path, report);
}
} // namespace codec

// Entry points (one struct at a time; the bundle splits a Project into chunks).
template <model::Reflected S>
cbor::Value toCbor(const S& s)
{
    return codec::encodeStruct(s, codec::defaultOf<S>());
}

template <model::Reflected S>
void fromCbor(const cbor::Value& in, S& out, DecodeReport& report, std::string root = {})
{
    codec::Path path {std::move(root)};
    codec::decodeStruct(in, out, path, report);
}

inline void sanitizeProject(model::Project& project, DecodeReport& report)
{
    auto& s = project.settings;
    if (! std::isfinite(s.tempo) || s.tempo < 20.0 || s.tempo > 999.0)
    {
        report.warn("settings.tempo", "invalid tempo (reset to 120.0)");
        s.tempo = 120.0;
    }
    if (s.swing < 0 || s.swing > 75)
    {
        report.warn("settings.swing", "out of range (clamped to 0..75)");
        s.swing = std::clamp(s.swing, 0, 75);
    }
    if (s.sendBReturnVolume < 0 || s.sendBReturnVolume > 127)
    {
        report.warn("settings.sendBReturnVolume", "out of range (clamped)");
        s.sendBReturnVolume = std::clamp(s.sendBReturnVolume, 0, 127);
    }
    if (s.currentScene < 0 || s.currentScene >= base::kScenes)
    {
        report.warn("settings.currentScene", "out of range (clamped)");
        s.currentScene = std::clamp(s.currentScene, 0, base::kScenes - 1);
    }
    if (s.currentPattern < 0 || s.currentPattern >= base::kPatterns)
    {
        report.warn("settings.currentPattern", "out of range (clamped)");
        s.currentPattern = std::clamp(s.currentPattern, 0, base::kPatterns - 1);
    }
    if (s.afs.targetRack < 0 || s.afs.targetRack >= base::kRacks)
    {
        report.warn("settings.afs.targetRack", "out of range (clamped)");
        s.afs.targetRack = std::clamp(s.afs.targetRack, 0, base::kRacks - 1);
    }
    if (s.afs.sendTrack < -1 || s.afs.sendTrack >= base::kTracks)
    {
        report.warn("settings.afs.sendTrack", "out of range (clamped)");
        s.afs.sendTrack = std::clamp(s.afs.sendTrack, -1, base::kTracks - 1);
    }
    if (s.afs.sendMode < 0 || s.afs.sendMode > 1)
    {
        report.warn("settings.afs.sendMode", "out of range (clamped)");
        s.afs.sendMode = std::clamp(s.afs.sendMode, 0, 1);
    }
    if (static_cast<std::uint8_t>(s.afs.targetKind) > static_cast<std::uint8_t>(model::AfsTargetKind::Track))
    {
        report.warn("settings.afs.targetKind", "invalid targetKind (reset to Master)");
        s.afs.targetKind = model::AfsTargetKind::Master;
    }
    if (static_cast<std::uint8_t>(s.afs.routeMode) > static_cast<std::uint8_t>(model::AfsRouteMode::Master))
    {
        report.warn("settings.afs.routeMode", "invalid routeMode (reset to Off)");
        s.afs.routeMode = model::AfsRouteMode::Off;
    }

    for (int u = 0; u < model::Project::sendChainCount(); ++u)
    {
        auto& sc = project.sendChainSlot(u).sidechain;
        const auto clampedSc = sc.clamped();
        if (! (sc == clampedSc))
        {
            sc = clampedSc;
            report.warn("sendChain[" + std::to_string(u) + "].sidechain", "clamped");
        }
    }
    for (int u = 0; u < model::Project::sendBChainCount(); ++u)
    {
        auto& sc = project.sendBChainSlot(u).sidechain;
        const auto clampedSc = sc.clamped();
        if (! (sc == clampedSc))
        {
            sc = clampedSc;
            report.warn("sendBChain[" + std::to_string(u) + "].sidechain", "clamped");
        }
    }
    for (int u = 0; u < model::Project::masterChainCount(); ++u)
    {
        auto& sc = project.masterChainSlot(u).sidechain;
        const auto clampedSc = sc.clamped();
        if (! (sc == clampedSc))
        {
            sc = clampedSc;
            report.warn("masterChain[" + std::to_string(u) + "].sidechain", "clamped");
        }
    }

    for (int r = 0; r < base::kRacks; ++r)
    {
        auto& scene = project.scenes[static_cast<std::size_t>(r)];
        const std::string rackPath = "scenes[" + std::to_string(r) + "]";
        auto& bus = scene.bus;
        if (bus.colour < -1 || bus.colour >= model::kPaletteColours)
        {
            report.warn(rackPath + ".bus.colour", "out of range (clamped)");
            bus.colour = std::clamp(bus.colour, -1, model::kPaletteColours - 1);
        }
        if (bus.volume < 0 || bus.volume > 127)
        {
            report.warn(rackPath + ".bus.volume", "out of range (clamped)");
            bus.volume = std::clamp(bus.volume, 0, 127);
        }
        if (bus.pan < -64 || bus.pan > 64)
        {
            report.warn(rackPath + ".bus.pan", "out of range (clamped)");
            bus.pan = std::clamp(bus.pan, -64, 64);
        }
        if (bus.sendA < 0 || bus.sendA > 127)
        {
            report.warn(rackPath + ".bus.sendA", "out of range (clamped)");
            bus.sendA = std::clamp(bus.sendA, 0, 127);
        }
        if (bus.sendB < 0 || bus.sendB > 127)
        {
            report.warn(rackPath + ".bus.sendB", "out of range (clamped)");
            bus.sendB = std::clamp(bus.sendB, 0, 127);
        }
        if (bus.launchMode != model::LaunchMode::Layered && bus.launchMode != model::LaunchMode::Exclusive)
        {
            report.warn(rackPath + ".bus.launchMode", "invalid launchMode (reset to Layered)");
            bus.launchMode = model::LaunchMode::Layered;
        }
        for (int u = 0; u < model::RackBus::chainSlotCount(); ++u)
        {
            auto& sc = bus.chainSlot(u).sidechain;
            const auto clampedSc = sc.clamped();
            if (! (sc == clampedSc))
            {
                sc = clampedSc;
                report.warn(rackPath + ".bus.deviceChain[" + std::to_string(u) + "].sidechain", "clamped");
            }
        }

        for (int t = 0; t < base::kTracks; ++t)
        {
            auto& track = scene.tracks[static_cast<std::size_t>(t)];
            const std::string trackPath = rackPath + ".tracks[" + std::to_string(t) + "]";
            if (track.chokeGroup < 0 || track.chokeGroup > 8)
            {
                report.warn(trackPath + ".chokeGroup", "out of range (clamped)");
                track.chokeGroup = std::clamp(track.chokeGroup, 0, 8);
            }
            if (track.volume < 0 || track.volume > 127)
            {
                report.warn(trackPath + ".volume", "out of range (clamped)");
                track.volume = std::clamp(track.volume, 0, 127);
            }
            if (track.pan < -64 || track.pan > 64)
            {
                report.warn(trackPath + ".pan", "out of range (clamped)");
                track.pan = std::clamp(track.pan, -64, 64);
            }
            if (track.send.amountB < 0 || track.send.amountB > 127)
            {
                report.warn(trackPath + ".send.amountB", "out of range (clamped)");
                track.send.amountB = std::clamp(track.send.amountB, 0, 127);
            }
            for (int u = 0; u < model::Track::chainSlotCount(); ++u)
            {
                auto& sc = track.chainSlot(u).sidechain;
                const auto clampedSc = sc.clamped();
                if (! (sc == clampedSc))
                {
                    sc = clampedSc;
                    report.warn(trackPath + ".chainSlot[" + std::to_string(u) + "].sidechain", "clamped");
                }
            }
        }
    }
}

inline bool validateFxMap(const std::array<std::array<std::int8_t, base::kTracks>, base::kRacks>& fxMap,
                          DecodeReport& report)
{
    static_assert(base::kMaxActiveTrackChains <= 64, "fxMap occupancy mask requires <= 64 active track chains");
    std::uint64_t mask = 0;
    bool valid = true;
    for (int r = 0; r < base::kRacks; ++r)
    {
        for (int t = 0; t < base::kTracks; ++t)
        {
            const int idx = static_cast<int>(fxMap[static_cast<std::size_t>(r)][static_cast<std::size_t>(t)]);
            if (idx == -1)
                continue;
            if (idx < -1 || idx >= base::kMaxActiveTrackChains)
            {
                report.warn("fxMap[" + std::to_string(r) + "][" + std::to_string(t) + "]",
                            "chain index out of range: " + std::to_string(idx));
                valid = false;
                continue;
            }
            const std::uint64_t bit = std::uint64_t {1} << static_cast<unsigned>(idx);
            if ((mask & bit) != 0)
            {
                report.warn("fxMap[" + std::to_string(r) + "][" + std::to_string(t) + "]",
                            "duplicate chain index: " + std::to_string(idx));
                valid = false;
                continue;
            }
            mask |= bit;
        }
    }
    return valid;
}
} // namespace services::store
