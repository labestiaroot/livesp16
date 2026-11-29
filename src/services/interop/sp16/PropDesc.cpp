#include "services/interop/sp16/PropDesc.h"

#include <cmath>
#include <cstdio>
#include <limits>

namespace services::interop::sp16
{
std::string_view toString(Kind k) noexcept
{
    switch (k)
    {
        case Kind::Int: return "an integer";
        case Kind::Bool: return "a flag";
        case Kind::Number: return "a number";
        case Kind::String: return "text";
        case Kind::Binary: return "binary data";
        case Kind::Array: return "an array";
        case Kind::Any: return "a value";
    }
    return "a value";
}

std::string describe(const Var& v)
{
    char buf[64];
    switch (v.t)
    {
        case Var::T::Void: return "void";
        case Var::T::Undefined: return "undefined";
        case Var::T::Int: return "int " + std::to_string(v.i);
        case Var::T::Int64: return "int64 " + std::to_string(v.i);
        case Var::T::True: return "true";
        case Var::T::False: return "false";
        case Var::T::Double: std::snprintf(buf, sizeof buf, "double %.17g", v.d); return buf;
        case Var::T::String:
            return "string \"" + (v.s.size() > 64 ? v.s.substr(0, 61) + "..." : v.s) + "\"";
        case Var::T::Array: return "array of " + std::to_string(v.a.size());
        case Var::T::Binary: return "binary " + std::to_string(v.bin.size()) + " bytes";
    }
    return "?";
}

std::optional<std::int64_t> asInt(const Var& v) noexcept
{
    if (v.t == Var::T::Int || v.t == Var::T::Int64)
        return v.i;
    if (v.t == Var::T::Double && std::isfinite(v.d) && std::trunc(v.d) == v.d &&
        std::fabs(v.d) < 9.0e15) // exact in a double
        return static_cast<std::int64_t>(v.d);
    return std::nullopt;
}

std::optional<bool> asBool(const Var& v) noexcept
{
    if (v.isBool())
        return v.t == Var::T::True;
    if ((v.t == Var::T::Int || v.t == Var::T::Int64) && (v.i == 0 || v.i == 1))
        return v.i == 1;
    return std::nullopt;
}

std::optional<double> asNumber(const Var& v) noexcept
{
    if (v.t == Var::T::Double)
        return std::isfinite(v.d) ? std::optional<double>(v.d) : std::nullopt;
    if (v.t == Var::T::Int || v.t == Var::T::Int64)
        return static_cast<double>(v.i);
    return std::nullopt;
}
} // namespace services::interop::sp16
