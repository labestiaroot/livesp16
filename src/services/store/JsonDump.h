// Canonical JSON of the model (plan §11.1 `sixteen-dump`): member names from model/fields.def, members in table order,
// shortest round-trip numbers, two-space indent. Sparse by default (only what differs from the defaults, the same rule
// as the native format), full on request. For debugging and golden tests; never read back.
#pragma once

#include "model/Reflect.h"

#include <string>

namespace services::store
{
struct DumpOptions
{
    bool full = false; // every member, defaults included
};

std::string dumpJson(const model::Project& project, DumpOptions options = {});
std::string dumpJson(const model::Scene& scene, DumpOptions options = {});
std::string dumpJson(const model::Track& track, DumpOptions options = {});
} // namespace services::store
