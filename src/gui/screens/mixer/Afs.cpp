#include "gui/screens/mixer/Afs.h"

#include "base/Limits.h"
#include "gui/core/UiState.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <string>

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
constexpr std::string_view kTargetKind[] = {"MASTER", "RACK", "TRACK"};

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
int formatRackOneBased(const void*, float v, char* buf, int n) noexcept
{
    const int r0 = std::clamp(static_cast<int>(std::lround(v)), 0, base::kRacks - 1);
    return std::snprintf(buf, static_cast<std::size_t>(n > 0 ? n : 0), "R%02d", r0 + 1);
}

struct Labels
{
    std::span<const std::string_view> offOn{kOffOn}, insertTrack{kInsertTrack}, insertOrder{kInsertOrder},
        processor{kProcessor}, slope{kSlope}, targetKind{kTargetKind};
};
constexpr Labels kLabels{};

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
    {"afs.targetKind", enumColumn("TARGET KIND", kLabels.targetKind), 0, kTargetKind},
    {"afs.targetRack",
     intColumn("TARGET RACK", 0, static_cast<float>(base::kRacks - 1), 1, &formatRackOneBased),
     0,
     {}},
};

void currentAfsOwner(ScreenHost* host, int& outKind, int& outRack, int& outTrack) noexcept
{
    outTrack = std::clamp(static_cast<int>(std::lround(afsValue(host, "afs.insertTrack"))), 0, base::kTracks);
    outKind = std::clamp(static_cast<int>(std::lround(afsValue(host, "afs.targetKind"))), 0, 2);
    outRack = std::clamp(static_cast<int>(std::lround(afsValue(host, "afs.targetRack"))), 0, base::kRacks - 1);
    if (host != nullptr && host->values().spec("afs.targetKind") == nullptr && outTrack > 0)
    {
        outKind = 2;
        outRack = host->state().activeScene();
    }
}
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

std::string_view formatAfsTarget(int targetKind, int targetRack, int insertTrack1Based, char* buf, int size) noexcept
{
    if (buf == nullptr || size <= 0)
        return {};
    const int kind = std::clamp(targetKind, 0, 2);
    const int r1 = std::clamp(targetRack, 0, base::kRacks - 1) + 1;
    const int t1 = std::clamp(insertTrack1Based, 0, base::kTracks);
    int n = 0;
    if (kind == 1)
        n = std::snprintf(buf, static_cast<std::size_t>(size), "R%02d", r1);
    else if (kind == 2 && t1 >= 1)
        n = std::snprintf(buf, static_cast<std::size_t>(size), "R%02d>T%02d", r1, t1);
    else if (kind == 2)
        n = std::snprintf(buf, static_cast<std::size_t>(size), "R%02d", r1);
    else
        n = std::snprintf(buf, static_cast<std::size_t>(size), "Master");
    return n > 0 ? std::string_view(buf, static_cast<std::size_t>(std::min(n, size - 1))) : std::string_view{};
}

std::string_view formatAfsOwner(ScreenHost* host, char* buf, int size) noexcept
{
    int kind = 0, rack = 0, track = 0;
    currentAfsOwner(host, kind, rack, track);
    return formatAfsTarget(kind, rack, track, buf, size);
}

bool afsOwnerDiffers(ScreenHost* host, int targetKind, int targetRack, int insertTrack1Based) noexcept
{
    if (host == nullptr || afsValue(host, "afs.active") < 0.5f)
        return false;
    int curKind = 0, curRack = 0, curTrack = 0;
    currentAfsOwner(host, curKind, curRack, curTrack);
    const int kind = std::clamp(targetKind, 0, 2);
    const int rack = std::clamp(targetRack, 0, base::kRacks - 1);
    const int track = kind == 2 ? std::clamp(insertTrack1Based, 1, base::kTracks) : 0;
    if (curKind != kind)
        return true;
    if (kind == 0)
        return false;
    if (curRack != rack)
        return true;
    return kind == 2 && curTrack != track;
}

