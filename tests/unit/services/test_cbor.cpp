// CBOR: RFC 8949 Appendix A vectors, deterministic encoding, strict decoding of hostile input.
#include "services/store/Cbor.h"

#include <catch_amalgamated.hpp>

#include <cmath>
#include <string>

using namespace services::store::cbor;

namespace
{
std::string hex(const Bytes& b)
{
    static const char* digits = "0123456789abcdef";
    std::string s;
    for (auto x : b)
    {
        const auto v = static_cast<unsigned>(x);
        s += digits[v >> 4];
        s += digits[v & 0x0Fu];
    }
    return s;
}

Bytes unhex(std::string_view s)
{
    Bytes b;
    for (std::size_t i = 0; i + 1 < s.size(); i += 2)
        b.push_back(static_cast<std::byte>(std::stoi(std::string(s.substr(i, 2)), nullptr, 16)));
    return b;
}
} // namespace

TEST_CASE("cbor: RFC 8949 appendix A encodings", "[services][cbor]")
{
    CHECK(hex(encode(0)) == "00");
    CHECK(hex(encode(23)) == "17");
    CHECK(hex(encode(24)) == "1818");
    CHECK(hex(encode(100)) == "1864");
    CHECK(hex(encode(1000)) == "1903e8");
    CHECK(hex(encode(1000000)) == "1a000f4240");
    CHECK(hex(encode(1000000000000LL)) == "1b000000e8d4a51000");
    CHECK(hex(encode(-1)) == "20");
    CHECK(hex(encode(-1000)) == "3903e7");
    CHECK(hex(encode(1.5)) == "fa3fc00000");           // float32 is exact (RFC: f16, which we do not write)
    CHECK(hex(encode(1.1)) == "fb3ff199999999999a");
    CHECK(hex(encode(100000.0)) == "fa47c35000");
    CHECK(hex(encode(false)) == "f4");
    CHECK(hex(encode(true)) == "f5");
    CHECK(hex(encode(nullptr)) == "f6");
    CHECK(hex(encode("")) == "60");
    CHECK(hex(encode("IETF")) == "6449455446");
    CHECK(hex(encode("\xc3\xbc")) == "62c3bc");
    CHECK(hex(encode(Array {1, 2, 3})) == "83010203");
    CHECK(hex(encode(Array {1, Array {2, 3}, Array {4, 5}})) == "8301820203820405");
    CHECK(hex(encode(Map {{1, 2}, {3, 4}})) == "a201020304");
    CHECK(hex(encode(Bytes {std::byte {1}, std::byte {2}, std::byte {3}, std::byte {4}})) == "4401020304");
}

TEST_CASE("cbor: maps are written in key order whatever their insertion order", "[services][cbor]")
{
    const Value a(Map {{"b", 2}, {10, 1}, {-1, 3}, {"a", 4}, {100, 5}});
    const Value b(Map {{100, 5}, {"a", 4}, {-1, 3}, {10, 1}, {"b", 2}});
    CHECK(encode(a) == encode(b));
    // RFC 8949 §4.2.1: 10, 100, -1, "a", "b" (by encoded bytes: 0a, 1864, 20, 6161, 6162)
    CHECK(hex(encode(a)) == "a50a011864052003616104616202");
    // Non-negative integer keys only (the model's maps, sorted numerically): across every head length.
    const Value ints(Map {{65536, 0}, {256, 0}, {24, 0}, {0, 0}, {23, 0}, {255, 0}, {1, 0}});
    CHECK(hex(encode(ints)) == "a7" "0000" "0100" "1700" "181800" "18ff00" "19010000" "1a0001000000");
    // A negative key among them takes the general path: after every non-negative one.
    CHECK(hex(encode(Value(Map {{-1, 0}, {256, 0}, {0, 0}}))) == "a3" "0000" "19010000" "2000");
}

TEST_CASE("cbor: what is encoded decodes to the same tree", "[services][cbor]")
{
    Value v(Map {});
    v.set(1, "name");
    v.set(2, Array {0, -5, 1.0, 0.25, 1e300, -0.0, true, nullptr});
    v.set(3, Bytes(300, std::byte {0xAB}));
    v.set("x", Map {{7, Array {}}});
    v.set(4, 9223372036854775807LL);
    v.set(5, -9223372036854775807LL - 1);
    const auto bytes = encode(v);
    const auto back = decode(bytes);
    REQUIRE(back.ok());
    CHECK(back.value() == v);
    CHECK(encode(back.value()) == bytes);
    CHECK(back.value().find(1)->asText() == "name");
    CHECK(back.value().find("x")->isMap());
    CHECK(back.value().find(99) == nullptr);
    CHECK(std::isnan(decode(encode(NAN)).value().asDouble()));
    CHECK(hex(encode(NAN)) == "fa7fc00000");
}

TEST_CASE("cbor: other encoders' float16 is read", "[services][cbor]")
{
    CHECK(decode(unhex("f93c00")).value().asDouble() == 1.0);
    CHECK(decode(unhex("f97bff")).value().asDouble() == 65504.0);
    CHECK(decode(unhex("f90001")).value().asDouble() == std::ldexp(1.0, -24));
    CHECK(decode(unhex("f9c400")).value().asDouble() == -4.0);
    CHECK(std::isinf(decode(unhex("f97c00")).value().asDouble()));
}

TEST_CASE("cbor: hostile input is refused without large allocations", "[services][cbor]")
{
    for (const char* bad : {
             "",                   // nothing
             "5f",                 // indefinite byte string
             "9f01ff",             // indefinite array
             "bf",                 // indefinite map
             "1c",                 // reserved additional information
             "1bffffffffffffffff", // beyond int64
             "3bffffffffffffffff", // beyond int64 (negative)
             "5bffffffffffffffff", // byte string longer than the file
             "7a7fffffff41",       // text longer than the file
             "9bffffffffffffffff", // array count larger than the file
             "bbffffffffffffffff", // map count larger than the file
             "a201020103",         // duplicate key
             "a1f601",             // null as a key
             "c101",               // a tag
             "f0",                 // unassigned simple value
             "0101",               // trailing bytes
             "8301",               // cut array
         })
    {
        INFO(bad);
        CHECK_FALSE(decode(unhex(bad)).ok());
    }
    Bytes deep(200, std::byte {0x81});
    deep.push_back(std::byte {0x00});
    CHECK_FALSE(decode(deep).ok());
    CHECK(decode(deep, {.depth = 300}).ok());
    const auto r = decode(unhex("5bffffffffffffffff"));
    CHECK(r.error().detail.find("at byte") != std::string::npos);
}
