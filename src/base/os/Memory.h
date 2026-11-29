// Keeping real-time memory resident: no page fault may happen on the audio path.
#pragma once

#include <cstddef>

namespace base::os
{
// Locks all current and future pages (mlockall). False when refused (RLIMIT_MEMLOCK); then lock() the arenas.
bool lockAllMemory() noexcept;
// Locks current pages only (mlockall(MCL_CURRENT)), avoiding MCL_FUTURE conflicts with DMA/GPU mmap drivers.
bool lockCurrentMemory() noexcept;
bool lockMemory(const void* address, std::size_t bytes) noexcept;
// Touches every page of [address, address + bytes) so it is mapped now.
void prefault(void* address, std::size_t bytes) noexcept;
// Touches `bytes` of the calling thread's stack (call at thread start).
void prefaultStack(std::size_t bytes) noexcept;
std::size_t pageSize() noexcept;
} // namespace base::os