void applyAfsOwner(ScreenHost* host, int targetKind, int targetRack, int insertTrack1Based)
{
    if (host == nullptr)
        return;
    const int kind = std::clamp(targetKind, 0, 2);
    const int rack = std::clamp(targetRack, 0, base::kRacks - 1);
    const int track = kind == 2 ? std::clamp(insertTrack1Based, 1, base::kTracks) : 0;
    if (host->values().spec("afs.insertTrack") != nullptr)
        host->values().set("afs.insertTrack", 0, static_cast<float>(track));
    if (host->values().spec("afs.targetRack") != nullptr)
        host->values().set("afs.targetRack", 0, static_cast<float>(rack));
    if (host->values().spec("afs.targetKind") != nullptr)
        host->values().set("afs.targetKind", 0, static_cast<float>(kind));
    if (host->values().spec("afs.active") != nullptr)
        host->values().set("afs.active", 0, 1.0f);
    if (host->values().spec("afs.targetKind") == nullptr)
        host->command({"afs.moveOwner", kind, rack, track});
}

void confirmMoveAfsOwner(ScreenHost* host, int targetKind, int targetRack, int insertTrack1Based,
                         std::function<void()> onMoved)
{
    if (host == nullptr)
        return;
    if (! afsOwnerDiffers(host, targetKind, targetRack, insertTrack1Based))
    {
        applyAfsOwner(host, targetKind, targetRack, insertTrack1Based);
        if (onMoved)
            onMoved();
        return;
    }
    char curBuf[24], nextBuf[24];
    const auto curOwner = formatAfsOwner(host, curBuf, sizeof curBuf);
    const auto nextOwner = formatAfsTarget(targetKind, targetRack, insertTrack1Based, nextBuf, sizeof nextBuf);
    MessageRequest req;
    req.icon = glyph::Kind::Caution;
    req.title = "Prophet-6 AFS in use";
    req.lines = {"Prophet-6 in use by " + std::string(curOwner) + " \xE2\x80\x94 move to " + std::string(nextOwner) +
                 "?"};
    req.buttons = {{"Cancel", ButtonStyle::Plain}, {"Move Here", ButtonStyle::Primary}};
    req.defaultButton = 0;
    req.onResult = [host, targetKind, targetRack, insertTrack1Based, cb = std::move(onMoved)](int button)
    {
        if (button == 1)
        {
            applyAfsOwner(host, targetKind, targetRack, insertTrack1Based);
            if (cb)
                cb();
        }
    };
    host->showMessage(std::move(req));
}

void openAnalogFilterPopup(ScreenHost* host)
{
    if (host == nullptr)
        return;
    static constexpr std::string_view kRows[] = {"afs.insertTrack", "afs.insertOrder", "afs.active",
                                                 "afs.processor",   "afs.drive",       "afs.hpCutoff"};
    SettingRequest req;
    req.title = "ANALOG FILTER SETTING";
    const int kind = std::clamp(static_cast<int>(std::lround(afsValue(host, "afs.targetKind"))), 0, 2);
    const bool master = kind == 0 && static_cast<int>(std::lround(afsValue(host, "afs.insertTrack"))) == 0;
    for (const auto key : kRows)
    {
        const auto* p = afsParam(key);
        if (p == nullptr)
            continue;
        SettingRow row;
        row.label = p->column.label;
        const float v = afsValue(host, key);
        if (! p->labels.empty())
        {
            row.options.assign(p->labels.begin(), p->labels.end());
            row.current = static_cast<int>(std::lround(v - p->column.minValue));
        }
        else
        {
            row.spec = &p->column;
            row.value = v;
        }
        row.disabled = key == std::string_view("afs.insertOrder") && master;
        req.rows.push_back(std::move(row));
    }
    req.onCommit = [host](int row, int option, float value)
    {
        if (row < 0 || row >= static_cast<int>(std::size(kRows)) || host == nullptr)
            return;
        const auto* p = afsParam(kRows[row]);
        if (p == nullptr)
            return;
        const bool numeric = p->labels.empty();
        const float nextVal = numeric ? value : p->column.minValue + static_cast<float>(option);
        if (kRows[row] == std::string_view("afs.insertTrack"))
        {
            const int trk = std::clamp(static_cast<int>(std::lround(nextVal)), 0, base::kTracks);
            const int targetKind = trk == 0 ? 0 : 2;
            const int rack = trk == 0 ? 0 : host->state().activeScene();
            confirmMoveAfsOwner(host, targetKind, rack, trk);
            return;
        }
        host->values().set(kRows[row], 0, nextVal);
        if (kRows[row] == std::string_view("afs.processor"))
            host->open("mixer.afs");
    };
    host->showSetting(std::move(req));
}
} // namespace gui::screens
