// The memory a model value keeps alive, found through the model's reflection (fields.def): sizeof plus every heap
// block of its strings, vectors and unknown fields. The UndoStack charges exchanged sub-trees with it.
#pragma once

#include "model/Reflect.h"

#include <array>
#include <cstddef>
#include <optional>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

namespace edit
{
template <typename T>
std::size_t heapBytes(const T& v) noexcept;

namespace detail
{
template <typename T>
struct IsVector : std::false_type
{
};
template <typename T, typename A>
struct IsVector<std::vector<T, A>> : std::true_type
{
};
template <typename T>
struct IsArray : std::false_type
{
};
template <typename T, std::size_t N>
struct IsArray<std::array<T, N>> : std::true_type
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
struct IsPair : std::false_type
{
};
template <typename A, typename B>
struct IsPair<std::pair<A, B>> : std::true_type
{
};

// True when no value of T can own heap memory (no need to walk an array of them).
template <typename T>
constexpr bool flat()
{
    if constexpr (IsArray<T>::value)
        return flat<typename T::value_type>();
    else
        return std::is_trivially_copyable_v<T>;
}
} // namespace detail

template <typename T>
std::size_t heapBytes(const T& v) noexcept
{
    if constexpr (std::is_same_v<T, std::string>)
    {
        // Past the small-string buffer, the characters live outside the object.
        const auto* p = reinterpret_cast<const unsigned char*>(v.data());
        const auto* self = reinterpret_cast<const unsigned char*>(&v);
        return p >= self && p < self + sizeof v ? 0 : v.capacity() + 1;
    }
    else if constexpr (detail::IsVector<T>::value)
    {
        std::size_t n = v.capacity() * sizeof(typename T::value_type);
        if constexpr (! detail::flat<typename T::value_type>())
            for (const auto& e : v)
                n += heapBytes(e);
        return n;
    }
    else if constexpr (detail::IsArray<T>::value)
    {
        std::size_t n = 0;
        if constexpr (! detail::flat<typename T::value_type>())
            for (const auto& e : v)
                n += heapBytes(e);
        return n;
    }
    else if constexpr (detail::IsOptional<T>::value)
        return v ? heapBytes(*v) : 0;
    else if constexpr (detail::IsPair<T>::value)
        return heapBytes(v.first) + heapBytes(v.second);
    else if constexpr (std::is_same_v<T, model::Unknown>)
        return heapBytes(v.fields);
    else if constexpr (model::Reflected<T>)
    {
        std::size_t n = 0;
        model::forEachField<T>([&](const auto& field) { n += heapBytes(v.*field.member); });
        if constexpr (model::HasUnknown<T>)
            n += heapBytes(v.unknown);
        return n;
    }
    else
    {
        static_assert(std::is_trivially_copyable_v<T>, "heapBytes: a model type it does not know");
        return 0;
    }
}

template <typename T>
std::size_t deepSize(const T& v) noexcept
{
    return sizeof(T) + heapBytes(v);
}
} // namespace edit
