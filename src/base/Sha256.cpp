#include "base/Sha256.h"

#include <algorithm>
#include <cstring>

namespace base
{
namespace
{
constexpr std::array<std::uint32_t, 64> kK {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
    0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
    0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
    0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
    0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};

constexpr std::size_t kBlockWords = 16; // lint-ok: SHA-256's 512-bit block
constexpr std::uint32_t rotr(std::uint32_t x, int n) noexcept { return (x >> n) | (x << (32 - n)); }
} // namespace

void Sha256::reset() noexcept
{
    h_ = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
    used_ = 0;
    total_ = 0;
}

void Sha256::block(const std::uint8_t* p) noexcept
{
    std::array<std::uint32_t, 64> w {};
    for (std::size_t i = 0; i < kBlockWords; ++i)
        w[i] = (std::uint32_t {p[4 * i]} << 24) | (std::uint32_t {p[4 * i + 1]} << 16) | // lint-ok: big-endian bytes
               (std::uint32_t {p[4 * i + 2]} << 8) | std::uint32_t {p[4 * i + 3]};
    for (std::size_t i = kBlockWords; i < 64; ++i)
    {
        const auto s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
        const auto s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - kBlockWords] + s0 + w[i - 7] + s1;
    }
    auto [a, b, c, d, e, f, g, h] = h_;
    for (std::size_t i = 0; i < 64; ++i)
    {
        const auto t1 = h + (rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25)) + ((e & f) ^ (~e & g)) + kK[i] + w[i];
        const auto t2 = (rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22)) + ((a & b) ^ (a & c) ^ (b & c));
        h = g;
        g = f;
        f = e;
        e = d + t1;
        d = c;
        c = b;
        b = a;
        a = t1 + t2;
    }
    const std::array<std::uint32_t, 8> add {a, b, c, d, e, f, g, h};
    for (std::size_t i = 0; i < 8; ++i)
        h_[i] += add[i];
}

void Sha256::update(std::span<const std::byte> bytes) noexcept
{
    total_ += bytes.size();
    const auto* p = reinterpret_cast<const std::uint8_t*>(bytes.data());
    std::size_t n = bytes.size();
    if (used_ > 0)
    {
        const auto take = std::min(n, buf_.size() - used_);
        std::memcpy(buf_.data() + used_, p, take);
        used_ += take;
        p += take;
        n -= take;
        if (used_ < buf_.size())
            return;
        block(buf_.data());
        used_ = 0;
    }
    for (; n >= buf_.size(); p += buf_.size(), n -= buf_.size())
        block(p);
    if (n > 0)
        std::memcpy(buf_.data(), p, n);
    used_ = n;
}

Sha256::Digest Sha256::finish() noexcept
{
    const std::uint64_t bits = total_ * 8;
    buf_[used_++] = 0x80;
    if (used_ > 56)
    {
        std::memset(buf_.data() + used_, 0, buf_.size() - used_);
        block(buf_.data());
        used_ = 0;
    }
    std::memset(buf_.data() + used_, 0, 56 - used_);
    for (int k = 0; k < 8; ++k)
        buf_[56 + static_cast<std::size_t>(k)] = static_cast<std::uint8_t>(bits >> (56 - 8 * k));
    block(buf_.data());
    Digest d {};
    for (std::size_t i = 0; i < 8; ++i)
        for (std::size_t k = 0; k < 4; ++k)
            d[4 * i + k] = static_cast<std::uint8_t>(h_[i] >> (24 - 8 * k));
    reset();
    return d;
}

Sha256::Digest Sha256::of(std::span<const std::byte> bytes) noexcept
{
    Sha256 s;
    s.update(bytes);
    return s.finish();
}

std::string Sha256::hex(const Digest& d)
{
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out;
    out.reserve(d.size() * 2);
    for (const auto b : d)
    {
        out += kHex[b >> 4];
        out += kHex[b & 0x0f]; // lint-ok: a hex digit
    }
    return out;
}

std::string Sha256::contentId(std::span<const std::byte> bytes) { return "sha256:" + hex(of(bytes)); }
} // namespace base
