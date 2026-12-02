// The state of a plug-in without clap.state (sp16plugins 7.2, PR #16's "params-v1"): its writable parameters, kept by
// the host. The text `params-v1:` and a JSON array of [id, value], one pair per writable parameter in the plug-in's
// order:
//   params-v1:[[10, 0.5], [13, 2.0], [16, 0.10000000000000001]]
// Written as PR #16 wrote it (JUCE's one-line JSON with at most 17 decimals), so a state saved by either host is the
// same bytes, except where that spelling has more than 17 significant digits or would not read back as the same double:
// those values take printf's %.17g (whatever the locale), as 7.2 asks. Non-finite values are left out (PR #16 wrote
// null, which it could not read back). Reading takes any JSON whitespace and number form; a pair that is not two JSON
// numbers, or any other malformed text, refuses the whole state. Ids are named by their spelling: `1.0` names id 1; a
// fractional id (`1.5`) or one outside CLAP's valid range (0 to 4294967294) is skipped. A value beyond a double's range
// reads as an infinity (or a zero), for the host to clamp to the parameter's range.
#pragma once

#include <clap/id.h>

#include <cstddef>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace plugin::clap
{
inline constexpr std::string_view kParamsStatePrefix = "params-v1:";

struct ParamValue
{
    clap_id id;
    double value;
};

std::string encodeParamsState(std::span<const ParamValue> values);
bool isParamsState(std::span<const std::byte> bytes) noexcept; // starts with the prefix
// The pairs of a params-v1 text in order, the skipped ids left out. False (out cleared) when it is not one or is
// malformed.
bool decodeParamsState(std::string_view text, std::vector<ParamValue>& out);
} // namespace plugin::clap
