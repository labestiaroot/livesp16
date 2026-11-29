// Fields a reader found but this build has no member for (a newer file): kept per struct and written back, so
// opening and saving a project in an older build loses nothing (plan §11.1). The value is the field's own encoding
// (CBOR bytes), owned by the codec that wrote it.
#pragma once

#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

namespace model
{
struct Unknown
{
    std::vector<std::pair<std::int64_t, std::vector<std::byte>>> fields; // tag → encoded value
    bool empty() const noexcept { return fields.empty(); }
    friend bool operator== (const Unknown&, const Unknown&) = default;
};
} // namespace model
