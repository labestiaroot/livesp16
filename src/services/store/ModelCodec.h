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
#include "model/SliceTable.h"
#include "params/Params.h"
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
template <typename T> struct IsStdArray : std::false_type
{
};
template <typename T, std::size_t N> struct IsStdArray<std::array<T, N>> : std::true_type
{
};
template <typename T> struct IsVector : std::false_type
{
};
template <typename T, typename A> struct IsVector<std::vector<T, A>> : std::true_type
{
};
template <typename T> struct IsOptional : std::false_type
{
};
template <typename T> struct IsOptional<std::optional<T>> : std::true_type
{
};

template <typename T>
inline constexpr bool kScalar = std::is_arithmetic_v<T> || std::is_enum_v<T> || std::is_same_v<T, std::string>;

// A default value of T that lives as long as the program (big structs: one heap copy each).
template <typename T> const T& defaultOf()
{
    static const auto* value = new T{}; // never freed: reachable until exit
    return *value;
}

template <typename T> cbor::Value encodeValue(const T& v, const T& def);

template <model::Reflected S> cbor::Value encodeStruct(const S& s, const S& def)
{
    cbor::Value out(cbor::Map{});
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

template <typename T> cbor::Value encodeValue(const T& v, const T& def)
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
            cbor::Value out(cbor::Array{});
            for (std::size_t i = 0; i < v.size(); ++i)
                out.array().push_back(encodeValue(v[i], def[i]));
            return out;
        }
        else
        {
            cbor::Value out(cbor::Map{});
            for (std::size_t i = 0; i < v.size(); ++i)
                if (! (v[i] == def[i]))
                    out.map().emplace_back(static_cast<long long>(i), encodeValue(v[i], def[i]));
            return out;
        }
    }
    else if constexpr (IsVector<T>::value)
    {
        using E = typename T::value_type;
        cbor::Value out(cbor::Array{});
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

template <typename T> void decodeValue(const cbor::Value& in, T& out, Path& path, DecodeReport& report);

template <model::Reflected S> void decodeStruct(const cbor::Value& in, S& out, Path& path, DecodeReport& report)
{
    if (! in.isMap())
    {
        report.warn(path.text, "not a map (kept the defaults)");
        return;
    }
    bool hasLegacyChannels = false;
    bool hasRackTrackChannels = false;
    for (const auto& [key, value] : in.asMap())
    {
        if (! key.isInt())
        {
            report.warn(path.text, "a text key (ignored)");
            continue;
        }
        bool known = false;
        if constexpr (std::is_same_v<S, model::MidiPortSettings>)
        {
            if (key.asInt() == 5)
                hasLegacyChannels = true;
            else if (key.asInt() == 8)
                hasRackTrackChannels = true;
        }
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
    if constexpr (std::is_same_v<S, model::MidiPortSettings>)
    {
        if (hasLegacyChannels && ! hasRackTrackChannels)
        {
            for (std::size_t t = 0; t < base::kTracks; ++t)
                out.rackTrackChannels[0][t] =
                    static_cast<std::uint8_t>(std::clamp(out.channels[t], 0, base::kMidiChannels));
        }
        else if (hasRackTrackChannels && ! hasLegacyChannels)
        {
            model::normalizeMidiPortSettings(out);
        }
        else if (hasLegacyChannels && hasRackTrackChannels)
        {
            for (std::size_t t = 0; t < base::kTracks; ++t)
            {
                out.channels[t] = std::clamp(out.channels[t], 0, base::kMidiChannels);
                out.rackTrackChannels[0][t] = std::clamp<std::uint8_t>(out.rackTrackChannels[0][t], 0,
                                                                       static_cast<std::uint8_t>(base::kMidiChannels));
            }
            const bool legacyIsDefault = out.channels == model::kDefaultChannels;
            const bool rack0IsDefault = out.rackTrackChannels[0] == model::kDefaultRackTrackChannels[0];
            if (! legacyIsDefault && rack0IsDefault)
            {
                for (std::size_t t = 0; t < base::kTracks; ++t)
                    out.rackTrackChannels[0][t] = static_cast<std::uint8_t>(out.channels[t]);
            }
            model::normalizeMidiPortSettings(out);
        }
    }
}

template <typename T> constexpr bool isValidEnumValue(std::int64_t v) noexcept
{
    if constexpr (std::is_same_v<T, model::LockSlot>)
        return v >= 0 && v < static_cast<std::int64_t>(model::LockSlot::Count_);
    else if constexpr (std::is_same_v<T, model::QuantizeUnit>)
        return v >= 0 && v <= static_cast<std::int64_t>(model::QuantizeUnit::Pattern);
    else if constexpr (std::is_same_v<T, model::PatternScope>)
        return v >= 0 && v <= static_cast<std::int64_t>(model::PatternScope::Track);
    else if constexpr (std::is_same_v<T, model::TrackType>)
        return v >= 0 && v <= static_cast<std::int64_t>(model::TrackType::Plugin);
    else if constexpr (std::is_same_v<T, model::EffectType>)
        return v >= 0 && v <= static_cast<std::int64_t>(model::EffectType::MultiReverb);
    else if constexpr (std::is_same_v<T, model::OutputAssign>)
        return v >= 0 && v <= static_cast<std::int64_t>(model::OutputAssign::Mono8);
    else if constexpr (std::is_same_v<T, model::Trig>)
        return v >= 0 && v <= static_cast<std::int64_t>(model::Trig::Param);
    else if constexpr (std::is_same_v<T, model::LockChange>)
        return v >= 0 && v <= static_cast<std::int64_t>(model::LockChange::Ring);
    else if constexpr (std::is_same_v<T, model::LfoShape>)
        return v >= 0 && v <= static_cast<std::int64_t>(model::LfoShape::Pulse12);
    else if constexpr (std::is_same_v<T, model::LfoTriggerMode>)
        return v >= 0 && v <= static_cast<std::int64_t>(model::LfoTriggerMode::OneShot);
    else if constexpr (std::is_same_v<T, model::LfoTriggerOn>)
        return v >= 0 && v <= static_cast<std::int64_t>(model::LfoTriggerOn::Both);
    else if constexpr (std::is_same_v<T, model::lfo::SyncTable>)
        return v >= 0 && v <= static_cast<std::int64_t>(model::lfo::SyncTable::Musical);
    else if constexpr (std::is_same_v<T, model::PresetOrigin>)
        return v >= 0 && v <= static_cast<std::int64_t>(model::PresetOrigin::Init);
    else if constexpr (std::is_same_v<T, model::TrackRate>)
        return v >= 0 && v <= static_cast<std::int64_t>(model::TrackRate::Div4);
    else if constexpr (std::is_same_v<T, model::PhaseReset>)
        return v >= 0 && v <= static_cast<std::int64_t>(model::PhaseReset::Bars16);
    else if constexpr (std::is_same_v<T, model::StepCondition>)
        return v >= 0 && v < static_cast<std::int64_t>(model::kStepConditionCount);
    else
        return true;
}

template <typename T> void decodeValue(const cbor::Value& in, T& out, Path& path, DecodeReport& report)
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
            if constexpr (std::is_same_v<E, model::EffectSlot>)
            {
                if (in.isArray())
                {
                    const auto& a = in.asArray();
                    if (a.size() > out.size())
                        report.warn(path.text, "legacy FX chain truncated from " + std::to_string(a.size()) + " to " +
                                                   std::to_string(out.size()) + " slots");
                    for (std::size_t i = 0; i < a.size() && i < out.size(); ++i)
                    {
                        const auto scope = path.index(i);
                        decodeValue(a[i], out[i], path, report);
                    }
                    return;
                }
            }
            if (! in.isMap())
            {
                report.warn(path.text, "not a map of elements");
                return;
            }
            for (const auto& [key, value] : in.asMap())
            {
                if (! key.isInt() || key.asInt() < 0)
                {
                    report.warn(path.text, "element index out of range (ignored)");
                    continue;
                }
                if (static_cast<std::uint64_t>(key.asInt()) >= out.size())
                {
                    if constexpr (std::is_same_v<E, model::EffectSlot>)
                        report.warn(path.text, "legacy FX slot index " + std::to_string(key.asInt()) +
                                                   " exceeds chain cap " + std::to_string(out.size()) + " (truncated)");
                    else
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
template <model::Reflected S> cbor::Value toCbor(const S& s)
{
    return codec::encodeStruct(s, codec::defaultOf<S>());
}

template <model::Reflected S> void fromCbor(const cbor::Value& in, S& out, DecodeReport& report, std::string root = {})
{
    codec::Path path{std::move(root)};
    codec::decodeStruct(in, out, path, report);
}

inline void sanitizeEffectSlot(model::EffectSlot& slot, const std::string& slotPath, DecodeReport& report)
{
    if (static_cast<std::uint8_t>(slot.type) > static_cast<std::uint8_t>(model::EffectType::MultiReverb))
    {
        report.warn(slotPath + ".type", "invalid EffectType (reset to Off)");
        slot.type = model::EffectType::Off;
    }
    for (std::size_t k = 0; k < slot.params.size(); ++k)
    {
        const double v = slot.params[k];
        if (! std::isfinite(v) || v < 0.0 || v > 1.0)
        {
            report.warn(slotPath + ".params[" + std::to_string(k) + "]", "out of range (clamped)");
            slot.params[k] = std::isfinite(v) ? std::clamp(v, 0.0, 1.0) : 0.0;
        }
    }
    if (static_cast<std::uint8_t>(slot.preset.origin) > static_cast<std::uint8_t>(model::PresetOrigin::Init))
    {
        report.warn(slotPath + ".preset.origin", "invalid PresetOrigin (reset to None)");
        slot.preset.origin = model::PresetOrigin::None;
    }
    if (static_cast<std::uint8_t>(slot.plugin.mark.origin) > static_cast<std::uint8_t>(model::PresetOrigin::Init))
    {
        report.warn(slotPath + ".plugin.mark.origin", "invalid PresetOrigin (reset to None)");
        slot.plugin.mark.origin = model::PresetOrigin::None;
    }
    for (std::size_t m = 0; m < slot.memory.size(); ++m)
    {
        auto& mem = slot.memory[m];
        if (static_cast<std::uint8_t>(mem.type) > static_cast<std::uint8_t>(model::EffectType::MultiReverb))
        {
            report.warn(slotPath + ".memory[" + std::to_string(m) + "].type", "invalid EffectType (reset to Off)");
            mem.type = model::EffectType::Off;
        }
        for (std::size_t k = 0; k < mem.params.size(); ++k)
        {
            const double v = mem.params[k];
            if (! std::isfinite(v) || v < 0.0 || v > 1.0)
            {
                report.warn(slotPath + ".memory[" + std::to_string(m) + "].params[" + std::to_string(k) + "]",
                            "out of range (clamped)");
                mem.params[k] = std::isfinite(v) ? std::clamp(v, 0.0, 1.0) : 0.0;
            }
        }
        if (static_cast<std::uint8_t>(mem.preset.origin) > static_cast<std::uint8_t>(model::PresetOrigin::Init))
        {
            report.warn(slotPath + ".memory[" + std::to_string(m) + "].preset.origin",
                        "invalid PresetOrigin (reset to None)");
            mem.preset.origin = model::PresetOrigin::None;
        }
    }
    auto& sc = slot.sidechain;
    const auto clampedSc = sc.clamped();
    if (! (sc == clampedSc))
    {
        sc = clampedSc;
        report.warn(slotPath + ".sidechain", "clamped");
    }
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
    if (s.masterVolume < 0 || s.masterVolume > 127)
    {
        report.warn("settings.masterVolume", "out of range (clamped)");
        s.masterVolume = std::clamp(s.masterVolume, 0, 127);
    }
    if (s.headphoneVolume < 0 || s.headphoneVolume > 127)
    {
        report.warn("settings.headphoneVolume", "out of range (clamped)");
        s.headphoneVolume = std::clamp(s.headphoneVolume, 0, 127);
    }
    if (s.sendTrackVolume < 0 || s.sendTrackVolume > 127)
    {
        report.warn("settings.sendTrackVolume", "out of range (clamped)");
        s.sendTrackVolume = std::clamp(s.sendTrackVolume, 0, 127);
    }
    if (s.monitorVolume < 0 || s.monitorVolume > 127)
    {
        report.warn("settings.monitorVolume", "out of range (clamped)");
        s.monitorVolume = std::clamp(s.monitorVolume, 0, 127);
    }
    if (s.sendBReturnVolume < 0 || s.sendBReturnVolume > 127)
    {
        report.warn("settings.sendBReturnVolume", "out of range (clamped)");
        s.sendBReturnVolume = std::clamp(s.sendBReturnVolume, 0, 127);
    }
    const auto isValidSendOutput = [](model::OutputAssign oa) noexcept -> bool
    {
        return oa == model::OutputAssign::Master || oa == model::OutputAssign::Out34 ||
               oa == model::OutputAssign::Out56 || oa == model::OutputAssign::Out78;
    };
    if (! isValidSendOutput(s.sendAOutput))
    {
        report.warn("settings.sendAOutput", "invalid Send A OutputAssign (reset to Master)");
        s.sendAOutput = model::OutputAssign::Master;
    }
    if (! isValidSendOutput(s.sendBOutput))
    {
        report.warn("settings.sendBOutput", "invalid Send B OutputAssign (reset to Master)");
        s.sendBOutput = model::OutputAssign::Master;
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
    // Single-owner AFS two-layer consistency for active routes: clear unused lower-layer indices when owner is Master
    // or Rack (preserving raw clamping / round-trip for disabled or Off routes).
    if (s.afs.enabled && s.afs.routeMode != model::AfsRouteMode::Off)
    {
        if (s.afs.targetKind == model::AfsTargetKind::Master)
        {
            if (s.afs.targetRack != 0)
            {
                report.warn("settings.afs.targetRack", "cleared to 0 for Master AFS owner");
                s.afs.targetRack = 0;
            }
            if (s.afs.sendTrack != -1)
            {
                report.warn("settings.afs.sendTrack", "cleared to -1 for Master AFS owner");
                s.afs.sendTrack = -1;
            }
        }
        else if (s.afs.targetKind == model::AfsTargetKind::Rack)
        {
            if (s.afs.sendTrack != -1)
            {
                report.warn("settings.afs.sendTrack", "cleared to -1 for Rack AFS owner");
                s.afs.sendTrack = -1;
            }
        }
    }
    const bool nonMasterAfsOwner = s.afs.targetKind == model::AfsTargetKind::Rack ||
                                   (s.afs.targetKind == model::AfsTargetKind::Track && s.afs.sendTrack >= 0);
    if (nonMasterAfsOwner)
    {
        if (s.afs.routeMode == model::AfsRouteMode::Pre && s.afs.sendMode != 0)
        {
            report.warn("settings.afs.sendMode", "normalized to PreFx to match Pre routeMode");
            s.afs.sendMode = 0;
        }
        else if (s.afs.routeMode == model::AfsRouteMode::Post && s.afs.sendMode != 1)
        {
            report.warn("settings.afs.sendMode", "normalized to PostFx to match Post routeMode");
            s.afs.sendMode = 1;
        }
    }

    auto sanitizeMidiPort = [&](model::MidiPortSettings& port, const std::string& portPath)
    {
        if (port.mapMode > 1u)
        {
            report.warn(portPath + ".mapMode", "out of range (reset to ByTrack)");
            port.mapMode = 0u;
        }
        for (std::size_t r = 0; r < base::kRacks; ++r)
        {
            if (port.rackChannels[r] > static_cast<std::uint8_t>(base::kMidiChannels))
            {
                report.warn(portPath + ".rackChannels[" + std::to_string(r) + "]", "out of range (clamped)");
                port.rackChannels[r] = static_cast<std::uint8_t>(base::kMidiChannels);
            }
            for (std::size_t t = 0; t < base::kTracks; ++t)
            {
                if (port.rackTrackChannels[r][t] > static_cast<std::uint8_t>(base::kMidiChannels))
                {
                    report.warn(portPath + ".rackTrackChannels[" + std::to_string(r) + "][" + std::to_string(t) + "]",
                                "out of range (clamped)");
                    port.rackTrackChannels[r][t] = static_cast<std::uint8_t>(base::kMidiChannels);
                }
            }
        }
        for (std::size_t t = 0; t < base::kTracks; ++t)
        {
            if (port.channels[t] < 0 || port.channels[t] > base::kMidiChannels)
            {
                report.warn(portPath + ".channels[" + std::to_string(t) + "]", "out of range (clamped)");
                port.channels[t] = std::clamp(port.channels[t], 0, base::kMidiChannels);
            }
        }
        const bool legacyIsDefault = port.channels == model::kDefaultChannels;
        const bool rack0IsDefault = port.rackTrackChannels[0] == model::kDefaultRackTrackChannels[0];
        if (! legacyIsDefault && rack0IsDefault)
        {
            for (std::size_t t = 0; t < base::kTracks; ++t)
                port.rackTrackChannels[0][t] = static_cast<std::uint8_t>(port.channels[t]);
        }
        model::normalizeMidiPortSettings(port);
    };
    sanitizeMidiPort(project.midi.input, "midi.input");
    sanitizeMidiPort(project.midi.output, "midi.output");

    for (int u = 0; u < model::Project::sendChainCount(); ++u)
        sanitizeEffectSlot(project.sendChainSlot(u), "sendChain[" + std::to_string(u) + "]", report);
    for (int u = 0; u < model::Project::sendBChainCount(); ++u)
        sanitizeEffectSlot(project.sendBChainSlot(u), "sendBChain[" + std::to_string(u) + "]", report);
    for (int u = 0; u < model::Project::masterChainCount(); ++u)
        sanitizeEffectSlot(project.masterChainSlot(u), "masterChain[" + std::to_string(u) + "]", report);
    if (project.xyFx.targetRack < -1 || project.xyFx.targetRack >= base::kRacks)
    {
        report.warn("xyFx.targetRack", "out of range (clamped)");
        project.xyFx.targetRack =
            static_cast<std::int8_t>(std::clamp<int>(project.xyFx.targetRack, -1, base::kRacks - 1));
    }
    for (int set = 0; set < model::kRibbonUserSets; ++set)
        for (int place = 0; place < model::kRibbonItems; ++place)
        {
            auto& item = project.ribbon.user[static_cast<std::size_t>(set)][static_cast<std::size_t>(place)];
            if (item.kind == 2 && item.scope >= static_cast<std::uint16_t>(base::kTotalFxChainSlots))
            {
                report.warn("ribbon.user[" + std::to_string(set) + "][" + std::to_string(place) + "].scope",
                            "legacy FX slot " + std::to_string(item.scope) + " exceeds chain cap (cleared)");
                item = {};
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
        if (static_cast<std::uint8_t>(bus.output) > static_cast<std::uint8_t>(model::OutputAssign::Mono8))
        {
            report.warn(rackPath + ".bus.output", "invalid OutputAssign (reset to Master)");
            bus.output = model::OutputAssign::Master;
        }
        if (bus.launchMode != model::LaunchMode::Layered && bus.launchMode != model::LaunchMode::Exclusive)
        {
            report.warn(rackPath + ".bus.launchMode", "invalid launchMode (reset to Layered)");
            bus.launchMode = model::LaunchMode::Layered;
        }
        for (int u = 0; u < model::RackBus::chainSlotCount(); ++u)
            sanitizeEffectSlot(bus.chainSlot(u), rackPath + ".bus.deviceChain[" + std::to_string(u) + "]", report);

        for (int t = 0; t < base::kTracks; ++t)
        {
            auto& track = scene.tracks[static_cast<std::size_t>(t)];
            const std::string trackPath = rackPath + ".tracks[" + std::to_string(t) + "]";
            if (track.colour < 0 || track.colour >= model::kPaletteColours)
            {
                report.warn(trackPath + ".colour", "out of range (clamped)");
                track.colour = std::clamp(track.colour, 0, model::kPaletteColours - 1);
            }
            if (static_cast<std::uint8_t>(track.type) > static_cast<std::uint8_t>(model::TrackType::Plugin))
            {
                report.warn(trackPath + ".type", "invalid TrackType (reset to Sample)");
                track.type = model::TrackType::Sample;
            }
            if (static_cast<std::uint8_t>(track.triggerMode) > static_cast<std::uint8_t>(model::TriggerMode::Toggle))
            {
                report.warn(trackPath + ".triggerMode", "invalid TriggerMode (reset to OneShot)");
                track.triggerMode = model::TriggerMode::OneShot;
            }
            if (static_cast<std::uint8_t>(track.muteMode) > static_cast<std::uint8_t>(model::MuteMode::Steps))
            {
                report.warn(trackPath + ".muteMode", "invalid MuteMode (reset to Sound)");
                track.muteMode = model::MuteMode::Sound;
            }
            if (static_cast<std::uint8_t>(track.output) > static_cast<std::uint8_t>(model::OutputAssign::Mono8))
            {
                report.warn(trackPath + ".output", "invalid OutputAssign (reset to Master)");
                track.output = model::OutputAssign::Master;
            }
            if (static_cast<std::uint8_t>(track.playback.stretch) >
                static_cast<std::uint8_t>(model::StretchMode::MasterTempo))
            {
                report.warn(trackPath + ".playback.stretch", "invalid StretchMode (reset to Off)");
                track.playback.stretch = model::StretchMode::Off;
            }
            if (static_cast<std::uint8_t>(track.ampEnv.attackCurve) >
                static_cast<std::uint8_t>(model::EnvelopeCurve::Curve))
            {
                report.warn(trackPath + ".ampEnv.attackCurve", "invalid EnvelopeCurve (reset to Linear)");
                track.ampEnv.attackCurve = model::EnvelopeCurve::Linear;
            }
            if (static_cast<std::uint8_t>(track.ampEnv.releaseCurve) >
                static_cast<std::uint8_t>(model::EnvelopeCurve::Curve))
            {
                report.warn(trackPath + ".ampEnv.releaseCurve", "invalid EnvelopeCurve (reset to Linear)");
                track.ampEnv.releaseCurve = model::EnvelopeCurve::Linear;
            }
            if (! std::isfinite(track.ampEnv.decay) || track.ampEnv.decay < 0.0 || track.ampEnv.decay > 1.0)
            {
                report.warn(trackPath + ".ampEnv.decay", "out of range (clamped)");
                track.ampEnv.decay = std::isfinite(track.ampEnv.decay) ? std::clamp(track.ampEnv.decay, 0.0, 1.0) : 0.0;
            }
            if (! std::isfinite(track.ampEnv.sustain) || track.ampEnv.sustain < 0.0 || track.ampEnv.sustain > 1.0)
            {
                report.warn(trackPath + ".ampEnv.sustain", "out of range (clamped)");
                track.ampEnv.sustain =
                    std::isfinite(track.ampEnv.sustain) ? std::clamp(track.ampEnv.sustain, 0.0, 1.0) : 1.0;
            }
            if (static_cast<std::uint8_t>(track.lfo.shape) > static_cast<std::uint8_t>(model::LfoShape::Pulse12))
            {
                report.warn(trackPath + ".lfo.shape", "invalid LfoShape (reset to Sine)");
                track.lfo.shape = model::LfoShape::Sine;
            }
            if (static_cast<std::uint8_t>(track.lfo.triggerMode) >
                static_cast<std::uint8_t>(model::LfoTriggerMode::OneShot))
            {
                report.warn(trackPath + ".lfo.triggerMode", "invalid LfoTriggerMode (reset to Retrigger)");
                track.lfo.triggerMode = model::LfoTriggerMode::Retrigger;
            }
            if (static_cast<std::uint8_t>(track.lfo.triggerOn) >
                static_cast<std::uint8_t>(model::LfoTriggerOn::Both))
            {
                report.warn(trackPath + ".lfo.triggerOn", "invalid LfoTriggerOn (reset to Pad)");
                track.lfo.triggerOn = model::LfoTriggerOn::Pad;
            }
            if (static_cast<std::uint8_t>(track.lfo.syncTable) >
                static_cast<std::uint8_t>(model::lfo::SyncTable::Musical))
            {
                report.warn(trackPath + ".lfo.syncTable", "invalid SyncTable (reset to Steps)");
                track.lfo.syncTable = model::lfo::SyncTable::Steps;
            }
            if (! std::isfinite(track.lfo.speed) || track.lfo.speed < 0.0 ||
                track.lfo.speed > static_cast<double>(model::lfo::kKnobMax))
            {
                report.warn(trackPath + ".lfo.speed", "out of range (clamped)");
                track.lfo.speed = std::isfinite(track.lfo.speed)
                                      ? std::clamp(track.lfo.speed, 0.0, static_cast<double>(model::lfo::kKnobMax))
                                      : 21.0;
            }
            if (track.lfo.phaseOffset < 0 || track.lfo.phaseOffset > 127)
            {
                report.warn(trackPath + ".lfo.phaseOffset", "out of range (clamped)");
                track.lfo.phaseOffset = std::clamp(track.lfo.phaseOffset, 0, 127);
            }
            if (track.lfo.randomSeedCount < 0 || track.lfo.randomSeedCount > 127)
            {
                report.warn(trackPath + ".lfo.randomSeedCount", "out of range (clamped)");
                track.lfo.randomSeedCount = std::clamp(track.lfo.randomSeedCount, 0, 127);
            }
            for (int k = 0; k < model::kLfoTargets; ++k)
            {
                auto& lt = track.lfo.targets[static_cast<std::size_t>(k)];
                const std::string ltPath = trackPath + ".lfo.targets[" + std::to_string(k) + "]";
                if (lt.depth < -100 || lt.depth > 100)
                {
                    report.warn(ltPath + ".depth", "out of range (clamped)");
                    lt.depth = static_cast<std::int8_t>(std::clamp<int>(lt.depth, -100, 100));
                }
                if (lt.fxUnit >= static_cast<std::uint8_t>(base::kTrackChainMax))
                {
                    report.warn(ltPath + ".fxUnit", "out of range (clamped)");
                    lt.fxUnit = static_cast<std::uint8_t>(base::kTrackChainMax - 1);
                }
            }
            model::normalizeLfo(track.lfo);
            // Sanitize legacy scalar `lfo.depth` (0..127) AFTER `normalizeLfo()` so negative legacy depths
            // (e.g. -150 -> targets[0].depth = -100) are promoted into bipolar `targets[0].depth` before
            // clamping the legacy mirror to [0, 127].
            if (track.lfo.depth < 0 || track.lfo.depth > 127)
            {
                report.warn(trackPath + ".lfo.depth", "out of range (clamped)");
                track.lfo.depth = std::clamp(track.lfo.depth, 0, 127);
            }
            {
                auto& slices = track.slices;
                constexpr int kMaxSlices = model::slice::kTableSlices;
                if (slices.gridCount < 1 || slices.gridCount > kMaxSlices)
                {
                    report.warn(trackPath + ".slices.gridCount", "out of range (clamped)");
                    slices.gridCount = std::clamp(slices.gridCount, 1, kMaxSlices);
                }
                if (slices.windowOffset < 0 || slices.windowOffset > slices.gridCount - 1)
                {
                    report.warn(trackPath + ".slices.windowOffset", "out of range (clamped)");
                    slices.windowOffset = std::clamp(slices.windowOffset, 0, slices.gridCount - 1);
                }
                if (slices.colours.size() > static_cast<std::size_t>(kMaxSlices))
                {
                    report.warn(trackPath + ".slices.colours", "truncated to " + std::to_string(kMaxSlices));
                    slices.colours.resize(static_cast<std::size_t>(kMaxSlices));
                }
                bool colourClamped = false;
                for (auto& col : slices.colours)
                {
                    if (col < -1 || col > model::kPaletteColours - 1)
                    {
                        col = std::clamp<std::int64_t>(col, -1, model::kPaletteColours - 1);
                        colourClamped = true;
                    }
                }
                if (colourClamped)
                    report.warn(trackPath + ".slices.colours", "out of range (clamped)");
                if ((slices.grids.size() & 1u) != 0)
                {
                    report.warn(trackPath + ".slices.grids", "odd length (dropped trailing element)");
                    slices.grids.pop_back();
                }
            }
            if (static_cast<std::uint8_t>(track.plugin.mark.origin) >
                static_cast<std::uint8_t>(model::PresetOrigin::Init))
            {
                report.warn(trackPath + ".plugin.mark.origin", "invalid PresetOrigin (reset to None)");
                track.plugin.mark.origin = model::PresetOrigin::None;
            }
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
            if (track.send.amount < 0 || track.send.amount > 127)
            {
                report.warn(trackPath + ".send.amount", "out of range (clamped)");
                track.send.amount = std::clamp(track.send.amount, 0, 127);
            }
            if (track.send.amountB < 0 || track.send.amountB > 127)
            {
                report.warn(trackPath + ".send.amountB", "out of range (clamped)");
                track.send.amountB = std::clamp(track.send.amountB, 0, 127);
            }
            if (track.seq.stepProb < 0 || track.seq.stepProb > 100)
            {
                report.warn(trackPath + ".seq.stepProb", "out of range (clamped)");
                track.seq.stepProb = std::clamp(track.seq.stepProb, 0, 100);
            }
            for (int u = 0; u < model::Track::chainSlotCount(); ++u)
                sanitizeEffectSlot(track.chainSlot(u), trackPath + ".chainSlot[" + std::to_string(u) + "]", report);
        }

        for (int p = 0; p < base::kPatterns; ++p)
        {
            auto& pattern = scene.patterns[static_cast<std::size_t>(p)];
            const std::string patPath = rackPath + ".patterns[" + std::to_string(p) + "]";
            if (pattern.length < 1 || pattern.length > base::kStepsPerPattern)
            {
                report.warn(patPath + ".length", "out of range (clamped)");
                pattern.length = std::clamp(pattern.length, 1, base::kStepsPerPattern);
            }
            for (int t = 0; t < base::kTracks; ++t)
            {
                auto& trackCells = pattern.cells[static_cast<std::size_t>(t)];
                for (int st = 0; st < base::kStepsPerPattern; ++st)
                {
                    auto& cell = trackCells[static_cast<std::size_t>(st)];
                    if (static_cast<std::uint8_t>(cell.trig) > static_cast<std::uint8_t>(model::Trig::Param))
                    {
                        report.warn(patPath + ".cells[" + std::to_string(t) + "][" + std::to_string(st) + "].trig",
                                    "invalid Trig (reset to Off)");
                        cell.trig = model::Trig::Off;
                    }
                }
            }
            if (! pattern.locks.empty())
            {
                bool locksModified = false;
                std::vector<model::StepLock> valid;
                valid.reserve(pattern.locks.size());
                for (auto lock : pattern.locks)
                {
                    if (lock.step >= base::kStepsPerPattern || lock.track >= base::kTracks ||
                        static_cast<int>(lock.slot) >= model::kLockSlotCount)
                    {
                        locksModified = true;
                        continue;
                    }
                    if (const auto* spec = params::forLock(lock.slot))
                    {
                        if (! std::isfinite(lock.value))
                        {
                            lock.value = spec->defaultValue;
                            locksModified = true;
                        }
                        else if (lock.value < spec->minValue || lock.value > spec->maxValue)
                        {
                            lock.value = std::clamp(lock.value, spec->minValue, spec->maxValue);
                            locksModified = true;
                        }
                    }
                    else if (! std::isfinite(lock.value))
                    {
                        lock.value = 0.0;
                        locksModified = true;
                    }
                    if (static_cast<std::uint8_t>(lock.change) > static_cast<std::uint8_t>(model::LockChange::Ring))
                    {
                        lock.change = model::LockChange::Revert;
                        locksModified = true;
                    }
                    valid.push_back(lock);
                }
                if (! std::is_sorted(valid.begin(), valid.end(), model::StepLock::before))
                {
                    std::stable_sort(valid.begin(), valid.end(), model::StepLock::before);
                    locksModified = true;
                }
                std::vector<model::StepLock> dedup;
                dedup.reserve(valid.size());
                for (const auto& lock : valid)
                {
                    if (! dedup.empty() && ! model::StepLock::before(dedup.back(), lock) &&
                        ! model::StepLock::before(lock, dedup.back()))
                    {
                        dedup.back() = lock; // keep last entry, matching Pattern::setLock overwrite semantics
                        locksModified = true;
                    }
                    else
                        dedup.push_back(lock);
                }
                if (locksModified)
                {
                    pattern.locks = std::move(dedup);
                    report.warn(patPath + ".locks", "repaired invalid, unsorted, or duplicate step locks");
                }
            }
            if (static_cast<std::uint8_t>(pattern.trackLoops.reset) >
                static_cast<std::uint8_t>(model::PhaseReset::Bars16))
            {
                report.warn(patPath + ".trackLoops.reset", "invalid PhaseReset (reset to Free)");
                pattern.trackLoops.reset = model::PhaseReset::Free;
            }
            for (int t = 0; t < base::kTracks; ++t)
            {
                const auto ti = static_cast<std::size_t>(t);
                if (pattern.trackLoops.start[ti] >= static_cast<std::uint8_t>(base::kStepsPerPattern))
                {
                    report.warn(patPath + ".trackLoops.start[" + std::to_string(t) + "]", "out of range (clamped)");
                    pattern.trackLoops.start[ti] = static_cast<std::uint8_t>(base::kStepsPerPattern - 1);
                }
                if (pattern.trackLoops.length[ti] > static_cast<std::uint8_t>(base::kStepsPerPattern))
                {
                    report.warn(patPath + ".trackLoops.length[" + std::to_string(t) + "]", "out of range (clamped)");
                    pattern.trackLoops.length[ti] = static_cast<std::uint8_t>(base::kStepsPerPattern);
                }
                if (static_cast<std::uint8_t>(pattern.trackLoops.rate[ti]) >
                    static_cast<std::uint8_t>(model::TrackRate::Div4))
                {
                    report.warn(patPath + ".trackLoops.rate[" + std::to_string(t) + "]",
                                "invalid TrackRate (reset to Div16)");
                    pattern.trackLoops.rate[ti] = model::TrackRate::Div16;
                }
                if (pattern.stepExtras.trackProb[ti] > 100u)
                {
                    report.warn(patPath + ".stepExtras.trackProb[" + std::to_string(t) + "]", "out of range (clamped)");
                    pattern.stepExtras.trackProb[ti] = 100u;
                }
                if (static_cast<int>(pattern.stepExtras.trackCond[ti]) >= model::kStepConditionCount)
                {
                    report.warn(patPath + ".stepExtras.trackCond[" + std::to_string(t) + "]",
                                "invalid StepCondition (reset to Always)");
                    pattern.stepExtras.trackCond[ti] = model::StepCondition::Always;
                }
            }
            if (! pattern.stepExtras.overrides.empty())
            {
                bool overridesModified = false;
                std::vector<model::StepModifier> valid;
                valid.reserve(pattern.stepExtras.overrides.size());
                for (auto ov : pattern.stepExtras.overrides)
                {
                    if (ov.step >= base::kStepsPerPattern || ov.track >= base::kTracks)
                    {
                        overridesModified = true;
                        continue;
                    }
                    if (ov.prob > 100u)
                    {
                        ov.prob = 100u;
                        overridesModified = true;
                    }
                    if (static_cast<int>(ov.cond) >= model::kStepConditionCount)
                    {
                        ov.cond = model::StepCondition::Always;
                        overridesModified = true;
                    }
                    valid.push_back(ov);
                }
                if (! std::is_sorted(valid.begin(), valid.end(), model::StepModifier::before))
                {
                    std::stable_sort(valid.begin(), valid.end(), model::StepModifier::before);
                    overridesModified = true;
                }
                std::vector<model::StepModifier> dedup;
                dedup.reserve(valid.size());
                for (const auto& ov : valid)
                {
                    if (! dedup.empty() && ! model::StepModifier::before(dedup.back(), ov) &&
                        ! model::StepModifier::before(ov, dedup.back()))
                    {
                        dedup.back() = ov;
                        overridesModified = true;
                    }
                    else
                        dedup.push_back(ov);
                }
                const auto beforePrune = dedup.size();
                std::erase_if(dedup,
                              [&](const model::StepModifier& ov) noexcept
                              {
                                  const auto t = static_cast<std::size_t>(ov.track);
                                  return ov.prob == pattern.stepExtras.trackProb[t] &&
                                         ov.cond == pattern.stepExtras.trackCond[t];
                              });
                if (dedup.size() != beforePrune)
                    overridesModified = true;
                if (overridesModified)
                {
                    pattern.stepExtras.overrides = std::move(dedup);
                    report.warn(patPath + ".stepExtras.overrides",
                                "repaired invalid, unsorted, duplicate, or redundant step modifiers");
                }
            }
        }
    }
}

inline bool validateFxMap(const std::array<std::array<std::int8_t, base::kTracks>, base::kRacks>& fxMap,
                          DecodeReport& report)
{
    static_assert(base::kMaxActiveTrackChains > 0 && base::kMaxActiveTrackChains <= 128,
                  "fxMap int8_t cell holds indices 0..127 (-1 = unassigned)");
    constexpr int kMaskWords = (base::kMaxActiveTrackChains + 63) / 64;
    std::array<std::uint64_t, kMaskWords> mask{};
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
            const auto word = static_cast<std::size_t>(idx >> 6);
            const std::uint64_t bit = std::uint64_t{1} << static_cast<unsigned>(idx & 63);
            if ((mask[word] & bit) != 0)
            {
                report.warn("fxMap[" + std::to_string(r) + "][" + std::to_string(t) + "]",
                            "duplicate chain index: " + std::to_string(idx));
                valid = false;
                continue;
            }
            mask[word] |= bit;
        }
    }
    return valid;
}
} // namespace services::store
