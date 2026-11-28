#include "services/plugin/ZynCatalog.h"

#include <chrono>
#include <cmath>
#include <limits>

namespace services::plugin
{
namespace
{
bool hasNul(std::string_view s) noexcept
{
    return s.find('\0') != std::string_view::npos;
}

bool hasForbiddenKeys(const juce::DynamicObject& obj)
{
    const auto& props = obj.getProperties();
    return props.contains("__proto__") || props.contains("constructor") || props.contains("prototype");
}

bool strictString(const juce::var& v, std::string& out, bool allowEmpty)
{
    if (! v.isString())
        return false;
    const auto s = v.toString().toStdString();
    if (hasNul(s) || (! allowEmpty && s.empty()))
        return false;
    out = s;
    return true;
}

bool strictBool(const juce::var& v, bool& out)
{
    if (! v.isBool())
        return false;
    out = static_cast<bool>(v);
    return true;
}

bool strictFiniteDouble(const juce::var& v, double& out)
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

bool strictInt(const juce::var& v, int& out, int lo, int hi)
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

core::Result<std::string> readBoundedFile(const juce::File& file, std::size_t maxBytes)
{
    if (! file.existsAsFile())
        return core::Result<std::string>::failure("Catalog file does not exist", file.getFullPathName().toStdString());
    const juce::int64 sz = file.getSize();
    if (sz < 0 || static_cast<std::size_t>(sz) > maxBytes)
        return core::Result<std::string>::failure("Catalog file exceeds size limit",
                                                  file.getFullPathName().toStdString());
    juce::MemoryBlock mb;
    if (! file.loadFileAsData(mb) || mb.getSize() > maxBytes)
        return core::Result<std::string>::failure("Failed to read catalog file", file.getFullPathName().toStdString());
    std::string text(static_cast<const char*>(mb.getData()), mb.getSize());
    if (hasNul(text))
        return core::Result<std::string>::failure("Catalog file contains NUL bytes",
                                                  file.getFullPathName().toStdString());
    return text;
}

core::Result<ZynControlPort> parseControlPort(const juce::var& item)
{
    const auto* obj = item.getDynamicObject();
    if (obj == nullptr || hasForbiddenKeys(*obj))
        return core::Result<ZynControlPort>::failure("Control port must be a valid JSON object");

    ZynControlPort port;
    const auto& props = obj->getProperties();
    if (props.contains("index") && ! strictInt(props["index"], port.index, -1, 65535))
        return core::Result<ZynControlPort>::failure("Invalid controlPort.index");
    if (! props.contains("symbol") || ! strictString(props["symbol"], port.symbol, false))
        return core::Result<ZynControlPort>::failure("Invalid controlPort.symbol");
    if (props.contains("uri") && ! strictString(props["uri"], port.uri, true))
        return core::Result<ZynControlPort>::failure("Invalid controlPort.uri");
    if (props.contains("name") && ! strictString(props["name"], port.name, true))
        return core::Result<ZynControlPort>::failure("Invalid controlPort.name");
    if (port.name.empty())
        port.name = port.symbol;
    if (props.contains("shortLabel") && ! strictString(props["shortLabel"], port.shortLabel, true))
        return core::Result<ZynControlPort>::failure("Invalid controlPort.shortLabel");
    if (props.contains("group") && ! strictString(props["group"], port.group, true))
        return core::Result<ZynControlPort>::failure("Invalid controlPort.group");
    if (props.contains("displayPriority") &&
        ! strictInt(props["displayPriority"], port.displayPriority, -100000, 100000))
        return core::Result<ZynControlPort>::failure("Invalid controlPort.displayPriority");

    if (! props.contains("default") || ! strictFiniteDouble(props["default"], port.defaultValue))
        return core::Result<ZynControlPort>::failure("Invalid controlPort.default");
    if (! props.contains("min") || ! strictFiniteDouble(props["min"], port.minValue))
        return core::Result<ZynControlPort>::failure("Invalid controlPort.min");
    if (! props.contains("max") || ! strictFiniteDouble(props["max"], port.maxValue))
        return core::Result<ZynControlPort>::failure("Invalid controlPort.max");
    if (port.minValue > port.maxValue)
        return core::Result<ZynControlPort>::failure("controlPort.min exceeds controlPort.max");

    if (! props.contains("isLog") || ! strictBool(props["isLog"], port.isLog))
        return core::Result<ZynControlPort>::failure("Invalid controlPort.isLog");
    if (! props.contains("isInt") || ! strictBool(props["isInt"], port.isInt))
        return core::Result<ZynControlPort>::failure("Invalid controlPort.isInt");
    if (! props.contains("isToggle") || ! strictBool(props["isToggle"], port.isToggle))
        return core::Result<ZynControlPort>::failure("Invalid controlPort.isToggle");
    return port;
}

core::Result<std::vector<ZynUiPage>> parsePagesArray(const juce::var& pagesVar)
{
    const auto* arr = pagesVar.getArray();
    if (arr == nullptr)
        return core::Result<std::vector<ZynUiPage>>::failure("pages must be an array");
    if (arr->size() > 512)
        return core::Result<std::vector<ZynUiPage>>::failure("pages array exceeds safety cap");

    std::vector<ZynUiPage> pages;
    pages.reserve(static_cast<std::size_t>(arr->size()));
    for (int i = 0; i < arr->size(); ++i)
    {
        const auto* pobj = arr->getReference(i).getDynamicObject();
        if (pobj == nullptr || hasForbiddenKeys(*pobj))
            return core::Result<std::vector<ZynUiPage>>::failure("Page entry must be a valid JSON object");
        const auto& pprops = pobj->getProperties();

        ZynUiPage page;
        if (pprops.contains("pageIndex") && ! strictInt(pprops["pageIndex"], page.pageIndex, 0, 511))
            return core::Result<std::vector<ZynUiPage>>::failure("Invalid page.pageIndex");
        if (pprops.contains("bank") && ! strictInt(pprops["bank"], page.bank, 0, 127))
            return core::Result<std::vector<ZynUiPage>>::failure("Invalid page.bank");
        if (pprops.contains("bar") && ! strictInt(pprops["bar"], page.bar, 1, 4))
            return core::Result<std::vector<ZynUiPage>>::failure("Invalid page.bar (expected 1..4)");
        if (pprops.contains("group") && ! strictString(pprops["group"], page.group, true))
            return core::Result<std::vector<ZynUiPage>>::failure("Invalid page.group");

        const auto* encArr = pprops["encoders"].getArray();
        if (encArr == nullptr || encArr->isEmpty() || encArr->size() > ZynCatalog::kEncodersPerPage)
            return core::Result<std::vector<ZynUiPage>>::failure("page.encoders must hold 1..6 encoders");

        page.encoders.reserve(static_cast<std::size_t>(encArr->size()));
        std::uint8_t seenSlots = 0;
        for (int e = 0; e < encArr->size(); ++e)
        {
            const auto* eobj = encArr->getReference(e).getDynamicObject();
            if (eobj == nullptr || hasForbiddenKeys(*eobj))
                return core::Result<std::vector<ZynUiPage>>::failure("Encoder entry must be a valid JSON object");
            const auto& ep = eobj->getProperties();

            ZynEncoderSlot enc;
            enc.slot = e;
            if (ep.contains("slot") && ! strictInt(ep["slot"], enc.slot, 0, ZynCatalog::kEncodersPerPage - 1))
                return core::Result<std::vector<ZynUiPage>>::failure("Invalid encoder.slot");
            if ((seenSlots & static_cast<std::uint8_t>(1u << enc.slot)) != 0)
                return core::Result<std::vector<ZynUiPage>>::failure("Duplicate encoder.slot on page");
            seenSlots |= static_cast<std::uint8_t>(1u << enc.slot);
            if (ep.contains("index") && ! strictInt(ep["index"], enc.index, -1, 65535))
                return core::Result<std::vector<ZynUiPage>>::failure("Invalid encoder.index");
            if (! ep.contains("symbol") || ! strictString(ep["symbol"], enc.symbol, false))
                return core::Result<std::vector<ZynUiPage>>::failure("Invalid encoder.symbol");
            if (! ep.contains("label") || ! strictString(ep["label"], enc.label, false) ||
                enc.label.size() > static_cast<std::size_t>(ZynCatalog::kMaxLabelLength))
                return core::Result<std::vector<ZynUiPage>>::failure("Invalid encoder.label (expected 1..8 chars)");
            if (! ep.contains("default") || ! strictFiniteDouble(ep["default"], enc.defaultValue))
                return core::Result<std::vector<ZynUiPage>>::failure("Invalid encoder.default");
            if (! ep.contains("min") || ! strictFiniteDouble(ep["min"], enc.minValue))
                return core::Result<std::vector<ZynUiPage>>::failure("Invalid encoder.min");
            if (! ep.contains("max") || ! strictFiniteDouble(ep["max"], enc.maxValue) || enc.minValue > enc.maxValue)
                return core::Result<std::vector<ZynUiPage>>::failure("Invalid encoder.max");
            if (enc.defaultValue < enc.minValue || enc.defaultValue > enc.maxValue)
                return core::Result<std::vector<ZynUiPage>>::failure("encoder.default out of [min, max] bounds");
            if (! ep.contains("isLog") || ! strictBool(ep["isLog"], enc.isLog))
                return core::Result<std::vector<ZynUiPage>>::failure("Invalid encoder.isLog");
            if (! ep.contains("isInt") || ! strictBool(ep["isInt"], enc.isInt))
                return core::Result<std::vector<ZynUiPage>>::failure("Invalid encoder.isInt");
            if (! ep.contains("isToggle") || ! strictBool(ep["isToggle"], enc.isToggle))
                return core::Result<std::vector<ZynUiPage>>::failure("Invalid encoder.isToggle");
            page.encoders.push_back(std::move(enc));
        }
        pages.push_back(std::move(page));
    }
    return pages;
}
} // namespace

core::Result<void> ZynCatalog::loadFromFiles(const juce::File& catalogJson, const juce::File& pagesJson)
{
    auto catText = readBoundedFile(catalogJson, kMaxJsonBytes);
    if (! catText)
        return core::Result<void>::failure(catText.error().message, catText.error().detail);

    std::string pagesText;
    if (pagesJson != juce::File())
    {
        auto p = readBoundedFile(pagesJson, kMaxJsonBytes);
        if (! p)
            return core::Result<void>::failure(p.error().message, p.error().detail);
        pagesText = std::move(p.value());
    }
    return loadFromJson(catText.value(), pagesText);
}

core::Result<void> ZynCatalog::loadFromJson(std::string_view catalogJsonText, std::string_view pagesJsonText)
{
    const auto t0 = std::chrono::steady_clock::now();

    if (catalogJsonText.empty() || catalogJsonText.size() > kMaxJsonBytes || hasNul(catalogJsonText))
        return core::Result<void>::failure("Invalid catalog JSON size or NUL byte");
    if (pagesJsonText.size() > kMaxJsonBytes || hasNul(pagesJsonText))
        return core::Result<void>::failure("Invalid pages JSON size or NUL byte");

    juce::var root;
    const auto parseRes = juce::JSON::parse(
        juce::String::fromUTF8(catalogJsonText.data(), static_cast<int>(catalogJsonText.size())), root);
    if (! parseRes.wasOk())
        return core::Result<void>::failure("Malformed catalog JSON", parseRes.getErrorMessage().toStdString());

    const auto* rootObj = root.getDynamicObject();
    if (rootObj == nullptr || hasForbiddenKeys(*rootObj))
        return core::Result<void>::failure("Catalog JSON root must be a safe object");

    const auto& rprops = rootObj->getProperties();
    int schemaVer = 0;
    if (! rprops.contains("schemaVersion") || ! strictInt(rprops["schemaVersion"], schemaVer, 1, 100))
        return core::Result<void>::failure("Invalid catalog schemaVersion");

    const auto* pluginArr = rprops["plugins"].getArray();
    if (pluginArr == nullptr)
        return core::Result<void>::failure("Catalog plugins must be an array");
    if (static_cast<std::size_t>(pluginArr->size()) > kMaxPlugins)
        return core::Result<void>::failure("Catalog plugins exceeds safety cap");

    std::vector<ZynPluginEntry> nextPlugins;
    nextPlugins.reserve(static_cast<std::size_t>(pluginArr->size()));
    std::unordered_map<std::string, std::size_t> nextByUri;
    nextByUri.reserve(static_cast<std::size_t>(pluginArr->size()));

    for (int i = 0; i < pluginArr->size(); ++i)
    {
        const auto* pobj = pluginArr->getReference(i).getDynamicObject();
        if (pobj == nullptr || hasForbiddenKeys(*pobj))
            return core::Result<void>::failure("Catalog plugin entry must be a valid object");
        const auto& pp = pobj->getProperties();

        ZynPluginEntry entry;
        if (! pp.contains("uri") || ! strictString(pp["uri"], entry.uri, false) ||
            entry.uri.find("..") != std::string::npos)
            return core::Result<void>::failure("Invalid plugin uri");
        if (! pp.contains("name") || ! strictString(pp["name"], entry.name, false))
            return core::Result<void>::failure("Invalid plugin name");
        if (! pp.contains("backend") || ! strictString(pp["backend"], entry.backend, false) ||
            (entry.backend != "lv2" && entry.backend != "clap" && entry.backend != "tier_s"))
            return core::Result<void>::failure("Invalid plugin backend");
        if (pp.contains("category") && ! strictString(pp["category"], entry.category, true))
            return core::Result<void>::failure("Invalid plugin category");
        if (! pp.contains("cpuTier") || ! strictString(pp["cpuTier"], entry.cpuTier, false) ||
            (entry.cpuTier != "S" && entry.cpuTier != "A" && entry.cpuTier != "B"))
            return core::Result<void>::failure("Invalid plugin cpuTier");
        if (! pp.contains("allowInRack64") || ! strictBool(pp["allowInRack64"], entry.allowInRack64))
            return core::Result<void>::failure("Invalid plugin allowInRack64");
        if (entry.cpuTier == "B" && entry.allowInRack64)
            return core::Result<void>::failure("Tier B plugin disallowed in Rack64", entry.uri);
        if (pp.contains("hasSidechain") && ! strictBool(pp["hasSidechain"], entry.hasSidechain))
            return core::Result<void>::failure("Invalid plugin hasSidechain");
        if (pp.contains("midiFxCapable") && ! strictBool(pp["midiFxCapable"], entry.midiFxCapable))
            return core::Result<void>::failure("Invalid plugin midiFxCapable");
        if (pp.contains("midnam"))
        {
            if (! strictString(pp["midnam"], entry.midnam, true) || entry.midnam.find("..") != std::string::npos ||
                (! entry.midnam.empty() && (entry.midnam[0] == '/' || entry.midnam[0] == '\\')))
                return core::Result<void>::failure("Invalid plugin midnam");
        }

        if (pp.contains("controlPorts"))
        {
            const auto* cArr = pp["controlPorts"].getArray();
            if (cArr == nullptr || cArr->size() > 1024)
                return core::Result<void>::failure("Invalid controlPorts array");
            entry.controlPorts.reserve(static_cast<std::size_t>(cArr->size()));
            for (int c = 0; c < cArr->size(); ++c)
            {
                auto cp = parseControlPort(cArr->getReference(c));
                if (! cp)
                    return core::Result<void>::failure(cp.error().message, entry.uri);
                entry.controlPorts.push_back(std::move(cp.value()));
            }
        }

        if (nextByUri.find(entry.uri) != nextByUri.end())
            return core::Result<void>::failure("Duplicate plugin uri in catalog", entry.uri);
        nextByUri[entry.uri] = nextPlugins.size();
        nextPlugins.push_back(std::move(entry));
    }

    if (! pagesJsonText.empty())
    {
        juce::var pagesRoot;
        const auto pRes = juce::JSON::parse(
            juce::String::fromUTF8(pagesJsonText.data(), static_cast<int>(pagesJsonText.size())), pagesRoot);
        if (! pRes.wasOk())
            return core::Result<void>::failure("Malformed pages JSON", pRes.getErrorMessage().toStdString());

        const auto* prootObj = pagesRoot.getDynamicObject();
        if (prootObj == nullptr || hasForbiddenKeys(*prootObj))
            return core::Result<void>::failure("Pages JSON root must be a safe object");
        const auto& prProps = prootObj->getProperties();
        int pSchema = 0;
        if (! prProps.contains("schemaVersion") || ! strictInt(prProps["schemaVersion"], pSchema, 1, 100))
            return core::Result<void>::failure("Invalid pages schemaVersion");
        int encPerPage = 0;
        if (prProps.contains("encodersPerPage") &&
            (! strictInt(prProps["encodersPerPage"], encPerPage, 1, kEncodersPerPage) ||
             encPerPage != kEncodersPerPage))
            return core::Result<void>::failure("Invalid encodersPerPage");

        const auto* pagesByPlugin = prProps["plugins"].getDynamicObject();
        if (pagesByPlugin == nullptr || hasForbiddenKeys(*pagesByPlugin))
            return core::Result<void>::failure("Pages JSON plugins must be a safe object");
        const auto& mapProps = pagesByPlugin->getProperties();
        if (static_cast<std::size_t>(mapProps.size()) > kMaxPlugins)
            return core::Result<void>::failure("Pages JSON plugins exceeds safety cap");
        for (int i = 0; i < mapProps.size(); ++i)
        {
            const auto uri = mapProps.getName(i).toString().toStdString();
            if (uri.empty() || hasNul(uri) || uri.find("..") != std::string::npos)
                return core::Result<void>::failure("Invalid plugin uri in pages JSON");
            const auto* pItem = mapProps.getValueAt(i).getDynamicObject();
            if (pItem == nullptr || hasForbiddenKeys(*pItem))
                return core::Result<void>::failure("Pages plugin entry must be a safe object", uri);
            const auto& pip = pItem->getProperties();
            if (! pip.contains("pages"))
                return core::Result<void>::failure("Pages plugin entry missing pages", uri);
            auto parsedPages = parsePagesArray(pip["pages"]);
            if (! parsedPages)
                return core::Result<void>::failure(parsedPages.error().message, uri);

            if (const auto it = nextByUri.find(uri); it != nextByUri.end())
                nextPlugins[it->second].pages = std::move(parsedPages.value());
        }
    }

    plugins_ = std::move(nextPlugins);
    byUri_ = std::move(nextByUri);
    const auto t1 = std::chrono::steady_clock::now();
    lastLoadMs_ = std::chrono::duration<double, std::milli>(t1 - t0).count();
    return {};
}

const ZynPluginEntry* ZynCatalog::findByUri(std::string_view uri) const noexcept
{
    const auto it = byUri_.find(std::string(uri));
    return it == byUri_.end() ? nullptr : &plugins_[it->second];
}

const ZynPluginEntry* ZynCatalog::findByName(std::string_view name) const noexcept
{
    for (const auto& p : plugins_)
        if (p.name == name)
            return &p;
    return nullptr;
}

void ZynCatalog::clear() noexcept
{
    plugins_.clear();
    byUri_.clear();
    lastLoadMs_ = 0.0;
}
} // namespace services::plugin
