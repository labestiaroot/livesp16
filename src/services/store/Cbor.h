// CBOR (RFC 8949) for the native bundle (plan §11.1): a value tree, a deterministic encoder and a strict decoder.
//
// Encoding is "core deterministic" (RFC 8949 §4.2.1): shortest integer and length forms, definite lengths only, map
// keys sorted by their encoded bytes. A float is written as float32 when that is exact, else float64 (no float16), so
// the same tree always gives the same bytes — saves are diffable and hashes stable.
//
// The decoder reads files from USB sticks: it accepts definite lengths only, rejects duplicate map keys, trailing
// bytes, integers outside int64, nesting deeper than Limits::depth and any length larger than the bytes left, so a
// hostile file cannot make it allocate more than its own size. Tags (major 6) and simple values other than
// false/true/null are rejected: the format uses none.
#pragma once

#include "base/Result.h"

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace services::store::cbor
{
class Value;
using Array = std::vector<Value>;
using Map = std::vector<std::pair<Value, Value>>; // insertion order; encode() sorts
using Bytes = std::vector<std::byte>;

class Value
{
public:
    enum class Type : std::uint8_t { Null, Bool, Int, Float, ByteString, Text, List, Dict };

    Value() noexcept = default;
    Value(std::nullptr_t) noexcept {}
    Value(bool b) noexcept : v_(b) {}
    Value(int i) noexcept : v_(static_cast<std::int64_t>(i)) {}
    Value(unsigned i) noexcept : v_(static_cast<std::int64_t>(i)) {}
    Value(long i) noexcept : v_(static_cast<std::int64_t>(i)) {}
    Value(long long i) noexcept : v_(static_cast<std::int64_t>(i)) {}
    Value(unsigned long i) noexcept : v_(static_cast<std::int64_t>(i)) {}
    Value(unsigned long long i) noexcept : v_(static_cast<std::int64_t>(i)) {}
    Value(double d) noexcept : v_(d) {}
    Value(float f) noexcept : v_(static_cast<double>(f)) {}
    Value(std::string s) : v_(std::move(s)) {}
    Value(std::string_view s) : v_(std::string(s)) {}
    Value(const char* s) : v_(std::string(s)) {}
    Value(Bytes b) : v_(std::move(b)) {}
    Value(Array a) : v_(std::move(a)) {}
    Value(Map m) : v_(std::move(m)) {}

    Type type() const noexcept { return static_cast<Type>(v_.index()); }
    bool isNull() const noexcept { return type() == Type::Null; }
    bool isBool() const noexcept { return type() == Type::Bool; }
    bool isInt() const noexcept { return type() == Type::Int; }
    bool isFloat() const noexcept { return type() == Type::Float; }
    bool isNumber() const noexcept { return isInt() || isFloat(); }
    bool isText() const noexcept { return type() == Type::Text; }
    bool isBytes() const noexcept { return type() == Type::ByteString; }
    bool isArray() const noexcept { return type() == Type::List; }
    bool isMap() const noexcept { return type() == Type::Dict; }

    bool asBool() const noexcept
    {
        const auto* b = std::get_if<bool>(&v_);
        return b != nullptr && *b;
    }
    std::int64_t asInt() const noexcept;    // a float is truncated; anything else 0
    double asDouble() const noexcept;       // an int is converted; anything else 0
    const std::string& asText() const;      // empty unless text
    const Bytes& asBytes() const;
    const Array& asArray() const;
    const Map& asMap() const;
    Array& array();                         // becomes an empty array unless one
    Map& map();                             // becomes an empty map unless one

    // Map lookup (linear: maps here are small and keyed by integer tags).
    const Value* find(std::int64_t key) const noexcept;
    const Value* find(std::string_view key) const noexcept;
    Value& set(Value key, Value value); // replaces an equal key

    // Maps compare as sets of entries (the order they were built or read in does not matter).
    friend bool operator== (const Value& a, const Value& b);

private:
    std::variant<std::monostate, bool, std::int64_t, double, Bytes, std::string, Array, Map> v_;
};

struct Limits
{
    int depth = 64;
    std::size_t maxMapEntries = 65536;
    std::size_t maxArrayEntries = 65536;
    std::size_t maxTotalValues = 500000;
};

Bytes encode(const Value& value);
void encodeTo(const Value& value, Bytes& out);
base::Result<Value> decode(std::span<const std::byte> bytes, Limits limits = {});
} // namespace services::store::cbor
