// Pass 1 of the importer (plan §11.4): the stock tree's properties read into a typed mirror (StockIR) through
// constexpr tables, one row per property:
//
//   {"attackNorm", "attack", Kind::Number, Evidence::Observed, &ir::AmpEnv::attack}
//
// The generic walker (readProps) looks every property of a node up in its table — by the observed (real 1.6x file)
// name or the documented alias — checks its var type and stores it in the IR member. A property no row names is
// reported automatically ("not used by freesp16", the value stays in source/original.prj), a wrong var type is
// reported and the member stays absent. Hit counts per row feed the coverage test (every row has a fixture value).
#pragma once

#include "services/interop/sp16/MigrationReport.h"
#include "services/interop/sp16/ValueTreeCodec.h"

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace services::interop::sp16
{
template <typename T>
using Prop = std::optional<T>; // a stock property: nullopt when the file does not have it (or had a wrong type)

// What var types a row accepts. Int: int/int64 (and a double holding an integer: some writers did); Bool: true/false
// and int 0/1 (the observed schema stores flags as ints); Number: int, int64 or double; String; Binary; Array; Any:
// whatever the file holds (properties the schemas store differently, e.g. a packed int or a string), decided in pass 2.
// A void value (JUCE's "unset") is absent for every kind, without a report.
enum class Kind : std::uint8_t { Int, Bool, Number, String, Binary, Array, Any };

template <typename Ir>
struct PropDesc
{
    std::string_view name;  // the property as real 1.6x files spell it
    std::string_view alias; // the documented / older spelling, "" when the same
    Kind kind;
    Evidence evidence;
    // Exactly one of these is set, matching `kind`.
    Prop<std::int64_t> Ir::* asInt = nullptr;
    Prop<bool> Ir::* asBool = nullptr;
    Prop<double> Ir::* asNumber = nullptr;
    Prop<std::string> Ir::* asString = nullptr;
    Prop<Var> Ir::* asVar = nullptr; // Binary, Array, Any
};

// Row constructors: row("name", "alias", Evidence, &Ir::member) — the kind follows the member's type; blob(), array()
// and any() take a Prop<Var>.
template <typename Ir>
constexpr PropDesc<Ir> row(std::string_view n, std::string_view a, Evidence e, Prop<std::int64_t> Ir::* m)
{
    return {n, a, Kind::Int, e, m, nullptr, nullptr, nullptr, nullptr};
}
template <typename Ir>
constexpr PropDesc<Ir> row(std::string_view n, std::string_view a, Evidence e, Prop<bool> Ir::* m)
{
    return {n, a, Kind::Bool, e, nullptr, m, nullptr, nullptr, nullptr};
}
template <typename Ir>
constexpr PropDesc<Ir> row(std::string_view n, std::string_view a, Evidence e, Prop<double> Ir::* m)
{
    return {n, a, Kind::Number, e, nullptr, nullptr, m, nullptr, nullptr};
}
template <typename Ir>
constexpr PropDesc<Ir> row(std::string_view n, std::string_view a, Evidence e, Prop<std::string> Ir::* m)
{
    return {n, a, Kind::String, e, nullptr, nullptr, nullptr, m, nullptr};
}
template <typename Ir>
constexpr PropDesc<Ir> blob(std::string_view n, std::string_view a, Evidence e, Prop<Var> Ir::* m)
{
    return {n, a, Kind::Binary, e, nullptr, nullptr, nullptr, nullptr, m};
}
template <typename Ir>
constexpr PropDesc<Ir> array(std::string_view n, std::string_view a, Evidence e, Prop<Var> Ir::* m)
{
    return {n, a, Kind::Array, e, nullptr, nullptr, nullptr, nullptr, m};
}

template <typename Ir>
constexpr PropDesc<Ir> any(std::string_view n, std::string_view a, Evidence e, Prop<Var> Ir::* m)
{
    return {n, a, Kind::Any, e, nullptr, nullptr, nullptr, nullptr, m};
}

// No two rows of a table may answer to the same spelling (checked at compile time where the table is defined).
template <typename Ir, std::size_t N>
constexpr bool uniqueNames(const PropDesc<Ir> (&t)[N])
{
    for (std::size_t i = 0; i < N; ++i)
        for (std::size_t j = 0; j < N; ++j)
        {
            if (i == j)
                continue;
            if (t[i].name == t[j].name || (! t[i].alias.empty() && (t[i].alias == t[j].name || t[i].alias == t[j].alias)))
                return false;
        }
    return true;
}

std::string_view toString(Kind) noexcept;
// "int 300", "double 0.5", "string \"x\"", "binary 155648 bytes", "array of 6" — for the report.
std::string describe(const Var&);

// Per-row hit counters of one table, for the coverage test (optional).
struct Coverage
{
    std::span<int> hits; // one per row
};

// Converts `v` to the row's kind; nullopt when the var type does not fit.
std::optional<std::int64_t> asInt(const Var& v) noexcept;
std::optional<bool> asBool(const Var& v) noexcept;
std::optional<double> asNumber(const Var& v) noexcept;

// Reads the properties of `node` into `ir`. `where` prefixes report paths ("Scene 3 › Track 5 › PlaybackData").
template <typename Ir>
void readProps(const Node& node, Ir& ir, std::span<const PropDesc<Ir>> table, MigrationReport& report,
               const std::string& where, Coverage* coverage = nullptr)
{
    for (const auto& [name, value] : node.props)
    {
        const PropDesc<Ir>* d = nullptr;
        std::size_t index = 0;
        for (std::size_t k = 0; k < table.size(); ++k)
            if (table[k].name == name || (! table[k].alias.empty() && table[k].alias == name))
            {
                d = &table[k];
                index = k;
                break;
            }
        if (d == nullptr)
        {
            report.add(Severity::Info, where + "." + name, describe(value), "", "not used by freesp16 (kept in the source)",
                       Evidence::Documented);
            continue;
        }
        if (value.t == Var::T::Void)
            continue; // unset
        bool ok = false;
        switch (d->kind)
        {
            case Kind::Int:
                if (auto x = asInt(value); (ok = x.has_value()))
                    ir.*(d->asInt) = *x;
                break;
            case Kind::Bool:
                if (auto x = asBool(value); (ok = x.has_value()))
                    ir.*(d->asBool) = *x;
                break;
            case Kind::Number:
                if (auto x = asNumber(value); (ok = x.has_value()))
                    ir.*(d->asNumber) = *x;
                break;
            case Kind::String:
                if ((ok = value.t == Var::T::String))
                    ir.*(d->asString) = value.s;
                break;
            case Kind::Binary:
                if ((ok = value.t == Var::T::Binary))
                    ir.*(d->asVar) = value;
                break;
            case Kind::Array:
                if ((ok = value.t == Var::T::Array))
                    ir.*(d->asVar) = value;
                break;
            case Kind::Any:
                ok = true;
                ir.*(d->asVar) = value;
                break;
        }
        if (! ok)
            report.add(Severity::Lost, where + "." + name, describe(value), "default",
                       "expected " + std::string(toString(d->kind)), d->evidence);
        else if (coverage != nullptr && index < coverage->hits.size())
            ++coverage->hits[index];
    }
}

template <typename Ir, std::size_t N>
void readProps(const Node& node, Ir& ir, const PropDesc<Ir> (&table)[N], MigrationReport& report,
               const std::string& where, Coverage* coverage = nullptr)
{
    readProps(node, ir, std::span<const PropDesc<Ir>>(table, N), report, where, coverage);
}
} // namespace services::interop::sp16
