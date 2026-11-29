// SHA-256 (FIPS 180-4): content ids ("sha256:<hex>") of imported files and pool samples. Incremental; no allocation.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>

namespace base
{
class Sha256
{
public:
    using Digest = std::array<std::uint8_t, 32>;

    Sha256() noexcept { reset(); }
    void reset() noexcept;
    void update(std::span<const std::byte> bytes) noexcept;
    Digest finish() noexcept; // the object is reset afterwards

    static Digest of(std::span<const std::byte> bytes) noexcept;
    static std::string hex(const Digest& d);
    // "sha256:<64 lowercase hex digits>"
    static std::string contentId(std::span<const std::byte> bytes);

private:
    void block(const std::uint8_t* p) noexcept;
    std::array<std::uint32_t, 8> h_ {};
    std::array<std::uint8_t, 64> buf_ {};
    std::size_t used_ = 0;
    std::uint64_t total_ = 0;
};
} // namespace base
