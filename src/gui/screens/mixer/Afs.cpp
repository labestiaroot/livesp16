#include "gui/screens/mixer/Afs.h"

#include <array>
#include <cmath>
#include <cstdio>

namespace gui::screens
{
namespace
{
using Kind = ColumnSpec::Kind;

constexpr std::string_view kOffOn[] = {"OFF", "ON"};
constexpr std::string_view kInsertTrack[] = {"MASTER",   "TRACK 1",  "TRACK 2",  "TRACK 3",  "TRACK 4",  "TRACK 5",
                                             "TRACK 6",  "TRACK 7",  "TRACK 8",  "TRACK 9",  "TRACK 10", "TRACK 11",
                                             "TRACK 12", "TRACK 13", "TRACK 14", "TRACK 15", "TRACK 16"};
constexpr std::string_view kInsertOrder[] = {"PRE FX", "POST FX"};
constexpr std::string_view kProcessor[] = {"EXTERNAL"}; // the analog filter itself (send / return); no digital model
constexpr std::string_view kSlope[] = {"24 dB", "12 dB"};

int put(char* buf, int n, const char* text) noexcept
{
    return std::snprintf(buf, static_cast<std::size_t>(n > 0 ? n : 0), "%s", text);
}
int formatLabels(const void* ctx, float v, char* buf, int n) noexcept
{
    const auto& labels = *static_cast<const std::span<const std::string_view>*>(ctx);
    const long k = std::lround(v);
    if (k < 0 || k >= static_cast<long>(labels.size()))
        return put(buf, n, "");
    const auto l = labels[static_cast<std::size_t>(k)];
    return std::snprintf(buf, static_cast<std::size_t>(n > 0 ? n : 0), "%.*s", static_cast<int>(l.size()), l.data());
}
int formatInt(const void*, float v, char* buf, int n) noexcept
{
    return std::snprintf(buf, static_cast<std::size_t>(n > 0 ? n : 0), "%ld", std::lround(v));
}
int formatHz(double hz, char* buf, int n) noexcept
{
    if (hz >= 1000.0)
        return std::snprintf(buf, static_cast<std::size_t>(n > 0 ? n : 0), "%.*f kHz", hz >= 10000.0 ? 1 : 2,
                             hz / 1000.0);
    return std::snprintf(buf, static_cast<std::size_t>(n > 0 ? n : 0), "%.0f Hz", hz);
}
int formatLpCutoff(const void*, float v, char* buf, int n) noexcept // 20 · 1000^(i/1023): 20 Hz … 20 kHz
{
    return formatHz(20.0 * std::pow(1000.0, static_cast<double>(std::lround(v)) / 1023.0), buf, n);
}
int formatHpCutoff(const void*, float v, char* buf, int n) noexcept // 0 = OFF, 1…1023 → 20 Hz … 2 kHz
{
    const long i = std::lround(v);
    if (i <= 0)
        return put(buf, n, "OFF");
    return formatHz(20.0 * std::pow(100.0, static_cast<double>(i - 1) / 1022.0), buf, n);
}
int formatPercent1023(const void*, float v, char* buf, int n) noexcept
{
    return std::snprintf(buf, static_cast<std::size_t>(n > 0 ? n : 0), "%ld %%",
                         std::lround(static_cast<double>(std::lround(v)) * 100.0 / 1023.0));
}
int formatSignedPercent(const void*, float v, char* buf, int n) noexcept
{
    const long p = std::lround(v);
    return p == 0 ? put(buf, n, "0 %") : std::snprintf(buf, static_cast<std::size_t>(n > 0 ? n : 0), "%+ld %%", p);
}
int formatDecay(const void*, float v, char* buf, int n) noexcept // 10 · 400^(i/127) ms
{
    const double ms = 10.0 * std::pow(400.0, static_cast<double>(std::lround(v)) / 127.0);
    if (ms >= 1000.0)
        return std::snprintf(buf, static_cast<std::size_t>(n > 0 ? n : 0), "%.2f s", ms / 1000.0);
    return std::snprintf(buf, static_cast<std::size_t>(n > 0 ? n : 0), "%.0f ms", ms);
}
int formatLatency(const void*, float v, char* buf, int n) noexcept
{
    const long i = std::lround(v);
    if (i < 0)
        return put(buf, n, "FAILED");
    if (i == 0)
        return put(buf, n, "--");
    return std::snprintf(buf, static_cast<std::size_t>(n > 0 ? n : 0), "%ld smp", i);
}

struct Labels
{
    std::span<const std::string_view> offOn {kOffOn}, insertTrack {kInsertTrack}, insertOrder {kInsertOrder},
        processor {kProcessor}, slope {kSlope};
};
constexpr Labels kLabels {};

constexpr ColumnSpec enumColumn(std::string_view label, const std::span<const std::string_view>& labels,
                                Kind kind = Kind::Enum) noexcept
{
    ColumnSpec c;
    c.label = label;
    c.kind = kind;
    c.minValue = 0;
    c.maxValue = static_cast<float>(labels.size() - 1);
    c.format = &formatLabels;
    c.ctx = &labels;
    return c;
}
constexpr ColumnSpec intColumn(std::string_view label, float lo, float hi, float coarse,
                               int (*format)(const void*, float, char*, int) noexcept, bool bipolar = false) noexcept
{
    ColumnSpec c;
    c.label = label;
    c.kind = Kind::Integer;
    c.minValue = lo;
    c.maxValue = hi;
    c.coarseStep = coarse;
    c.fineStep = 1;
    c.bipolar = bipolar;
    c.format = format;
    return c;
}

const AfsParam kParams[] = {
    {"afs.active", enumColumn("ACTIVE", kLabels.offOn, Kind::Bool), 0, kOffOn},
    {"afs.insertTrack", enumColumn("INSERT TRACK", kLabels.insertTrack), 0, kInsertTrack},
    {"afs.insertOrder", enumColumn("INSERT ORDER", kLabels.insertOrder), 0, kInsertOrder},
    {"afs.processor", enumColumn("PROCESSOR", kLabels.processor), 0, kProcessor},
    {"afs.loop", enumColumn("LOOP", kLabels.offOn, Kind::Bool), 0, kOffOn}, // read only: send and return present
    {"afs.drive", intColumn("DRIVE", 0, 1023, 8, &formatInt), 0, {}},
    {"afs.lpCutoff", intColumn("LP CUTOFF", 0, 1023, 8, &formatLpCutoff), 1023, {}},
    {"afs.resonance", intColumn("RESONANCE", 0, 1023, 8, &formatPercent1023), 0, {}},
    {"afs.hpCutoff", intColumn("HP CUTOFF", 0, 1023, 8, &formatHpCutoff), 0, {}},
    {"afs.slope", enumColumn("SLOPE", kLabels.slope), 0, kSlope},
    {"afs.envAmount", intColumn("ENV AMOUNT", -100, 100, 1, &formatSignedPercent, true), 0, {}},
    {"afs.envDecay", intColumn("ENV DECAY", 0, 127, 1, &formatDecay), 64, {}},
    {"afs.lfoAmount", intColumn("LFO AMOUNT", -100, 100, 1, &formatSignedPercent, true), 0, {}},
    {"afs.ping", intColumn("MEASURE LATENCY", 0, 65535, 1, &formatInt), 0, {}},
    {"afs.latency", intColumn("LOOP LATENCY", -1, 4096, 1, &formatLatency), 0, {}},
};
} // namespace

std::span<const AfsParam> afsParams() noexcept
{
    return kParams;
}

const AfsParam* afsParam(std::string_view key) noexcept
{
    for (const auto& p : kParams)
        if (p.key == key)
            return &p;
    return nullptr;
}
} // namespace gui::screens
