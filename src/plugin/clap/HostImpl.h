// The clap_host_t of an instance (HostImpl.cpp holds the callbacks and the host extensions).
#pragma once

#include <clap/host.h>

namespace plugin::clap
{
class Instance;
struct HostInfo;

// Fills `host` for `owner` (host_data = owner; the strings point into `info`, which must outlive the host).
void initHost(clap_host_t& host, Instance& owner, const HostInfo& info) noexcept;
} // namespace plugin::clap
