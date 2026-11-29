// The CLAP probe process (plan §10.2): `freesp16 --clap-probe <binary> <result file>` loads one plug-in binary,
// creates and inits each plug-in it declares, reads its ports, and writes what it found to the result file. It
// runs in a child process (plugin/scan/Scanner) so a binary that crashes or hangs while loading takes only the probe
// down. The result file is a line format shared with the scanner's cache (ScanFormat).
#pragma once

#include "plugin/clap/Instance.h"

#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace plugin::scan
{
inline constexpr const char* kProbeFlag = "--clap-probe";

struct ScannedPlugin
{
    clap::PluginInfo info;
    std::uint32_t inChannels = 0, outChannels = 0; // the main ports
    bool notes = false;                            // takes notes (CLAP or MIDI)
    std::string problem;                           // why it cannot be used (empty = usable)
    bool usable() const noexcept { return problem.empty(); }
};

// The probe's work in this process (also usable in tests): every plug-in of the binary, or an error.
base::Result<std::vector<ScannedPlugin>> probeBinary(const std::string& path);

// The probe process's main: args = {<binary>, <result file>}. Exit 0 = result written (it may hold an error line).
int probeMain(std::span<const char* const> args);

// The result / cache line format: tab-separated fields, with \t, \n and \\ escaped.
std::string escapeField(const std::string& s);
std::string unescapeField(const std::string& s);
std::vector<std::string> splitFields(const std::string& line);
std::string pluginLine(const ScannedPlugin& p);
bool parsePluginLine(const std::vector<std::string>& fields, ScannedPlugin& out);
} // namespace plugin::scan
