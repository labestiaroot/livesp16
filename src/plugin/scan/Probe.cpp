#include "plugin/scan/Probe.h"

#include "plugin/clap/DsoRegistry.h"

#include "base/os/File.h"

#include <clap/ext/audio-ports.h>
#include <clap/ext/note-ports.h>
#include <clap/factory/plugin-factory.h>

#include <algorithm>
#include <cstdlib>

namespace plugin::scan
{
namespace
{
std::string joined(const std::vector<std::string>& v, char sep)
{
    std::string s;
    for (const auto& x : v)
    {
        if (! s.empty())
            s += sep;
        s += x;
    }
    return s;
}
std::vector<std::string> split(const std::string& s, char sep)
{
    std::vector<std::string> out;
    std::string cur;
    for (char c : s)
        if (c == sep)
        {
            out.push_back(cur);
            cur.clear();
        }
        else
            cur += c;
    if (! cur.empty())
        out.push_back(cur);
    return out;
}
} // namespace

std::string escapeField(const std::string& s)
{
    std::string o;
    for (char c : s)
        switch (c)
        {
            case '\t': o += "\\t"; break;
            case '\n': o += "\\n"; break;
            case '\r': break;
            case '\\': o += "\\\\"; break;
            default: o += c;
        }
    return o;
}

std::string unescapeField(const std::string& s)
{
    std::string o;
    for (std::size_t i = 0; i < s.size(); ++i)
    {
        if (s[i] != '\\' || i + 1 == s.size())
        {
            o += s[i];
            continue;
        }
        const char n = s[++i];
        o += n == 't' ? '\t' : n == 'n' ? '\n' : n;
    }
    return o;
}

std::vector<std::string> splitFields(const std::string& line)
{
    std::vector<std::string> f;
    std::string cur;
    for (char c : line)
        if (c == '\t')
        {
            f.push_back(unescapeField(cur));
            cur.clear();
        }
        else
            cur += c;
    f.push_back(unescapeField(cur));
    return f;
}

// plugin <id> <name> <vendor> <version> <description> <features ;> <in> <out> <notes> <instrument> <effect> <problem>
std::string pluginLine(const ScannedPlugin& p)
{
    const auto& i = p.info;
    std::string s = "plugin";
    for (const std::string& f : {i.id, i.name, i.vendor, i.version, i.description, joined(i.features, ';'),
                                 std::to_string(p.inChannels), std::to_string(p.outChannels),
                                 std::string(p.notes ? "1" : "0"), std::string(i.instrument ? "1" : "0"),
                                 std::string(i.effect ? "1" : "0"), p.problem})
        s += '\t' + escapeField(f);
    return s;
}

bool parsePluginLine(const std::vector<std::string>& f, ScannedPlugin& p)
{
    enum Field : std::size_t { Kind, Id, Name, Vendor, Version, Description, Features, In, Out, Notes, Instr, Fx,
                               Problem, kFields };
    if (f.size() != kFields || f[Kind] != "plugin")
        return false;
    p = {};
    p.info.id = f[Id];
    p.info.name = f[Name];
    p.info.vendor = f[Vendor];
    p.info.version = f[Version];
    p.info.description = f[Description];
    p.info.features = split(f[Features], ';');
    p.inChannels = static_cast<std::uint32_t>(std::strtoul(f[In].c_str(), nullptr, 10));
    p.outChannels = static_cast<std::uint32_t>(std::strtoul(f[Out].c_str(), nullptr, 10));
    p.notes = f[Notes] == "1";
    p.info.instrument = f[Instr] == "1";
    p.info.effect = f[Fx] == "1";
    p.problem = f[Problem];
    return ! p.info.id.empty();
}

base::Result<std::vector<ScannedPlugin>> probeBinary(const std::string& path)
{
    using R = base::Result<std::vector<ScannedPlugin>>;
    clap::DsoRegistry reg;
    auto dso = reg.acquire(path);
    if (! dso)
        return R::failure(dso.error().message, dso.error().detail);
    std::vector<std::string> ids;
    reg.withFactoryLock([&] {
        const auto* f = dso.value()->pluginFactory();
        if (f == nullptr || f->get_plugin_count == nullptr || f->get_plugin_descriptor == nullptr)
            return;
        constexpr std::uint32_t kMaxPluginsPerDso = 256;
        const std::uint32_t n = std::min(f->get_plugin_count(f), kMaxPluginsPerDso);
        for (std::uint32_t k = 0; k < n; ++k)
            if (const auto* d = f->get_plugin_descriptor(f, k); d != nullptr && d->id != nullptr)
                ids.emplace_back(d->id);
    });
    std::vector<ScannedPlugin> out;
    for (const auto& id : ids)
    {
        ScannedPlugin sp;
        sp.info.id = id;
        // Instrument role: any plug-in with a usable main output is created; its ports say what else it can be.
        auto inst = clap::Instance::create(reg, path, id, clap::Role::Instrument);
        if (! inst)
        {
            sp.problem = inst.error().message;
            out.push_back(std::move(sp));
            continue;
        }
        const auto& i = *inst.value();
        sp.info = i.info();
        // The instrument role ignores inputs: the effect's main input is the first mono / stereo one.
        const bool hasPorts = i.extension(CLAP_EXT_AUDIO_PORTS) != nullptr;
        for (std::uint32_t c : i.ports().inputs)
            if (sp.inChannels == 0 && c >= 1 && c <= 2)
                sp.inChannels = c;
        if (! hasPorts && ! i.info().effect)
            sp.inChannels = 0; // no port metadata: only a declared effect gets the track's audio
        sp.outChannels = i.ports().outChannels;
        // Without note-ports the instance still sends CLAP notes to an instrument; trust the features then.
        const bool hasNotePorts = i.extension(CLAP_EXT_NOTE_PORTS) != nullptr;
        sp.notes = hasNotePorts ? i.noteDialect() != clap::NoteDialect::None : i.info().instrument;
        sp.info.instrument = sp.outChannels > 0 && sp.notes;
        sp.info.effect = sp.inChannels > 0 && sp.outChannels > 0;
        if (! sp.info.instrument && ! sp.info.effect)
            sp.problem = "Neither an instrument nor an audio effect";
        out.push_back(std::move(sp));
    }
    return out;
}

int probeMain(std::span<const char* const> args)
{
    if (args.size() != 2)
        return 2;
    std::string text = "sp16-clap-probe\t1\n";
    auto r = probeBinary(args[0]);
    if (! r)
        text += "error\t" + escapeField(r.error().message) + "\t" + escapeField(r.error().detail) + "\n";
    else
        for (const auto& p : r.value())
            text += pluginLine(p) + "\n";
    text += "end\n";
    const auto* b = reinterpret_cast<const std::byte*>(text.data());
    return base::os::writeFileSynced(args[1], {b, text.size()}) ? 0 : 3;
}
} // namespace plugin::scan
