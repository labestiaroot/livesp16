// A value or an error, for fallible non-real-time operations (files, devices, formats). No exceptions cross module
// boundaries. An error carries a user-facing message and a log-only detail. (Ported from v1 core/util/Result.h.)
#pragma once

#include <cstdlib>
#include <optional>
#include <string>
#include <utility>

namespace base
{
struct Error
{
    std::string message;   // shown to the user
    std::string detail {}; // log only (errno text, path, …)
};

template <typename T>
class [[nodiscard]] Result
{
public:
    Result(T value) : value_(std::move(value)) {}
    Result(Error error) : error_(std::move(error)) {}
    static Result failure(std::string message, std::string detail = {})
    {
        return Error {std::move(message), std::move(detail)};
    }

    bool ok() const noexcept { return value_.has_value(); }
    explicit operator bool() const noexcept { return ok(); }
    T& value() &
    {
        if (! value_.has_value())
            std::abort();
        return *value_;
    }
    const T& value() const&
    {
        if (! value_.has_value())
            std::abort();
        return *value_;
    }
    T&& value() &&
    {
        if (! value_.has_value())
            std::abort();
        return std::move(*value_);
    }
    T* operator->()
    {
        if (! value_.has_value())
            std::abort();
        return &*value_;
    }
    const T* operator->() const
    {
        if (! value_.has_value())
            std::abort();
        return &*value_;
    }
    const Error& error() const noexcept { return error_; }

private:
    std::optional<T> value_;
    Error error_ {};
};

template <>
class [[nodiscard]] Result<void>
{
public:
    Result() = default;
    Result(Error error) : ok_(false), error_(std::move(error)) {}
    static Result failure(std::string message, std::string detail = {})
    {
        return Error {std::move(message), std::move(detail)};
    }

    bool ok() const noexcept { return ok_; }
    explicit operator bool() const noexcept { return ok_; }
    const Error& error() const noexcept { return error_; }

private:
    bool ok_ = true;
    Error error_ {};
};
} // namespace base
