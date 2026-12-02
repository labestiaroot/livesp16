// The rule for names a user gives to things kept as files (PRJ-004; v1 services/store/ProjectStore
// validateProjectName): projects (domain/Projects) and plug-in user presets (plugin/clap/UserPresets) take the same
// names, so a name valid for one is a valid file name for the other on every medium (FAT sticks included).
#pragma once

#include <cstddef>
#include <optional>
#include <string_view>

namespace base
{
inline constexpr std::size_t kMaxNameLength = 64; // code points (PRJ-004)

// PRJ-004 on UTF-8: 1–64 code points, none of / \ : * ? " < > |, no leading '.'; no control characters, no trailing
// space or '.' (FAT drops them), valid UTF-8. nullopt = valid, else the reason in UI wording.
std::optional<std::string_view> validateName(std::string_view utf8) noexcept;
} // namespace base
