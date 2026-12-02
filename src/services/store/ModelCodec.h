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
                out.unknown.fields.emplace_back(key.asInt(), cbor::encode(value));
        }
    }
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
        out.clear();
        out.reserve(in.asArray().size());
        for (std::size_t i = 0; i < in.asArray().size(); ++i)
        {
            out.emplace_back();
            const auto scope = path.index(i);
            decodeValue(in.asArray()[i], out.back(), path, report);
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
} // namespace services::store
