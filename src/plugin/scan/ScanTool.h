// `freesp16 --clap-scan [dir...]`: scans the CLAP search path (or the given folders) the way the plug-in picker
// does — ELF check, probe process, cache in <cache dir>/freesp16/clap-cache.txt — and prints what it found, the
// blocklisted binaries with their reasons included. For desktop users and bring-up; not used by the app's UI.
#pragma once

#include <span>

namespace plugin::scan
{
inline constexpr const char* kScanFlag = "--clap-scan";
int scanMain(std::span<const char* const> args);
} // namespace plugin::scan
