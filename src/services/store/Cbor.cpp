#include "services/store/Cbor.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <limits>
#include <unordered_set>

namespace services::store::cbor
{
namespace
{
const std::string kEmptyText;
const Bytes kEmptyBytes;
const Array kEmptyArray;
const Map kEmptyMap;

enum Major : std::uint8_t { kUint = 0, kNegint = 1, kBytes = 2, kText = 3, kArray = 4, kMap = 5, kTag = 6, kSimple = 7 };

void head(Bytes& out, std::uint8_t major, std::uint64_t n)
{
    const auto put = [&](std::uint8_t b) { out.push_back(static_cast<std::byte>(b)); };
    const std::uint8_t m = static_cast<std::uint8_t>(major << 5);
    if (n < 24)
        put(static_cast<std::uint8_t>(m | n));
    else if (n <= 0xFF)
        put(m | 24), put(static_cast<std::uint8_t>(n));
    else if (n <= 0xFFFF)
    {
        put(m | 25);
        for (int s = 8; s >= 0; s -= 8)
            put(static_cast<std::uint8_t>(n >> s));
    }
    else if (n <= 0xFFFFFFFFu)
    {
        put(m | 26);
        for (int s = 24; s >= 0; s -= 8)
            put(static_cast<std::uint8_t>(n >> s));
    }
    else
    {
        put(m | 27);
        for (int s = 56; s >= 0; s -= 8)
            put(static_cast<std::uint8_t>(n >> s));
    }
}

void encodeFloat(Bytes& out, double d)
{
    const auto put = [&](std::uint8_t b) { out.push_back(static_cast<std::byte>(b)); };
    if (std::isnan(d))
    {
        put(0xFA); // one NaN: float32 quiet NaN
        for (std::uint8_t b : {0x7F, 0xC0, 0x00, 0x00})
            put(b);
        return;
    }
    const float f = static_cast<float>(d);
    if (static_cast<double>(f) == d)
    {
        const auto bits = std::bit_cast<std::uint32_t>(f);
        put(0xFA);
        for (int s = 24; s >= 0; s -= 8)
            put(static_cast<std::uint8_t>(bits >> s));
        return;
    }
    const auto bits = std::bit_cast<std::uint64_t>(d);
    put(0xFB);
    for (int s = 56; s >= 0; s -= 8)
        put(static_cast<std::uint8_t>(bits >> s));
}

class Decoder
{
public:
    Decoder(std::span<const std::byte> in, Limits limits) : in_(in), limits_(limits) {}

    base::Result<Value> run()
    {
        Value v;
        if (! item(v, 0))
            return base::Result<Value>::failure("The file is damaged", error_ + " at byte " + std::to_string(pos_));
        if (pos_ != in_.size())
            return base::Result<Value>::failure("The file is damaged",
                                                "trailing bytes after the value at byte " + std::to_string(pos_));
        return v;
    }

private:
    bool fail(std::string what)
    {
        if (error_.empty())
            error_ = std::move(what);
        return false;
    }
    std::size_t left() const noexcept { return in_.size() - pos_; }
    bool byte(std::uint8_t& b)
    {
        if (pos_ >= in_.size())
            return fail("unexpected end");
        b = static_cast<std::uint8_t>(in_[pos_++]);
        return true;
    }
    bool argument(std::uint8_t info, std::uint64_t& n)
    {
        if (info < 24)
            return n = info, true;
        int bytes = 0;
        switch (info)
        {
            case 24: bytes = 1; break;
            case 25: bytes = 2; break;
            case 26: bytes = 4; break;
            case 27: bytes = 8; break;
            default: return fail(info == 31 ? "indefinite length (not allowed)" : "reserved additional information");
        }
        n = 0;
        for (int i = 0; i < bytes; ++i)
        {
            std::uint8_t b = 0;
            if (! byte(b))
                return false;
            n = (n << 8) | b;
        }
        return true;
    }

