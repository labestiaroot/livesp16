// A small JSON reader for the golden recipes and cases (RFC 8259; numbers as double, which holds every integer of the
// files, the float32 bit patterns included). Missing keys and out-of-range indices read as null; the typed getters
// return their default for a value of another type.
#pragma once

#include <cstddef>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace golden::json
{
class Value
{
public:
    enum class Type
    {
        Null,
        Bool,
        Number,
        String,
        Array,
        Object
    };

    Type type() const noexcept { return type_; }
    bool isNull() const noexcept { return type_ == Type::Null; }
    bool isObject() const noexcept { return type_ == Type::Object; }
    bool isArray() const noexcept { return type_ == Type::Array; }
    bool isNumber() const noexcept { return type_ == Type::Number; }
    bool isString() const noexcept { return type_ == Type::String; }
    bool isBool() const noexcept { return type_ == Type::Bool; }

    bool has(std::string_view key) const noexcept;
    const Value& operator[](std::string_view key) const noexcept;
    const Value& operator[](std::size_t index) const noexcept;
    std::size_t size() const noexcept { return type_ == Type::Array ? items_.size() : members_.size(); }
    const std::vector<Value>& items() const noexcept { return items_; }
    const std::vector<std::pair<std::string, Value>>& members() const noexcept { return members_; }

    double number(double fallback = 0.0) const noexcept { return type_ == Type::Number ? number_ : fallback; }
    int integer(int fallback = 0) const noexcept { return type_ == Type::Number ? static_cast<int>(number_) : fallback; }
    bool boolean(bool fallback = false) const noexcept { return type_ == Type::Bool ? bool_ : fallback; }
    const std::string& string() const noexcept { return string_; } // "" when not a string
    std::string string(std::string_view fallback) const { return type_ == Type::String ? string_ : std::string(fallback); }

    // Conversions in the style of the v1 harness's juce::var (the ported subjects use them): a number converts by C++
    // rules (truncation to int), a bool as 0/1, anything else as 0; str() is the string or "".
    explicit operator double() const noexcept { return type_ == Type::Number ? number_ : (bool_ ? 1.0 : 0.0); }
    explicit operator float() const noexcept { return static_cast<float>(static_cast<double>(*this)); }
    explicit operator int() const noexcept { return static_cast<int>(static_cast<double>(*this)); }
    explicit operator long long() const noexcept { return static_cast<long long>(static_cast<double>(*this)); }
    explicit operator bool() const noexcept { return static_cast<double>(*this) != 0.0; }
    const std::string& str() const noexcept { return string_; }
    const std::vector<Value>* arrayOrNull() const noexcept { return type_ == Type::Array ? &items_ : nullptr; }
    const Value* objectOrNull() const noexcept { return type_ == Type::Object ? this : nullptr; }

private:
    friend class Parser;
    Type type_ = Type::Null;
    bool bool_ = false;
    double number_ = 0.0;
    std::string string_;
    std::vector<Value> items_;
    std::vector<std::pair<std::string, Value>> members_;
};

// "" on success, else "line L: what".
std::string parse(std::string_view text, Value& out);
// Reads and parses a file.
std::string parseFile(const std::string& path, Value& out);
} // namespace golden::json
