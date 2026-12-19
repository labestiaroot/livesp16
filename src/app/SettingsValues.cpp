#include "app/SettingsValues.h"

#include "base/Log.h"
#include "domain/SystemSettings.h"
#include "edit/CommandBus.h"
#include "gui/screens/utility/SettingsColumns.h"

#include <algorithm>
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

int formatBrowseSort(const void*, float v, char* buf, int n) noexcept
{
    const long i = std::clamp(std::lround(v), 0L, 1L);
    const char* s = i == 0 ? "A\xE2\x86\x92Z" : "Z\xE2\x86\x92" "A";
    return std::snprintf(buf, static_cast<std::size_t>(n > 0 ? n : 0), "%s", s);
}

int formatBrowseInt(const void*, float v, char* buf, int n) noexcept
{
    return std::snprintf(buf, static_cast<std::size_t>(n > 0 ? n : 0), "%ld", std::lround(v));
}

int formatBrowsePreviewMonitor(const void*, float v, char* buf, int n) noexcept
{
    const long i = std::clamp(std::lround(v), 0L, 1L);
    const char* s = i == 0 ? "Master + Headphones" : "Headphones";
    return std::snprintf(buf, static_cast<std::size_t>(n > 0 ? n : 0), "%s", s);
}

int formatBrowseLoadTo(const void*, float v, char* buf, int n) noexcept
{
    static constexpr const char* kLabels[] = {"TRACK", "SLICES", "FOLDER \xE2\x86\x92 TRACKS"};
    const auto i = static_cast<std::size_t>(std::clamp(std::lround(v), 0L, 2L));
    return std::snprintf(buf, static_cast<std::size_t>(n > 0 ? n : 0), "%s", kLabels[i]);
}

int formatNudgePercent(const void*, float v, char* buf, int n) noexcept
{
    return std::snprintf(buf, static_cast<std::size_t>(n > 0 ? n : 0), "%ld%%", std::lround(v));
}

