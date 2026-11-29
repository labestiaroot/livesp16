// Compile-time reflection of the model, generated from model/fields.def (plan §4.1): for every struct S,
// Reflect<S>::fields is a tuple of Field<S, T> {member pointer, tag, name, param key}. The codec, the dump tool, the
// importer's setters and the parameter catalogue all walk the same table, so a field is declared once.
//
//   model::forEachField<S>([](const auto& field) { … field.member, field.tag, field.name, field.param … });
//
// Checks per struct (static_assert in Model.cpp): tags are positive and unique; the table lists every member of the
// aggregate except `unknown` (the member count is found by aggregate initialisation).
#pragma once

#include "model/Project.h"

#include <cstddef>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>

namespace model
{
template <typename S>
struct Reflect; // specialised for every struct of fields.def

template <typename S, typename T>
struct Field
{
    using Struct = S;
    using Type = T;
    T S::* member;
    int tag;
    std::string_view name;
    std::string_view param;
};

struct FieldsEnd // closes a generated tuple (lets every row end with a comma)
{
};

template <typename S>
concept Reflected = requires { Reflect<S>::fields; };

template <typename S>
concept HasUnknown = requires(S s) {
    { s.unknown } -> std::same_as<Unknown&>;
};

// Calls f(field) for every field of S, in table order.
template <Reflected S, typename F>
constexpr void forEachField(F&& f)
{
    std::apply(
        [&](const auto&... field)
        {
            (
                [&](const auto& one)
                {
                    if constexpr (! std::is_same_v<std::decay_t<decltype(one)>, FieldsEnd>)
                        f(one);
                }(field),
                ...);
        },
        Reflect<S>::fields);
}

template <Reflected S>
constexpr std::size_t fieldCount()
{
    return std::tuple_size_v<std::decay_t<decltype(Reflect<S>::fields)>> - 1;
}

namespace detail
{
template <typename S>
struct AnyMember
{
    template <typename T>
        requires(! std::is_same_v<std::remove_cvref_t<T>, S>)
    operator T() const; // never defined: unevaluated only
};

template <typename S, std::size_t... I>
constexpr bool initialisableWith(std::index_sequence<I...>)
{
    return requires { S {(static_cast<void>(I), AnyMember<S> {})...}; };
}

// The number of members of aggregate S: the largest N with S{any × N} well-formed.
template <typename S, std::size_t N = 0>
constexpr std::size_t aggregateArity()
{
    if constexpr (N > 64)
        return N;
    else if constexpr (! initialisableWith<S>(std::make_index_sequence<N + 1> {}))
        return N;
    else
        return aggregateArity<S, N + 1>();
}

template <Reflected S>
constexpr bool tagsValid()
{
    int tags[64] {};
    std::size_t n = 0;
    bool ok = true;
    forEachField<S>(
        [&](const auto& field)
        {
            if (field.tag <= 0)
                ok = false;
            for (std::size_t i = 0; i < n; ++i)
                if (tags[i] == field.tag)
                    ok = false;
            if (n < 64)
                tags[n++] = field.tag;
        });
    return ok;
}
} // namespace detail

template <Reflected S>
constexpr bool reflectionComplete()
{
    return detail::aggregateArity<S>() == fieldCount<S>() + (HasUnknown<S> ? 1 : 0);
}

template <Reflected S>
constexpr std::string_view structName()
{
    return Reflect<S>::name;
}

#define APP_MODEL_STRUCT(S)                                                                                            \
    template <>                                                                                                        \
    struct Reflect<S>                                                                                                  \
    {                                                                                                                  \
        static constexpr std::string_view name = #S;                                                                   \
        static constexpr auto fields = std::make_tuple(
#define APP_FIELD(S, m, tag, param) Field<S, decltype(S::m)> {&S::m, tag, #m, param},
#define APP_MODEL_END(S)                                                                                               \
    FieldsEnd {});                                                                                                     \
    }                                                                                                                  \
    ;
#include "model/fields.def"
#undef APP_MODEL_STRUCT
#undef APP_FIELD
#undef APP_MODEL_END
} // namespace model