    bool item(Value& out, int depth)
    {
        if (depth > limits_.depth)
            return fail("nested too deeply");
        if (++totalValues_ > limits_.maxTotalValues)
            return fail("too many CBOR values");
        std::uint8_t initial = 0;
        if (! byte(initial))
            return false;
        const std::uint8_t major = initial >> 5, info = initial & 0x1F;
        if (major == kSimple)
            return simple(out, info);
        std::uint64_t n = 0;
        if (! argument(info, n))
            return false;
        switch (major)
        {
            case kUint:
                if (n > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()))
                    return fail("integer out of range");
                out = Value(static_cast<long long>(n));
                return true;
            case kNegint:
                if (n > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()))
                    return fail("integer out of range");
                out = Value(-1 - static_cast<long long>(n));
                return true;
            case kBytes:
            case kText:
            {
                if (n > left())
                    return fail("length beyond the end");
                const auto* p = in_.data() + pos_;
                pos_ += static_cast<std::size_t>(n);
                if (major == kBytes)
                    out = Value(Bytes(p, p + n));
                else
                    out = Value(std::string(reinterpret_cast<const char*>(p), static_cast<std::size_t>(n)));
                return true;
            }
            case kArray:
            {
                if (n > limits_.maxArrayEntries)
                    return fail("array exceeds maxArrayEntries");
                if (n > left()) // every item takes at least one byte
                    return fail("length beyond the end");
                Array a;
                a.reserve(static_cast<std::size_t>(n));
                for (std::uint64_t i = 0; i < n; ++i)
                {
                    a.emplace_back();
                    if (! item(a.back(), depth + 1))
                        return false;
                }
                out = Value(std::move(a));
                return true;
            }
            case kMap:
            {
                if (n > limits_.maxMapEntries)
                    return fail("map exceeds maxMapEntries");
                if (n > left() / 2)
                    return fail("length beyond the end");
                constexpr std::size_t kLinearDuplicateLimit = 32;
                const auto count = static_cast<std::size_t>(n);
                const bool useHash = count > kLinearDuplicateLimit;
                std::unordered_set<std::int64_t> seenInts;
                std::unordered_set<std::string_view> seenTexts;
                Map m;
                m.reserve(count); // guarantees element stability for seenTexts string_views
                for (std::uint64_t i = 0; i < n; ++i)
                {
                    Value k, v;
                    if (! item(k, depth + 1) || ! item(v, depth + 1))
                        return false;
                    if (! k.isInt() && ! k.isText())
                        return fail("map key is not an integer or text");
                    if (useHash)
                    {
                        if (k.isInt())
                        {
                            if (! seenInts.insert(k.asInt()).second)
                                return fail("duplicate map key");
                        }
                        else
                        {
                            if (seenTexts.find(std::string_view(k.asText())) != seenTexts.end())
                                return fail("duplicate map key");
                        }
                    }
                    else
                    {
                        for (const auto& [ek, ev] : m)
                            if (ek == k)
                                return fail("duplicate map key");
                    }
                    m.emplace_back(std::move(k), std::move(v));
                    if (useHash && m.back().first.isText())
                        seenTexts.insert(std::string_view(m.back().first.asText()));
                }
                out = Value(std::move(m));
                return true;
            }
            default: return fail("tags are not used by this format");
        }
    }

    bool simple(Value& out, std::uint8_t info)
    {
        std::uint64_t bits = 0;
        switch (info)
        {
            case 20: out = Value(false); return true;
            case 21: out = Value(true); return true;
            case 22: out = Value(nullptr); return true;
            case 25:
            {
                if (! argument(info, bits))
                    return false;
                // float16 (other encoders): sign, 5-bit exponent, 10-bit fraction
                const int e = static_cast<int>((bits >> 10) & 0x1F), f = static_cast<int>(bits & 0x3FF);
                const double d = e == 0    ? std::ldexp(f, -24)
                                 : e == 31 ? (f == 0 ? std::numeric_limits<double>::infinity()
                                                     : std::numeric_limits<double>::quiet_NaN())
                                           : std::ldexp(f + 1024, e - 25);
                out = Value((bits & 0x8000) != 0 ? -d : d);
                return true;
            }
            case 26:
                if (! argument(info, bits))
                    return false;
                out = Value(static_cast<double>(std::bit_cast<float>(static_cast<std::uint32_t>(bits))));
                return true;
            case 27:
                if (! argument(info, bits))
                    return false;
                out = Value(std::bit_cast<double>(bits));
                return true;
            default: return fail("unsupported simple value");
        }
    }

    std::span<const std::byte> in_;
    Limits limits_;
    std::size_t pos_ = 0;
    std::size_t totalValues_ = 0;
    std::string error_;
};
} // namespace

bool operator== (const Value& a, const Value& b)
{
    if (a.type() != b.type())
        return false;
    const auto* ma = std::get_if<Map>(&a.v_);
    const auto* mb = std::get_if<Map>(&b.v_);
    if (ma == nullptr || mb == nullptr)
        return a.v_ == b.v_;
    if (ma->size() != mb->size())
        return false;
    for (const auto& entryA : *ma)
    {
        bool matched = false;
        for (const auto& entryB : *mb)
        {
            if (entryB.first == entryA.first)
            {
                if (! (entryB.second == entryA.second))
                    return false;
                matched = true;
                break;
            }
        }
        if (! matched)
            return false;
    }
    return true;
}

std::int64_t Value::asInt() const noexcept
{
    if (const auto* i = std::get_if<std::int64_t>(&v_))
        return *i;
    if (const auto* d = std::get_if<double>(&v_))
    {
        if (! std::isfinite(*d) || *d < -0x1p63 || *d >= 0x1p63)
            return 0;
        return static_cast<std::int64_t>(*d);
    }
    return 0;
}

double Value::asDouble() const noexcept
{
    if (const auto* d = std::get_if<double>(&v_))
        return *d;
    if (const auto* i = std::get_if<std::int64_t>(&v_))
        return static_cast<double>(*i);
    return 0.0;
}