int formatMidiCcResend(const void*, float v, char* buf, int n) noexcept
{
    const long i = std::clamp(std::lround(v), 0L, 1L);
    const char* s = i == 0 ? "EVERY TRIGGER" : "ON CHANGE";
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
    if (key == domain::system::kMasterLimiterKey)
    {
        static const utility::Setting kMasterLimiter = []
        {
            utility::Setting s {};
            s.key = domain::system::kMasterLimiterKey;
            s.column.label = "MASTER LIMITER";
            s.column.kind = gui::ColumnSpec::Kind::Bool;
            s.column.minValue = 0.0f;
            s.column.maxValue = 1.0f;
            s.column.format = &formatOffOn;
            s.defaultValue = domain::system::kMasterLimiterDefault ? 1.0f : 0.0f;
            return s;
        }();
        return &kMasterLimiter;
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
    if (key == domain::system::kSequenceFollowKey)
    {
        static const utility::Setting kSeqFollow = []
        {
            utility::Setting s {};
            s.key = domain::system::kSequenceFollowKey;
            s.column.label = "SEQUENCE FOLLOW";
            s.column.kind = gui::ColumnSpec::Kind::Bool;
            s.column.minValue = 0.0f;
            s.column.maxValue = 1.0f;
            s.column.format = &formatOffOn;
            s.defaultValue = domain::system::kSequenceFollowDefault ? 1.0f : 0.0f;
            return s;
        }();
        return &kSeqFollow;
    }
    if (key == domain::system::kDeveloperModeKey)
    {
        static const utility::Setting kDevMode = []
        {
            utility::Setting s {};
            s.key = domain::system::kDeveloperModeKey;
            s.column.label = "DEVELOPER MODE";
            s.column.kind = gui::ColumnSpec::Kind::Bool;
            s.column.minValue = 0.0f;
            s.column.maxValue = 1.0f;
            s.column.format = &formatOffOn;
            s.defaultValue = domain::system::kDeveloperModeDefault ? 1.0f : 0.0f;
            return s;
        }();
        return &kDevMode;
    }
    if (key == "browse.sort")
    {
        static const utility::Setting kBrowseSort = []
        {
            utility::Setting s {};
            s.key = "browse.sort";
            s.column.label = "SORT";
            s.column.kind = gui::ColumnSpec::Kind::Enum;
            s.column.minValue = 0.0f;
            s.column.maxValue = 1.0f;
            s.column.format = &formatBrowseSort;
            s.defaultValue = 0.0f;
            return s;
        }();
        return &kBrowseSort;
    }
    if (key == "browse.preview")
    {
        static const utility::Setting kBrowsePreview = []
        {
            utility::Setting s {};
            s.key = "browse.preview";
            s.column.label = "PREVIEW";
            s.column.kind = gui::ColumnSpec::Kind::Bool;
            s.column.minValue = 0.0f;
            s.column.maxValue = 1.0f;
            s.column.format = &formatOffOn;
            s.defaultValue = 1.0f;
            return s;
        }();
        return &kBrowsePreview;
    }
    if (key == "browse.previewVolume")
    {
        static const utility::Setting kBrowsePreviewVolume = []
        {
            utility::Setting s {};
            s.key = "browse.previewVolume";
            s.column.label = "PREVIEW VOLUME";
            s.column.kind = gui::ColumnSpec::Kind::Integer;
            s.column.minValue = 0.0f;
            s.column.maxValue = 127.0f;
            s.column.format = &formatBrowseInt;
            s.defaultValue = 50.0f;
            return s;
        }();
        return &kBrowsePreviewVolume;
    }
    if (key == "browse.previewMonitor")
    {
        static const utility::Setting kBrowsePreviewMonitor = []
        {
            utility::Setting s {};
            s.key = "browse.previewMonitor";
            s.column.label = "PREVIEW MONITOR";
            s.column.kind = gui::ColumnSpec::Kind::Enum;
            s.column.minValue = 0.0f;
            s.column.maxValue = 1.0f;
            s.column.format = &formatBrowsePreviewMonitor;
            s.defaultValue = 0.0f;
            return s;
        }();
        return &kBrowsePreviewMonitor;
    }
    if (key == "browse.loadTo")
    {
        static const utility::Setting kBrowseLoadTo = []
        {
            utility::Setting s {};
            s.key = "browse.loadTo";
            s.column.label = "LOAD TO";
            s.column.kind = gui::ColumnSpec::Kind::Enum;
            s.column.minValue = 0.0f;
            s.column.maxValue = 2.0f;
            s.column.format = &formatBrowseLoadTo;
            s.defaultValue = 0.0f;
            return s;
        }();
        return &kBrowseLoadTo;
    }
    if (key == "transport.nudgeAmount")
    {
        static const utility::Setting kNudgeAmount = []
        {
            utility::Setting s {};
            s.key = "transport.nudgeAmount";
            s.column.label = "NUDGE AMOUNT";
            s.column.kind = gui::ColumnSpec::Kind::Integer;
            s.column.minValue = 1.0f;
            s.column.maxValue = 10.0f;
            s.column.format = &formatNudgePercent;
            s.defaultValue = 3.0f;
            return s;
        }();
        return &kNudgeAmount;
    }
    if (key == "midi.ccResend")
    {
        static const utility::Setting kMidiCcResend = []
        {
            utility::Setting s {};
            s.key = "midi.ccResend";
            s.column.label = "MIDI CC RESEND";
            s.column.kind = gui::ColumnSpec::Kind::Enum;
            s.column.minValue = 0.0f;
            s.column.maxValue = 1.0f;
            s.column.format = &formatMidiCcResend;
            s.defaultValue = 0.0f;
            return s;
        }();
        return &kMidiCcResend;
    }
    return nullptr;
}

bool equalsIgnoreCaseAscii(std::string_view a, std::string_view lowerB) noexcept
{
    if (a.size() != lowerB.size())
        return false;
    for (std::size_t i = 0; i < a.size(); ++i)
    {
        char c = a[i];
        if (c >= 'A' && c <= 'Z')
            c = static_cast<char>(c - 'A' + 'a');
        if (c != lowerB[i])
            return false;
    }
    return true;
}

std::string_view trimAscii(std::string_view s) noexcept
{
    while (! s.empty() && (s.front() == ' ' || s.front() == '\t'))
        s.remove_prefix(1);
    while (! s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r'))
        s.remove_suffix(1);
    return s;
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
    // PR-D2 D-19: light theme removed; canonical dark TORAIZ PRO STUDIO always maps ui.theme to 0 (dark).
    if (key == "ui.theme")
        return 0.0f;
    // PR-D2 D-16: fail-closed developer mode when locked off by hardware/env policy.
    if (key == domain::system::kDeveloperModeKey && devModeLockedOff_)
        return 0.0f;
    const auto* s = resolveSetting(key);
    if (s == nullptr)
        return 0;
    if (bus_ != nullptr)
        if (const auto v = domain::system::projectSetting(bus_->project(), key, scope))
            return *v;
    if (const auto it = values_.find(std::pair<std::string_view, std::uint16_t> {key, scope}); it != values_.end())
        return it->second;
    return s->defaultAt(scope);
}

void SettingsValues::set(std::string_view key, std::uint16_t scope, float value)
{
    if (! std::isfinite(value))
        return;
    const auto* s = resolveSetting(key);
    if (s == nullptr)
        return;
    // PR-D2 D-19: silently normalize any legacy theme write to dark (0).
    if (key == "ui.theme")
        value = 0.0f;
    // PR-D2 D-16: fail-closed when locked off by hardware/env policy.
    if (key == domain::system::kDeveloperModeKey && devModeLockedOff_)
        value = 0.0f;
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

bool SettingsValues::sequenceFollow() const noexcept
{
    return get(domain::system::kSequenceFollowKey, 0) >= 0.5f;
}

void SettingsValues::setSequenceFollow(bool on)
{
    set(domain::system::kSequenceFollowKey, 0, on ? 1.0f : 0.0f);
}

bool SettingsValues::developerMode() const noexcept
{
    return ! devModeLockedOff_ && get(domain::system::kDeveloperModeKey, 0) >= 0.5f;
}

void SettingsValues::setDeveloperMode(bool on)
{
    set(domain::system::kDeveloperModeKey, 0, (! devModeLockedOff_ && on) ? 1.0f : 0.0f);
}

bool SettingsValues::masterLimiter() const noexcept
{
    return get(domain::system::kMasterLimiterKey, 0) >= 0.5f;
}

void SettingsValues::setMasterLimiter(bool on)
{
    set(domain::system::kMasterLimiterKey, 0, on ? 1.0f : 0.0f);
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
        const auto trimmed = trimAscii(line);
        if (trimmed.empty())
            continue;
        if (trimmed.size() > 1 && trimmed[0] == '@')
        {
            const auto space = trimmed.find(' ');
            if (space != std::string_view::npos && space > 1)
            {
                const auto tk = trimmed.substr(1, space - 1);
                if (tk == "ui.theme" || tk == "theme")
                    continue; // PR-D2 D-19: silently map legacy theme preferences to dark TORAIZ PRO STUDIO
                texts_[std::string(tk)] = std::string(trimmed.substr(space + 1));
            }
            continue;
        }
        // Tolerant legacy key=value theme line (e.g. "theme = light"): silently map to dark without warning.
        if (const auto eq = trimmed.find('='); eq != std::string_view::npos)
        {
            const auto k = trimAscii(trimmed.substr(0, eq));
            if (k == "theme" || k == "ui.theme")
            {
                values_[{"ui.theme", 0}] = 0.0f;
                continue;
            }
        }
        std::istringstream fields {std::string(trimmed)};
        std::string key;
        unsigned scope = 0;
        std::string rawValue;
        if (! (fields >> key))
            continue;
        // PR-D2 D-19: tolerate legacy "ui.theme 0 1" / "ui.theme 0 light" / "theme light" -> silently map to dark (0).
        if (key == "ui.theme" || key == "theme")
        {
            values_[{"ui.theme", 0}] = 0.0f;
            continue;
        }
        float value = 0.0f;
        const auto* s = resolveSetting(key);
        if (! (fields >> scope >> rawValue) || s == nullptr || scope > 0xffffu)
        {
            ++skipped;
            continue;
        }
        if (equalsIgnoreCaseAscii(rawValue, "true") || equalsIgnoreCaseAscii(rawValue, "on"))
            value = 1.0f;
        else if (equalsIgnoreCaseAscii(rawValue, "false") || equalsIgnoreCaseAscii(rawValue, "off"))
            value = 0.0f;
        else
        {
            std::istringstream num(rawValue);
            if (! (num >> value) || ! std::isfinite(value))
            {
                ++skipped;
                continue;
            }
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
