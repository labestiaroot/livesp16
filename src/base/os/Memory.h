// Keeping real-time memory resident: no page fault may happen on the audio path.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string_view>

namespace base::os
{
// Locks all currently mapped pages (mlockall(MCL_CURRENT), desktop opt-in; never locks future pages for DMA/GPU
// driver safety, ERR-12). False when refused (RLIMIT_MEMLOCK); then lockMemory() the RT arenas.
bool lockAllMemory() noexcept;
// Surgically locks file-backed executable (.text, r-xp) mappings via /proc/self/maps without monolithic mlockall or
// DMA/GPU VMAs (ERR-12, SwapTotal=0).
bool lockCurrentMemory() noexcept;
// Pure parser/filter for one /proc/self/maps line used by lockCurrentMemory().
bool shouldSurgicalLockMapLine(std::string_view line, bool& prevWasGuard, std::uint64_t& prevEnd,
                               std::uint64_t& startOut, std::uint64_t& sizeOut) noexcept;
bool lockMemory(const void* address, std::size_t bytes) noexcept;
// Touches every page of [address, address + bytes) so it is mapped now.
void prefault(void* address, std::size_t bytes) noexcept;
// Touches `bytes` of the calling thread's stack (call at thread start).
void prefaultStack(std::size_t bytes) noexcept;
std::size_t pageSize() noexcept;
} // namespace base::os