const std::string& Value::asText() const { return isText() ? std::get<std::string>(v_) : kEmptyText; }
const Bytes& Value::asBytes() const { return isBytes() ? std::get<Bytes>(v_) : kEmptyBytes; }
const Array& Value::asArray() const { return isArray() ? std::get<Array>(v_) : kEmptyArray; }
const Map& Value::asMap() const { return isMap() ? std::get<Map>(v_) : kEmptyMap; }

Array& Value::array()
{
    if (! isArray())
        v_ = Array {};
    return std::get<Array>(v_);
}

Map& Value::map()
{
    if (! isMap())
        v_ = Map {};
    return std::get<Map>(v_);
}

const Value* Value::find(std::int64_t key) const noexcept
{
    const auto* m = std::get_if<Map>(&v_);
    if (m == nullptr)
        return nullptr;
    for (const auto& [k, v] : *m)
        if (const auto* ki = std::get_if<std::int64_t>(&k.v_); ki != nullptr && *ki == key)
            return &v;
    return nullptr;
}

const Value* Value::find(std::string_view key) const noexcept
{
    const auto* m = std::get_if<Map>(&v_);
    if (m == nullptr)
        return nullptr;
    for (const auto& [k, v] : *m)
        if (const auto* ks = std::get_if<std::string>(&k.v_); ks != nullptr && std::string_view(*ks) == key)
            return &v;
    return nullptr;
}

Value& Value::set(Value key, Value value)
{
    auto& m = map();
    for (auto& [k, v] : m)
        if (k == key)
            return v = std::move(value);
    m.emplace_back(std::move(key), std::move(value));
    return m.back().second;
}

void encodeTo(const Value& value, Bytes& out)
{
    switch (value.type())
    {
        case Value::Type::Null: out.push_back(std::byte {0xF6}); return;
        case Value::Type::Bool: out.push_back(std::byte {static_cast<std::uint8_t>(value.asBool() ? 0xF5 : 0xF4)}); return;
        case Value::Type::Int:
        {
            const auto i = value.asInt();
            if (i >= 0)
                head(out, kUint, static_cast<std::uint64_t>(i));
            else
                head(out, kNegint, static_cast<std::uint64_t>(-1 - i));
            return;
        }
        case Value::Type::Float: encodeFloat(out, value.asDouble()); return;
        case Value::Type::ByteString:
            head(out, kBytes, value.asBytes().size());
            out.insert(out.end(), value.asBytes().begin(), value.asBytes().end());
            return;
        case Value::Type::Text:
        {
            const auto& s = value.asText();
            head(out, kText, s.size());
            const auto* p = reinterpret_cast<const std::byte*>(s.data());
            out.insert(out.end(), p, p + s.size());
            return;
        }
        case Value::Type::List:
            head(out, kArray, value.asArray().size());
            for (const auto& v : value.asArray())
                encodeTo(v, out);
            return;
        case Value::Type::Dict:
        {
            // Deterministic: entries sorted by the bytes of their encoded keys. For non-negative integer keys (every
            // map of the model: field tags, element indices) that order is the numeric one — a longer head encodes
            // a larger number — so they sort in place, without encoding each key apart.
            const auto& m = value.asMap();
            if (std::all_of(m.begin(), m.end(), [](const auto& e) { return e.first.isInt() && e.first.asInt() >= 0; }))
            {
                std::vector<const Map::value_type*> order;
                order.reserve(m.size());
                for (const auto& e : m)
                    order.push_back(&e);
                std::sort(order.begin(), order.end(),
                          [](const auto* a, const auto* b) { return a->first.asInt() < b->first.asInt(); });
                head(out, kMap, order.size());
                for (const auto* e : order)
                {
                    encodeTo(e->first, out);
                    encodeTo(e->second, out);
                }
                return;
            }
            std::vector<std::pair<Bytes, const Value*>> entries;
            entries.reserve(value.asMap().size());
            for (const auto& [k, v] : value.asMap())
            {
                Bytes key;
                encodeTo(k, key);
                entries.emplace_back(std::move(key), &v);
            }
            // Bytewise, shorter first on a common prefix (RFC 8949 §4.2.1). Not vector's <=>: GCC 13 -O3 on 32-bit
            // targets sees an unbounded memcmp in it (-Wstringop-overread).
            std::sort(entries.begin(), entries.end(),
                      [](const auto& a, const auto& b)
                      {
                          const std::size_t n = std::min(a.first.size(), b.first.size());
                          for (std::size_t i = 0; i < n; ++i)
                              if (a.first[i] != b.first[i])
                                  return a.first[i] < b.first[i];
                          return a.first.size() < b.first.size();
                      });
            head(out, kMap, entries.size());
            for (const auto& [k, v] : entries)
            {
                out.insert(out.end(), k.begin(), k.end());
                encodeTo(*v, out);
            }
            return;
        }
    }
}

Bytes encode(const Value& value)
{
    Bytes out;
    encodeTo(value, out);
    return out;
}

base::Result<Value> decode(std::span<const std::byte> bytes, Limits limits) { return Decoder(bytes, limits).run(); }
} // namespace services::store::cbor
