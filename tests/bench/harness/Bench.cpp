// Bench harness: clock, registry, statistics, the report line and main (see Bench.h).
#include "bench/harness/Bench.h"

#include "base/os/Fpu.h"
#include "base/os/Time.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <system_error>

namespace bench
{
namespace
{
constexpr int kMaxEntries = 512;
std::array<Entry, kMaxEntries>& table() noexcept
{
    static std::array<Entry, kMaxEntries> entries {};
    return entries;
}
int entries = 0;
int mode = 1;
std::string folder; // rt-ok: bench tool
int overCount = 0;

void writeJson(const Result& r)
{
    if (folder.empty())
        return;
    const std::string path = folder + "/" + r.name + ".json";
    if (std::FILE* f = std::fopen(path.c_str(), "w"))
    {
        std::fprintf(f,
                     "{\"name\":\"%s\",\"budget\":%.0f,\"median\":%.1f,\"p95\":%.1f,\"min\":%.1f,\"batch\":%llu,"
                     "\"samples\":%d}\n",
                     r.name, r.budgetCycles, r.medianCycles, r.p95Cycles, r.minCycles,
                     static_cast<unsigned long long>(r.batch), r.samples);
        std::fclose(f);
    }
}
} // namespace

std::uint64_t nowNs() noexcept { return static_cast<std::uint64_t>(base::os::monotonicNs()); }

Registrar::Registrar(const char* name, double budgetCycles, BenchFn fn) noexcept
{
    if (entries >= kMaxEntries)
    {
        std::fprintf(stderr, "bench: registry full (%s)\n", name);
        std::abort();
    }
    table()[static_cast<std::size_t>(entries++)] = Entry {name, budgetCycles, fn};
}

Result State::result(const char* name, double budgetCycles) noexcept
{
    Result r;
    r.name = name;
    r.budgetCycles = budgetCycles;
    r.ran = count_ > 0;
    if (! r.ran)
        return r;
    auto* first = samples_.data();
    std::sort(first, first + count_);
    r.minCycles = first[0];
    r.medianCycles = first[count_ / 2];
    r.p95Cycles = first[std::min(count_ - 1, (count_ * 95 + 99) / 100 - 1)];
    r.batch = batch_;
    r.samples = count_;
    return r;
}

State makeState() noexcept { return mode == 0 ? State(10000.0, 3, 0.05) : State(); }

void record(const Result& r)
{
    if (! r.ran)
    {
        std::printf("BENCH %s budget=%.0f did not run\n", r.name, r.budgetCycles);
        ++overCount;
        return;
    }
    const double pct = r.budgetCycles > 0 ? 100.0 * r.medianCycles / r.budgetCycles : 0.0;
    std::printf("BENCH %s budget=%.0f measured=%.0f (%.0f%% of budget) p95=%.0f min=%.0f batch=%llu samples=%d %s\n",
                r.name, r.budgetCycles, r.medianCycles, pct, r.p95Cycles, r.minCycles,
                static_cast<unsigned long long>(r.batch), r.samples, r.over() ? "OVER" : "OK");
    std::fflush(stdout);
    writeJson(r);
    if (r.over())
        ++overCount;
}
} // namespace bench

namespace
{
bool matches(const char* filter, const char* name)
{
    if (filter == nullptr || *filter == '\0')
        return true;
    const std::size_t n = std::strlen(filter);
    if (filter[n - 1] == '*')
        return std::strncmp(name, filter, n - 1) == 0;
    return std::strcmp(filter, name) == 0;
}
} // namespace

int main(int argc, char** argv)
{
    bench::mode = argc > 1 ? std::atoi(argv[1]) : 1;
    bench::folder = argc > 2 ? argv[2] : "";
    if (! bench::folder.empty())
    {
        std::error_code ec;
        std::filesystem::create_directories(bench::folder, ec); // rt-ok: bench tool
    }
    const char* filter = argc > 3 ? argv[3] : nullptr;
    base::os::setDenormalsFlushToZero(true); // the audio thread runs with FTZ; so do the benches
    for (int i = 0; i < bench::entries; ++i)
    {
        const auto& e = bench::table()[static_cast<std::size_t>(i)];
        if (! matches(filter, e.name))
            continue;
        bench::State st = bench::makeState();
        e.fn(st);
        bench::record(st.result(e.name, e.budgetCycles));
    }
    if (bench::overCount != 0)
        std::printf("BENCH %d over budget%s\n", bench::overCount, bench::mode == 2 ? "" : " (not enforced in this mode)");
    return bench::mode == 2 && bench::overCount != 0 ? 1 : 0;
}
