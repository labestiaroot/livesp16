#include "plugin/clap/Presets.h"

#include <clap/factory/preset-discovery.h>

#include <algorithm>
#include <filesystem>
#include <system_error>

namespace plugin::clap
{
namespace
{
std::string str(const char* s) { return s != nullptr ? s : ""; }

// One provider's declarations while it runs (the indexer's and the metadata receiver's data).
struct Crawl
{
    std::string pluginId, provider;
    std::vector<PresetLocation> locations;
    std::vector<std::string> extensions; // declared file types ("" = any)
    std::vector<PresetEntry> presets;
    std::vector<std::string>* errors = nullptr;
    bool unnamedOk = true; // a preset that names no plug-in is ours: the file holds this plug-in alone (8.1)
    // the preset being received
    PresetEntry current;
    bool open = false, forUs = true, anyId = false;
    std::uint32_t kind = 0;
    std::string location;

    void finish()
    {
        if (open && (forUs || (! anyId && unnamedOk)))
            presets.push_back(current);
        open = false;
    }
};

Crawl& crawl(const clap_preset_discovery_metadata_receiver_t* r) { return *static_cast<Crawl*>(r->receiver_data); }

clap_preset_discovery_metadata_receiver_t receiver(Crawl& c)
{
    clap_preset_discovery_metadata_receiver_t r {};
    r.receiver_data = &c;
    r.on_error = [](const clap_preset_discovery_metadata_receiver_t* self, std::int32_t, const char* msg) {
        auto& cr = crawl(self);
        if (cr.errors != nullptr)
            cr.errors->push_back(cr.provider + ": " + str(msg));
    };
    r.begin_preset = [](const clap_preset_discovery_metadata_receiver_t* self, const char* name, const char* key) {
        auto& cr = crawl(self);
        cr.finish();
        cr.current = {};
        cr.current.name = str(name);
        cr.current.loadKey = str(key);
        cr.current.kind = cr.kind;
        cr.current.location = cr.location;
        cr.current.provider = cr.provider;
        if (cr.current.name.empty())
            cr.current.name = std::filesystem::path(cr.location).stem().string();
        cr.open = true;
        cr.forUs = false;
        cr.anyId = false;
        return true;
    };
    r.add_plugin_id = [](const clap_preset_discovery_metadata_receiver_t* self, const clap_universal_plugin_id_t* id) {
        auto& cr = crawl(self);
        if (id == nullptr)
            return;
        cr.anyId = true;
        if (str(id->abi) == "clap" && str(id->id) == cr.pluginId)
            cr.forUs = true;
    };
    r.set_soundpack_id = [](const clap_preset_discovery_metadata_receiver_t*, const char*) {};
    r.set_flags = [](const clap_preset_discovery_metadata_receiver_t* self, std::uint32_t flags) {
        crawl(self).current.flags = flags;
    };
    r.add_creator = [](const clap_preset_discovery_metadata_receiver_t* self, const char* who) {
        crawl(self).current.creators.push_back(str(who));
    };
    r.set_description = [](const clap_preset_discovery_metadata_receiver_t* self, const char* d) {
        crawl(self).current.description = str(d);
    };
    r.set_timestamps = [](const clap_preset_discovery_metadata_receiver_t*, clap_timestamp, clap_timestamp) {};
    r.add_feature = [](const clap_preset_discovery_metadata_receiver_t* self, const char* f) {
        crawl(self).current.features.push_back(str(f));
    };
    r.add_extra_info = [](const clap_preset_discovery_metadata_receiver_t*, const char*, const char*) {};
    return r;
}

Crawl& indexerCrawl(const clap_preset_discovery_indexer_t* ix) { return *static_cast<Crawl*>(ix->indexer_data); }

clap_preset_discovery_indexer_t indexer(Crawl& c)
{
    clap_preset_discovery_indexer_t ix {};
    ix.clap_version = CLAP_VERSION;
    ix.name = "freesp16";
    ix.vendor = "freesp16";
    ix.url = "";
    ix.version = "2";
    ix.indexer_data = &c;
    ix.declare_filetype = [](const clap_preset_discovery_indexer_t* self, const clap_preset_discovery_filetype_t* t) {
        if (t == nullptr)
            return false;
        indexerCrawl(self).extensions.push_back(str(t->file_extension));
        return true;
    };
    ix.declare_location = [](const clap_preset_discovery_indexer_t* self, const clap_preset_discovery_location_t* l) {
        if (l == nullptr)
            return false;
        PresetLocation loc;
        loc.name = str(l->name);
        loc.kind = l->kind;
        loc.flags = l->flags;
        loc.location = l->kind == CLAP_PRESET_DISCOVERY_LOCATION_FILE ? str(l->location) : "";
        indexerCrawl(self).locations.push_back(std::move(loc));
        return true;
    };
    ix.declare_soundpack = [](const clap_preset_discovery_indexer_t*, const clap_preset_discovery_soundpack_t*) {
        return true;
    };
    ix.get_extension = [](const clap_preset_discovery_indexer_t*, const char*) -> const void* { return nullptr; };
    return ix;
}

bool wanted(const std::vector<std::string>& exts, const std::filesystem::path& p)
{
    if (exts.empty())
        return true;
    const std::string e = p.extension().string();
    for (const auto& x : exts)
        if (x.empty() || e == "." + x || e == x)
            return true;
    return false;
}

struct ProviderGuard
{
    const clap_preset_discovery_provider_t* p = nullptr;
    ~ProviderGuard()
    {
        if (p != nullptr && p->destroy != nullptr)
            p->destroy(p);
    }
};

void ask(const clap_preset_discovery_provider_t* prov, Crawl& c, std::uint32_t kind, const std::string& location)
{
    if (prov == nullptr || prov->get_metadata == nullptr)
        return;
    c.kind = kind;
    c.location = location;
    const auto r = receiver(c);
    prov->get_metadata(prov, kind, kind == CLAP_PRESET_DISCOVERY_LOCATION_FILE ? location.c_str() : nullptr, &r);
    c.finish();
}
} // namespace

bool PresetEntry::inPlugin() const noexcept
{
    return kind == CLAP_PRESET_DISCOVERY_LOCATION_PLUGIN;
}

const PresetEntry* BundledPresets::findRef(std::string_view ref) const
{
    for (const auto& p : presets_)
        if (presetRef(p) == ref)
            return &p;
    return nullptr;
}

namespace
{
std::string escapeRef(std::string_view s)
{
    std::string out;
    for (const char c : s)
        out += c == '%' ? std::string("%25") : c == '#' ? std::string("%23") : std::string(1, c);
    return out;
}
bool unescapeRef(std::string_view s, std::string& out)
{
    out.clear();
    for (std::size_t i = 0; i < s.size(); ++i)
    {
        if (s[i] != '%')
        {
            out += s[i];
            continue;
        }
        if (s.substr(i, 3) == "%25")
            out += '%';
        else if (s.substr(i, 3) == "%23")
            out += '#';
        else
            return false;
        i += 2;
    }
    return true;
}
constexpr std::string_view kPluginRef = "plugin:", kFileRef = "file:";
} // namespace

std::string presetRef(std::uint32_t kind, const std::string& location, const std::string& loadKey)
{
    if (kind == CLAP_PRESET_DISCOVERY_LOCATION_PLUGIN)
        return std::string(kPluginRef) + escapeRef(loadKey);
    return std::string(kFileRef) + escapeRef(location) + "#" + escapeRef(loadKey);
}

std::string presetRef(const PresetEntry& p)
{
    return presetRef(p.kind, p.location, p.loadKey);
}

bool parsePresetRef(std::string_view ref, std::uint32_t& kind, std::string& location, std::string& loadKey)
{
    location.clear();
    loadKey.clear();
    if (ref.substr(0, kPluginRef.size()) == kPluginRef)
    {
        kind = CLAP_PRESET_DISCOVERY_LOCATION_PLUGIN;
        return unescapeRef(ref.substr(kPluginRef.size()), loadKey);
    }
    if (ref.substr(0, kFileRef.size()) != kFileRef)
        return false;
    const auto body = ref.substr(kFileRef.size());
    const auto hash = body.find('#');
    if (hash == std::string_view::npos)
        return false;
    kind = CLAP_PRESET_DISCOVERY_LOCATION_FILE;
    return unescapeRef(body.substr(0, hash), location) && unescapeRef(body.substr(hash + 1), loadKey) &&
           ! location.empty();
}

const PresetEntry* BundledPresets::find(const std::string& name) const
{
    for (const auto& p : presets_)
        if (p.name == name)
            return &p;
    return nullptr;
}

base::Result<BundledPresets> BundledPresets::index(DsoRegistry& registry, const std::string& path,
                                                   const std::string& pluginId)
{
    using R = base::Result<BundledPresets>;
    auto dso = registry.acquire(path);
    if (! dso)
        return R::failure(dso.error().message, dso.error().detail);
    BundledPresets out;
    registry.withFactoryLock([&] {
        // sp16plugins 8.1: presets that name no plug-in are listed only from a file that holds a single plug-in.
        const auto* plugins = dso.value()->pluginFactory();
        const bool single = plugins != nullptr && plugins->get_plugin_count != nullptr &&
                            plugins->get_plugin_count(plugins) == 1;
        const auto* f = static_cast<const clap_preset_discovery_factory_t*>(
            dso.value()->factory(CLAP_PRESET_DISCOVERY_FACTORY_ID));
        if (f == nullptr)
            f = static_cast<const clap_preset_discovery_factory_t*>(
                dso.value()->factory(CLAP_PRESET_DISCOVERY_FACTORY_ID_COMPAT));
        if (f == nullptr || f->count == nullptr || f->get_descriptor == nullptr || f->create == nullptr)
            return;
        constexpr std::uint32_t kMaxProviders = 64;
        const std::uint32_t n = std::min(f->count(f), kMaxProviders);
        for (std::uint32_t k = 0; k < n; ++k)
        {
            const auto* d = f->get_descriptor(f, k);
            if (d == nullptr || d->id == nullptr)
                continue;
            Crawl c;
            c.pluginId = pluginId;
            c.provider = d->id;
            c.errors = &out.errors;
            c.unnamedOk = single;
            const auto ix = indexer(c);
            const auto* prov = f->create(f, &ix, d->id);
            if (prov == nullptr)
                continue;
            {
                ProviderGuard guard {prov};
                if (prov->init != nullptr && prov->get_metadata != nullptr && prov->init(prov))
                {
                    for (const auto& loc : c.locations)
                    {
                        if (loc.kind == CLAP_PRESET_DISCOVERY_LOCATION_PLUGIN)
                        {
                            ask(prov, c, loc.kind, {});
                            continue;
                        }
                        if (loc.kind != CLAP_PRESET_DISCOVERY_LOCATION_FILE || loc.location.empty())
                            continue;
                        namespace fs = std::filesystem;
                        std::error_code ec;
                        if (fs::is_regular_file(loc.location, ec))
                        {
                            ask(prov, c, loc.kind, loc.location);
                            continue;
                        }
                        std::size_t files = 0;
                        for (fs::recursive_directory_iterator it(loc.location,
                                                                 fs::directory_options::skip_permission_denied, ec),
                             end;
                             ! ec && it != end && files < kMaxFiles; it.increment(ec))
                            if (it->is_regular_file(ec) && wanted(c.extensions, it->path()))
                            {
                                ++files;
                                ask(prov, c, loc.kind, it->path().string());
                            }
                    }
                }
            }
            out.locations_.insert(out.locations_.end(), c.locations.begin(), c.locations.end());
            out.presets_.insert(out.presets_.end(), c.presets.begin(), c.presets.end());
        }
    });
    return out;
}
} // namespace plugin::clap
