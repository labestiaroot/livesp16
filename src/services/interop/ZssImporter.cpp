#include "services/interop/ZssImporter.h"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cmath>

namespace services::interop
{
namespace
{
bool hasNul(std::string_view s) noexcept
{
    return s.find('\0') != std::string_view::npos;
}

bool hasTraversal(std::string_view s) noexcept
{
    std::string norm(s);
    std::replace(norm.begin(), norm.end(), '\\', '/');
    std::size_t i = 0;
    while (i <= norm.size())
    {
        const std::size_t next = norm.find('/', i);
        const std::size_t len = (next == std::string_view::npos ? norm.size() : next) - i;
        if (std::string_view(norm.data() + i, len) == "..")
            return true;
        if (next == std::string_view::npos)
            break;
        i = next + 1;
    }
    return false;
}

bool isUnsafeAbsolutePath(std::string_view s) noexcept
{
    if (s.empty())
        return false;
    if (s.rfind("/zynthian/", 0) == 0 || s.rfind("file:///zynthian/", 0) == 0)
        return false;
    if (s[0] == '/' || s[0] == '\\')
        return true;
    if (s.size() >= 2 && std::isalpha(static_cast<unsigned char>(s[0])) && s[1] == ':')
        return true;
    if (s.rfind("file://", 0) == 0)
        return true;
    return false;
}

bool hasForbiddenKeys(const juce::DynamicObject& obj)
{
    const auto& props = obj.getProperties();
    return props.contains("__proto__") || props.contains("constructor") || props.contains("prototype");
}

bool strictInt(const juce::var& v, int& out, int lo, int hi) noexcept
{
    if (v.isBool())
        return false;
    double d = 0.0;
    if (v.isInt())
        d = static_cast<double>(static_cast<int>(v));
    else if (v.isInt64())
        d = static_cast<double>(static_cast<juce::int64>(v));
    else if (v.isDouble())
        d = static_cast<double>(v);
    else
        return false;
    if (! std::isfinite(d) || std::floor(d) != d)
        return false;
    if (d < static_cast<double>(lo) || d > static_cast<double>(hi))
        return false;
    out = static_cast<int>(d);
    return true;
}

bool strictFiniteDouble(const juce::var& v, double& out) noexcept
{
    if (v.isBool())
        return false;
    if (v.isInt())
    {
        out = static_cast<double>(static_cast<int>(v));
        return true;
    }
    if (v.isInt64())
    {
        out = static_cast<double>(static_cast<juce::int64>(v));
        return std::isfinite(out);
    }
    if (v.isDouble())
    {
        const double d = static_cast<double>(v);
        if (! std::isfinite(d))
            return false;
        out = d;
        return true;
    }
    return false;
}

bool parseNonNegativeIntKey(std::string_view s, int& out) noexcept
{
    if (s.empty())
        return false;
    int val = -1;
    const auto r = std::from_chars(s.data(), s.data() + s.size(), val, 10);
    if (r.ec != std::errc{} || r.ptr != s.data() + s.size() || val < 0)
        return false;
    out = val;
    return true;
}

std::string stripEnginePrefix(std::string_view raw)
{
    // Zynthian slot names look like "JV/Obxd", "LS", "FS", "AE", "PD", "CL/..."
    if (raw.substr(0, 3) == "JV/" || raw.substr(0, 3) == "CL/")
        return std::string(raw.substr(3));
    if (raw == "LS")
        return "Sfizz SFZ";
    if (raw == "FS")
        return "FluidSynth SF2";
    if (raw == "AE")
        return "Aeolus Organ";
    if (raw == "PD")
        return "PureData Patch";
    return std::string(raw);
}

std::string backendForZynthianSlot(std::string_view raw)
{
    if (raw == "LS" || raw == "FS" || raw == "AE" || raw == "PD")
        return "tier_s";
    if (raw.substr(0, 3) == "CL/")
        return "clap";
    return "lv2";
}

std::string toLowerAscii(std::string_view s)
{
    std::string out(s);
    for (char& c : out)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

const plugin::ZynPluginEntry* lookupCatalogEntry(const plugin::ZynCatalog* catalog, std::string_view engineName,
                                                 std::string_view presetUri)
{
    if (catalog == nullptr)
        return nullptr;
    if (! presetUri.empty())
        if (const auto* byUri = catalog->findByUri(presetUri))
            return byUri;
    const std::string clean = stripEnginePrefix(engineName);
    if (const auto* exact = catalog->findByName(clean))
        return exact;
    const std::string cleanLower = toLowerAscii(clean);
    for (const auto& entry : catalog->plugins())
    {
        if (toLowerAscii(entry.name) == cleanLower)
            return &entry;
    }
    return nullptr;
}
} // namespace

ZssImporter::ZssImporter(const plugin::ZynCatalog* catalog, const plugin::ZynthianPathResolver* pathResolver)
    : catalog_(catalog), resolver_(pathResolver)
{
}

core::Result<ZssImportResult> ZssImporter::importFromFile(const juce::File& file) const
{
    if (! file.existsAsFile())
        return core::Result<ZssImportResult>::failure("ZSS snapshot file does not exist",
                                                      file.getFullPathName().toStdString());
    const juce::int64 sz = file.getSize();
    if (sz < 0 || static_cast<std::size_t>(sz) > kMaxBytes)
        return core::Result<ZssImportResult>::failure("ZSS snapshot exceeds 4 MiB limit",
                                                      file.getFullPathName().toStdString());
    juce::MemoryBlock mb;
    if (! file.loadFileAsData(mb) || mb.getSize() > kMaxBytes)
        return core::Result<ZssImportResult>::failure("Failed to read ZSS snapshot",
                                                      file.getFullPathName().toStdString());
    std::string text(static_cast<const char*>(mb.getData()), mb.getSize());
    return importFromJson(text);
}

core::Result<ZssImportResult> ZssImporter::importFromJson(std::string_view jsonText) const
{
    if (jsonText.empty() || jsonText.size() > kMaxBytes || hasNul(jsonText))
        return core::Result<ZssImportResult>::failure("Invalid ZSS payload size or NUL byte");

    juce::var root;
    const auto parseRes =
        juce::JSON::parse(juce::String::fromUTF8(jsonText.data(), static_cast<int>(jsonText.size())), root);
    if (! parseRes.wasOk())
        return core::Result<ZssImportResult>::failure("ERR_INVALID_ZSS_SNAPSHOT",
                                                      parseRes.getErrorMessage().toStdString());

    const auto* rootObj = root.getDynamicObject();
    if (rootObj == nullptr || hasForbiddenKeys(*rootObj))
        return core::Result<ZssImportResult>::failure("ERR_INVALID_ZSS_SNAPSHOT", "Root must be a safe JSON object");
    const auto& rprops = rootObj->getProperties();

    ZssImportResult out;
    if (! rprops.contains("schema_version") || ! strictInt(rprops["schema_version"], out.schemaVersion, 1, 100))
        return core::Result<ZssImportResult>::failure("ERR_INVALID_ZSS_SNAPSHOT", "Invalid schema_version");

    if (rprops.contains("last_snapshot_fpath") && ! rprops["last_snapshot_fpath"].isVoid())
    {
        if (! rprops["last_snapshot_fpath"].isString())
            return core::Result<ZssImportResult>::failure("ERR_INVALID_ZSS_SNAPSHOT",
                                                          "last_snapshot_fpath must be string");
        const std::string snapPath = rprops["last_snapshot_fpath"].toString().toStdString();
        if (hasNul(snapPath) || hasTraversal(snapPath) || isUnsafeAbsolutePath(snapPath))
            return core::Result<ZssImportResult>::failure("Path traversal rejected in last_snapshot_fpath", snapPath);
        if (resolver_ != nullptr && ! resolver_->zynDataDir().empty())
        {
            auto resolved = resolver_->resolve(snapPath);
            if (! resolved)
                return core::Result<ZssImportResult>::failure(resolved.error().message, resolved.error().detail);
            out.snapshotName = resolved.value();
        }
        else
            out.snapshotName = snapPath;
    }

    const auto* chainsObj = rprops["chains"].getDynamicObject();
    if (chainsObj == nullptr || hasForbiddenKeys(*chainsObj))
        return core::Result<ZssImportResult>::failure("ERR_INVALID_ZSS_SNAPSHOT", "chains must be a JSON object");

    // Optional zs3-0 processor states
    const juce::DynamicObject* processorsObj = nullptr;
    if (rprops.contains("zs3"))
    {
        const auto* zs3Obj = rprops["zs3"].getDynamicObject();
        if (zs3Obj == nullptr || hasForbiddenKeys(*zs3Obj))
            return core::Result<ZssImportResult>::failure("ERR_INVALID_ZSS_SNAPSHOT", "zs3 must be a JSON object");
        if (zs3Obj->getProperties().contains("zs3-0"))
        {
            const auto* zs30 = zs3Obj->getProperties()["zs3-0"].getDynamicObject();
            if (zs30 == nullptr || hasForbiddenKeys(*zs30))
                return core::Result<ZssImportResult>::failure("ERR_INVALID_ZSS_SNAPSHOT",
                                                              "zs3-0 must be a JSON object");
            if (zs30->getProperties().contains("processors"))
            {
                processorsObj = zs30->getProperties()["processors"].getDynamicObject();
                if (processorsObj == nullptr || hasForbiddenKeys(*processorsObj))
                    return core::Result<ZssImportResult>::failure("ERR_INVALID_ZSS_SNAPSHOT",
                                                                  "processors must be a JSON object");
            }
        }
    }

    const auto& chainProps = chainsObj->getProperties();
    if (static_cast<std::size_t>(chainProps.size()) > kMaxChains)
        return core::Result<ZssImportResult>::failure("ERR_INVALID_ZSS_SNAPSHOT", "Too many chains in ZSS snapshot");

    for (int i = 0; i < chainProps.size(); ++i)
    {
        const std::string key = chainProps.getName(i).toString().toStdString();
        int chainId = -1;
        if (! parseNonNegativeIntKey(key, chainId))
            return core::Result<ZssImportResult>::failure("ERR_INVALID_ZSS_SNAPSHOT", "Invalid chain key: " + key);

        const auto* cobj = chainProps.getValueAt(i).getDynamicObject();
        if (cobj == nullptr || hasForbiddenKeys(*cobj))
            return core::Result<ZssImportResult>::failure("ERR_INVALID_ZSS_SNAPSHOT", "Chain must be a JSON object");
        const auto& cp = cobj->getProperties();

        ZssImportedChain chain;
        chain.chainId = chainId;
        chain.trackIndex = chainId == 0 ? -1 : (chainId - 1);
        if (cp.contains("mixer_chan") && ! cp["mixer_chan"].isVoid())
        {
            int mx = 0;
            if (! strictInt(cp["mixer_chan"], mx, 0, 255))
                return core::Result<ZssImportResult>::failure("ERR_INVALID_ZSS_SNAPSHOT", "Invalid mixer_chan");
            if (chainId > 0 && mx < 16)
                chain.trackIndex = mx;
        }
        if (cp.contains("midi_chan") && ! cp["midi_chan"].isVoid())
        {
            if (! strictInt(cp["midi_chan"], chain.midiChannel, 0, 15))
                return core::Result<ZssImportResult>::failure("ERR_INVALID_ZSS_SNAPSHOT", "Invalid midi_chan");
        }
        else
            chain.midiChannel = -1;

        if (cp.contains("title") && ! cp["title"].isVoid())
        {
            if (! cp["title"].isString())
                return core::Result<ZssImportResult>::failure("ERR_INVALID_ZSS_SNAPSHOT", "Chain title must be string");
            chain.title = cp["title"].toString().toStdString();
            if (hasNul(chain.title))
                return core::Result<ZssImportResult>::failure("ERR_INVALID_ZSS_SNAPSHOT", "Chain title contains NUL");
        }

        if (cp.contains("slots"))
        {
            const auto* slotsArr = cp["slots"].getArray();
            if (slotsArr == nullptr)
                return core::Result<ZssImportResult>::failure("ERR_INVALID_ZSS_SNAPSHOT", "Chain slots must be array");
            if (slotsArr->size() > 64)
                return core::Result<ZssImportResult>::failure("ERR_INVALID_ZSS_SNAPSHOT",
                                                              "Too many slots in ZSS chain");

            for (int s = 0; s < slotsArr->size(); ++s)
            {
                const auto* slotObj = slotsArr->getReference(s).getDynamicObject();
                if (slotObj == nullptr || hasForbiddenKeys(*slotObj))
                    return core::Result<ZssImportResult>::failure("ERR_INVALID_ZSS_SNAPSHOT",
                                                                  "Slot entry must be object");
                const auto& sp = slotObj->getProperties();
                for (int k = 0; k < sp.size(); ++k)
                {
                    const std::string procId = sp.getName(k).toString().toStdString();
                    int procInt = -1;
                    if (! parseNonNegativeIntKey(procId, procInt) || ! sp.getValueAt(k).isString())
                        return core::Result<ZssImportResult>::failure("ERR_INVALID_ZSS_SNAPSHOT",
                                                                      "Invalid slot processor mapping");
                    const std::string rawName = sp.getValueAt(k).toString().toStdString();
                    if (hasNul(rawName) || hasTraversal(rawName))
                        return core::Result<ZssImportResult>::failure("ERR_INVALID_ZSS_SNAPSHOT",
                                                                      "Unsafe processor name in ZSS");

                    core::model::PluginTrack plug;
                    plug.name = stripEnginePrefix(rawName);
                    plug.backend = backendForZynthianSlot(rawName);
                    plug.cpuTier = plug.backend == "tier_s" ? "S" : "A";
                    plug.allowInRack64 = (plug.cpuTier == "S");

                    std::string presetUri;
                    if (processorsObj != nullptr && processorsObj->getProperties().contains(juce::String(procId)))
                    {
                        const auto* procState = processorsObj->getProperties()[juce::String(procId)].getDynamicObject();
                        if (procState == nullptr || hasForbiddenKeys(*procState))
                            return core::Result<ZssImportResult>::failure("ERR_INVALID_ZSS_SNAPSHOT",
                                                                          "Invalid processor state object");
                        const auto& psp = procState->getProperties();

                        if (psp.contains("preset_info") && ! psp["preset_info"].isVoid())
                        {
                            const auto* pInfo = psp["preset_info"].getArray();
                            if (pInfo == nullptr || pInfo->size() > 32)
                                return core::Result<ZssImportResult>::failure("ERR_INVALID_ZSS_SNAPSHOT",
                                                                              "preset_info must be array or null");
                            if (pInfo->size() >= 1 && ! (*pInfo)[0].isVoid())
                            {
                                if (! (*pInfo)[0].isString())
                                    return core::Result<ZssImportResult>::failure(
                                        "ERR_INVALID_ZSS_SNAPSHOT", "preset_info[0] must be string or null");
                                const std::string pUri = (*pInfo)[0].toString().toStdString();
                                if (hasNul(pUri) || hasTraversal(pUri) || isUnsafeAbsolutePath(pUri))
                                    return core::Result<ZssImportResult>::failure(
                                        "Path traversal rejected in preset_info", pUri);
                                if (resolver_ != nullptr && ! resolver_->zynDataDir().empty() &&
                                    (pUri.rfind("/zynthian/", 0) == 0 || pUri.rfind("file:///zynthian/", 0) == 0))
                                {
                                    auto resolvedPreset = resolver_->resolve(pUri);
                                    if (! resolvedPreset)
                                        return core::Result<ZssImportResult>::failure(resolvedPreset.error().message,
                                                                                      resolvedPreset.error().detail);
                                    plug.path = resolvedPreset.value();
                                }
                                else
                                    presetUri = pUri;
                            }
                            if (pInfo->size() >= 3 && ! (*pInfo)[2].isVoid())
                            {
                                if (! (*pInfo)[2].isString())
                                    return core::Result<ZssImportResult>::failure(
                                        "ERR_INVALID_ZSS_SNAPSHOT", "preset_info[2] must be string or null");
                                plug.presetKey = (*pInfo)[2].toString().toStdString();
                                if (hasNul(plug.presetKey) || hasTraversal(plug.presetKey))
                                    return core::Result<ZssImportResult>::failure("ERR_INVALID_ZSS_SNAPSHOT",
                                                                                  "Unsafe presetKey");
                            }
                        }

                        if (psp.contains("controllers") && ! psp["controllers"].isVoid())
                        {
                            const auto* ctrlObj = psp["controllers"].getDynamicObject();
                            if (ctrlObj == nullptr || hasForbiddenKeys(*ctrlObj))
                                return core::Result<ZssImportResult>::failure("ERR_INVALID_ZSS_SNAPSHOT",
                                                                              "controllers must be object");
                            const auto& cprops = ctrlObj->getProperties();
                            if (cprops.size() > 512)
                                return core::Result<ZssImportResult>::failure("ERR_INVALID_ZSS_SNAPSHOT",
                                                                              "Too many controller entries");
                            for (int c = 0; c < cprops.size(); ++c)
                            {
                                const std::string cname = cprops.getName(c).toString().toStdString();
                                if (cname.empty() || hasNul(cname))
                                    return core::Result<ZssImportResult>::failure("ERR_INVALID_ZSS_SNAPSHOT",
                                                                                  "Invalid controller key");
                                const auto* cvalObj = cprops.getValueAt(c).getDynamicObject();
                                if (cvalObj == nullptr || hasForbiddenKeys(*cvalObj))
                                    return core::Result<ZssImportResult>::failure("ERR_INVALID_ZSS_SNAPSHOT",
                                                                                  "controller entry must be object");
                                double val = 0.0;
                                if (! cvalObj->getProperties().contains("value") ||
                                    ! strictFiniteDouble(cvalObj->getProperties()["value"], val))
                                    return core::Result<ZssImportResult>::failure("ERR_INVALID_ZSS_SNAPSHOT",
                                                                                  "non-finite controller value");
                                chain.controllerValues.emplace_back(cname, val);
                            }
                        }
                    }

                    // Authoritative cpuTier / allowInRack64 / URI verification against ZynCatalog
                    if (const auto* cat = lookupCatalogEntry(catalog_, rawName, presetUri))
                    {
                        if (cat->cpuTier != "S" && cat->cpuTier != "A" && cat->cpuTier != "B")
                            return core::Result<ZssImportResult>::failure("ERR_CELL_MACHINE_EXCEEDS_DSP_BUDGET",
                                                                          cat->uri);
                        plug.uri = cat->uri;
                        plug.backend = cat->backend;
                        plug.cpuTier = cat->cpuTier;
                        plug.allowInRack64 = cat->allowInRack64 && (cat->cpuTier != "B");
                    }
                    else if (! presetUri.empty() && plug.uri.empty())
                    {
                        plug.uri = presetUri;
                    }

                    if (s == 0 && chainId > 0)
                        chain.instrument = std::move(plug);
                    else
                        chain.effects.push_back(std::move(plug));
                }
            }
        }
        out.chains.push_back(std::move(chain));
    }

    std::sort(out.chains.begin(), out.chains.end(),
              [](const ZssImportedChain& a, const ZssImportedChain& b) { return a.chainId < b.chainId; });
    return out;
}
} // namespace services::interop
