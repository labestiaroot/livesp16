#include "app/SettingsValues.h"

#include "base/Log.h"
#include "domain/SystemSettings.h"
#include "edit/CommandBus.h"
#include "gui/screens/utility/SettingsColumns.h"

#include <charconv>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <sstream>

namespace app
{
namespace utility = gui::screens::utility;

namespace
{
int formatOffOn(const void*, float v, char* buf, int n) noexcept
{
    const long i = std::lround(v);
    if (i < 0 || i > 1)
        return std::snprintf(buf, static_cast<std::size_t>(n > 0 ? n : 0), "%ld", i);
    const char* s = i == 0 ? "OFF" : "ON";
    return std::snprintf(buf, static_cast<std::size_t>(n > 0 ? n : 0), "%s", s);
}

// Fallback spec for backend-owned machine preferences not yet bound in SettingsColumns.cpp.
const utility::Setting* findBackendSetting(std::string_view key) noexcept
{
    if (key == domain::system::kHwLimiterKey)
    {
        static const utility::Setting kHwLimiter = []
        {
            utility::Setting s {};
            s.key = domain::system::kHwLimiterKey;
            s.column.label = "HW LIMITER";
            s.column.kind = gui::ColumnSpec::Kind::Bool;
            s.column.minValue = 0.0f;
            s.column.maxValue = 1.0f;
            s.column.format = &formatOffOn;
            s.defaultValue = domain::system::kHwLimiterDefault ? 1.0f : 0.0f;
            return s;
        }();
        return &kHwLimiter;
    }
    if (key == domain::system::kPdjlAllowAllPlayersKey)
    {
        static const utility::Setting kPdjlAllowAll = []
        {
            utility::Setting s {};
            s.key = domain::system::kPdjlAllowAllPlayersKey;
            s.column.label = "ALLOW ALL PLAYERS";
            s.column.kind = gui::ColumnSpec::Kind::Bool;
            s.column.minValue = 0.0f;
            s.column.maxValue = 1.0f;
            s.column.format = &formatOffOn;
            s.defaultValue = domain::system::kPdjlAllowAllPlayersDefault ? 1.0f : 0.0f;
            return s;
        }();
        return &kPdjlAllowAll;
    }
    return nullptr;
}

const utility::Setting* resolveSetting(std::string_view key) noexcept
{
    if (const auto* s = utility::findSetting(key))
        return s;
    return findBackendSetting(key);
}
} // namespace

SettingsValues::SettingsValues(std::filesystem::path file) : file_(std::move(file))
{
    load();
}

const gui::ColumnSpec* SettingsValues::spec(std::string_view key) const
{
    const auto* s = resolveSetting(key);
    return s != nullptr ? &s->column : nullptr;
}

float SettingsValues::get(std::string_view key, std::uint16_t scope) const
{
    const auto* s = resolveSetting(key);
    if (s == nullptr)
        return 0;
    if (bus_ != nullptr)
        if (const auto v = domain::system::projectSetting(bus_->project(), key, scope))
            return *v;
    if (const auto it = values_.find(std::pair<std::string, std::uint16_t> {std::string(key), scope}); it != values_.end())
        return it->second;
    return s->defaultAt(scope);
}

void SettingsValues::set(std::string_view key, std::uint16_t scope, float value)
{
    const auto* s = resolveSetting(key);
    if (s == nullptr)
        return;
    const float v = s->column.clamp(value);
    if (get(key, scope) == v)
        return;
    if (bus_ != nullptr && domain::system::setProjectSetting(*bus_, key, scope, v))
        return;
    values_[{std::string(key), scope}] = v;
    unsaved_ = true;
    ++revision_;
    save();
}

std::string SettingsValues::text(std::string_view key) const
{
    const auto it = texts_.find(key);
    return it != texts_.end() ? it->second : std::string {};
}

void SettingsValues::setText(std::string_view key, std::string value)
{
    // One line per value in the file: no line breaks inside.
    std::erase(value, '\n');
    std::erase(value, '\r');
    if (text(key) == value)
        return;
    if (value.empty())
        texts_.erase(std::string(key));
    else
        texts_[std::string(key)] = std::move(value);
    unsaved_ = true;
    ++revision_;
    save();
}

std::vector<std::string> SettingsValues::list(std::string_view key) const
{
    std::vector<std::string> out;
    const auto all = text(key);
    std::size_t at = 0;
    while (at < all.size())
    {
        const auto tab = all.find('\t', at);
        const auto end = tab == std::string::npos ? all.size() : tab;
        if (end > at)
            out.push_back(all.substr(at, end - at));
        at = end + 1;
    }
    return out;
}

void SettingsValues::setList(std::string_view key, const std::vector<std::string>& items)
{
    std::string all;
    for (const auto& i : items)
    {
        if (i.empty() || i.find('\t') != std::string::npos)
            continue;
        all += (all.empty() ? "" : "\t") + i;
    }
    setText(key, std::move(all));
}

void SettingsValues::load()
{
    if (file_.empty())
        return;
    std::ifstream in(file_);
    std::string line;
    int skipped = 0;
    while (std::getline(in, line))
    {
        if (line.size() > 1 && line[0] == '@')
        {
            const auto space = line.find(' ');
            if (space != std::string::npos && space > 1)
                texts_[line.substr(1, space - 1)] = line.substr(space + 1);
            continue;
        }
        std::istringstream fields(line);
        std::string key;
        unsigned scope = 0;
        float value = 0;
        const auto* s = resolveSetting(key);
        if (! (fields >> key >> scope >> value) || ! std::isfinite(value) || (s = resolveSetting(key)) == nullptr ||
            scope > 0xffffu)
        {
            skipped += line.empty() ? 0 : 1;
            continue;
        }
        values_[{key, static_cast<std::uint16_t>(scope)}] = s->column.clamp(value);
    }
    if (skipped > 0)
        APP_LOG_WARN("settings", "%s: %d unknown or malformed lines ignored", file_.string().c_str(), skipped);
}

bool SettingsValues::save()
{
    if (file_.empty() || ! unsaved_)
        return true;
    std::error_code ec;
    std::filesystem::create_directories(file_.parent_path(), ec);
    const auto tmp = file_.string() + ".tmp";
    {
        std::ofstream out(tmp, std::ios::trunc);
        for (const auto& [k, v] : values_)
            out << k.first << ' ' << k.second << ' ' << v << '\n';
        for (const auto& [k, v] : texts_)
            out << '@' << k << ' ' << v << '\n';
        if (! out.flush())
        {
            APP_LOG_WARN("settings", "%s: not writable", tmp.c_str());
            return false;
        }
    }
    std::filesystem::rename(tmp, file_, ec);
    if (ec)
    {
        APP_LOG_WARN("settings", "%s: %s", file_.string().c_str(), ec.message().c_str());
        return false;
    }
    unsaved_ = false;
    return true;
}
} // namespace app
