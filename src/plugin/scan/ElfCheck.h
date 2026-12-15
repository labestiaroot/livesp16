// The scanner's first look at a plug-in binary (plan §10.2), before any probe loads it: an ELF shared object for
// the host's architecture and float ABI that exports clap_entry; on the unit also the SP-16's ABI rules (no glibc
// symbol version newer than 2.13, no dynamic libstdc++ / libgcc_s, clap_entry exported and no forbidden host
// interposition symbols). Reads the file only; nothing is loaded or run.
#pragma once

#include "base/Result.h"

#include <cstdint>
#include <string>
#include <vector>

namespace plugin::scan
{
struct ElfInfo
{
    int bits = 0;                // 32 / 64
    bool littleEndian = true;
    std::uint16_t machine = 0;   // e_machine
    std::uint32_t flags = 0;     // e_flags (ARM: the float ABI)
    bool sharedObject = false;   // ET_DYN
    std::vector<std::string> exports; // defined, default-visibility global / weak dynamic symbols
    std::vector<std::string> needed;  // DT_NEEDED libraries
    int glibcMajor = 0, glibcMinor = 0; // the newest GLIBC_x.y symbol version needed (0.0 = none)

    bool exportsSymbol(const std::string& name) const;
    bool armHardFloat() const noexcept;
    std::string describe() const; // "64-bit x86-64", "32-bit ARM (soft-float)", ...
};

struct AbiPolicy
{
#if defined(APP_PLATFORM_imx6)
    bool unit = true; // the SP-16's rules on top of the architecture match
#else
    bool unit = false; // the SP-16's rules on top of the architecture match
#endif
    int maxGlibcMajor = 2, maxGlibcMinor = 13;
};

base::Result<ElfInfo> readElf(const std::string& path);
// The host's own executable, read once (the architecture plug-ins must match).
const ElfInfo* hostElf();
// Ok, or the reason the binary cannot be used by this host (user-facing).
base::Result<void> checkCompatible(const ElfInfo& plugin, const ElfInfo& host, const AbiPolicy& policy);
} // namespace plugin::scan
