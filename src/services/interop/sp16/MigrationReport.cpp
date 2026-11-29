#include "services/interop/sp16/MigrationReport.h"

#include <cstdio>
#include <unordered_map>

namespace services::interop::sp16
{
std::string_view toString(Severity s) noexcept
{
    switch (s)
    {
        case Severity::Info: return "info";
        case Severity::Approx: return "approx";
        case Severity::Lost: return "lost";
    }
    return "info";
}

std::string_view toString(Evidence e) noexcept
{
    switch (e)
    {
        case Evidence::Firmware: return "firmware";
        case Evidence::Observed: return "observed";
        case Evidence::Documented: return "documented";
        case Evidence::Assumed: return "assumed";
    }
    return "documented";
}

int MigrationReport::count(Severity s) const noexcept
{
    int n = 0;
    for (const auto& i : items_)
        n += i.severity == s ? 1 : 0;
    return n;
}

namespace
{
std::string thousands(int n)
{
    auto s = std::to_string(n < 0 ? -n : n);
    for (int k = static_cast<int>(s.size()) - 3; k > 0; k -= 3)
        s.insert(static_cast<std::size_t>(k), ",");
    return n < 0 ? "-" + s : s;
}

std::string plural(int n, const char* one, const char* many) { return thousands(n) + " " + (n == 1 ? one : many); }

void jsonString(std::string& out, std::string_view s)
{
    out += '"';
    for (const char c : s)
    {
        const auto u = static_cast<unsigned char>(c);
        if (c == '"' || c == '\\')
        {
            out += '\\';
            out += c;
        }
        else if (c == '\n')
            out += "\\n";
        else if (c == '\t')
            out += "\\t";
        else if (u < 0x20)
        {
            char e[8];
            std::snprintf(e, sizeof e, "\\u%04x", u);
            out += e;
        }
        else
            out += c;
    }
    out += '"';
}
} // namespace

std::string MigrationReport::headline() const
{
    const auto& c = counts;
    std::string s = (exported ? "Exported " : "Imported ") + plural(c.scenes, "scene", "scenes") + ", " + plural(c.tracks, "track", "tracks");
    if (c.midiTracks + c.as1Tracks > 0)
        s += " (" + thousands(c.midiTracks) + " MIDI, " + thousands(c.as1Tracks) + " AS-1)";
    s += ", " + plural(c.notes, "note", "notes") + ", " + plural(c.locks, "lock", "locks");
    if (c.samples > 0)
        s += ", " + plural(c.samples, "sample", "samples") +
             (c.samplesMissing > 0 ? " (" + thousands(c.samplesMissing) + " missing)" : std::string());
    const int approx = count(Severity::Approx), lost = count(Severity::Lost);
    if (approx + lost + c.droppedLocks == 0)
        return s + ".";
    s += ";";
    std::string sep = " ";
    if (approx > 0)
    {
        s += sep + plural(approx, "value", "values") + " approximated";
        sep = ", ";
    }
    if (lost > 0)
    {
        s += sep + plural(lost, "value", "values") + " lost";
        sep = ", ";
    }
    if (c.droppedLocks > 0)
        s += sep + plural(c.droppedLocks, "lock", "locks") + " dropped";
    return s + ".";
}

namespace
{
// "Scene 3 › Track 15 › PatternData 2.x" → "Scene * › Track * › PatternData 2.x": only the unit-style prefixes.
std::string pathPattern(std::string_view path)
{
    std::string out;
    out.reserve(path.size());
    std::size_t i = 0;
    while (i < path.size())
    {
        bool replaced = false;
        for (const std::string_view unit : {"Scene ", "Track ", "Pattern "})
            if (path.substr(i, unit.size()) == unit && (i == 0 || path.substr(i - 1, 1) == " "))
            {
                std::size_t j = i + unit.size();
                while (j < path.size() && path[j] >= '0' && path[j] <= '9')
                    ++j;
                if (j > i + unit.size())
                {
                    out += unit;
                    out += '*';
                    i = j;
                    replaced = true;
                }
                break;
            }
        if (! replaced)
            out += path[i++];
    }
    return out;
}
} // namespace

std::vector<MigrationGroup> MigrationReport::groups() const
{
    std::vector<MigrationGroup> out;
    std::unordered_map<std::string, std::size_t> index;
    for (const auto& i : items_)
    {
        auto pattern = pathPattern(i.path);
        std::string key = std::string(toString(i.severity)) + '\x1f' + pattern + '\x1f' + i.stockValue + '\x1f' +
                          i.mappedValue + '\x1f' + i.rule + '\x1f' + std::string(toString(i.evidence));
        if (const auto it = index.find(key); it != index.end())
        {
            ++out[it->second].count;
            continue;
        }
        index.emplace(std::move(key), out.size());
        out.push_back({i, std::move(pattern), 1});
    }
    for (auto& g : out)
        if (g.count == 1)
            g.pathPattern = g.first.path;
    return out;
}

std::string MigrationReport::toText() const
{
    std::string out = headline() + "\n";
    for (const auto& g : groups())
    {
        const auto& i = g.first;
        out += std::string(toString(i.severity)) + "  " + g.pathPattern + ": " + i.stockValue;
        if (! i.mappedValue.empty())
            out += " → " + i.mappedValue;
        out += " (" + i.rule + "; " + std::string(toString(i.evidence)) + ")";
        if (g.count > 1)
            out += " ×" + thousands(g.count);
        out += "\n";
    }
    return out;
}

std::string MigrationReport::toJson() const
{
    const auto& c = counts;
    std::string out = "{\n  \"direction\": ";
    out += exported ? "\"export\"" : "\"import\"";
    out += ",\n  \"headline\": ";
    jsonString(out, headline());
    char buf[512];
    std::snprintf(buf, sizeof buf,
                  ",\n  \"counts\": {\"scenes\": %d, \"tracks\": %d, \"sampleTracks\": %d, \"midiTracks\": %d, "
                  "\"as1Tracks\": %d, \"thruTracks\": %d, \"patterns\": %d, \"steps\": %d, \"notes\": %d, \"locks\": %d, "
                  "\"droppedLocks\": %d, \"samples\": %d, \"samplesMissing\": %d},\n  \"items\": [",
                  c.scenes, c.tracks, c.sampleTracks, c.midiTracks, c.as1Tracks, c.thruTracks, c.patterns, c.steps, c.notes,
                  c.locks, c.droppedLocks, c.samples, c.samplesMissing);
    out += buf;
    bool first = true;
    for (const auto& i : items_)
    {
        out += first ? "\n    {\"severity\": " : ",\n    {\"severity\": ";
        first = false;
        jsonString(out, toString(i.severity));
        out += ", \"path\": ";
        jsonString(out, i.path);
        out += ", \"stock\": ";
        jsonString(out, i.stockValue);
        out += ", \"mapped\": ";
        jsonString(out, i.mappedValue);
        out += ", \"rule\": ";
        jsonString(out, i.rule);
        out += ", \"evidence\": ";
        jsonString(out, toString(i.evidence));
        out += "}";
    }
    out += first ? "]\n}\n" : "\n  ]\n}\n";
    return out;
}

std::string scenePath(int scene0) { return "Scene " + std::to_string(scene0 + 1); }
std::string trackPath(int scene0, int track0)
{
    return scenePath(scene0) + " › Track " + std::to_string(track0 + 1);
}
} // namespace services::interop::sp16
