#include "app/SettingsValues.h"

#include "base/Log.h"
#include "domain/SystemSettings.h"
#include "edit/CommandBus.h"
#include "gui/screens/utility/SettingsColumns.h"
#include "params/Formatters.h"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <iterator>
#include <sstream>

namespace app
{
namespace utility = gui::screens::utility;

namespace
{
constexpr std::string_view kBrowseSortLabels[] = {"A\xE2\x86\x92Z", "Z\xE2\x86\x92" "A"};
constexpr std::string_view kBrowsePreviewMonitorLabels[] = {"Master + Headphones", "Headphones"};
constexpr std::string_view kBrowseLoadToLabels[] = {"TRACK", "SLICES", "FOLDER \xE2\x86\x92 TRACKS"};

constexpr params::EnumLabels lBrowseSort {kBrowseSortLabels, static_cast<int>(std::size(kBrowseSortLabels))};
constexpr params::EnumLabels lBrowsePreviewMonitor {kBrowsePreviewMonitorLabels,
                                                    static_cast<int>(std::size(kBrowsePreviewMonitorLabels))};
constexpr params::EnumLabels lBrowseLoadTo {kBrowseLoadToLabels, static_cast<int>(std::size(kBrowseLoadToLabels))};

utility::Setting makeBackendEnum(params::SettingId id, const params::EnumLabels& labels, float def) noexcept
{
    utility::Setting s {};
    s.id = id;
    s.key = params::toString(id);
    s.column.label = params::settingLabel(id);
    s.column.kind = gui::ColumnSpec::Kind::Enum;
    s.column.minValue = 0.0f;
    s.column.maxValue = static_cast<float>(labels.count - 1);
    s.column.format = &params::formatLabel;
    s.column.ctx = &labels;
    s.defaultValue = def;
    return s;
}

// Backend-owned browse preferences not bound in SettingsColumns.cpp (exhaustive switch without default).
const utility::Setting* findBackendSetting(params::SettingId id) noexcept
{
    switch (id)
    {
    case params::SettingId::BrowseSort:
    {
        static const utility::Setting kBrowseSort = makeBackendEnum(params::SettingId::BrowseSort, lBrowseSort, 0.0f);
        return &kBrowseSort;
    }
    case params::SettingId::BrowsePreview:
    {
        static const utility::Setting kBrowsePreview = []
        {
            utility::Setting s {};
            s.id = params::SettingId::BrowsePreview;
            s.key = params::toString(params::SettingId::BrowsePreview);
            s.column.label = params::settingLabel(params::SettingId::BrowsePreview);
            s.column.kind = gui::ColumnSpec::Kind::Bool;
            s.column.minValue = 0.0f;
            s.column.maxValue = 1.0f;
            s.column.format = &params::formatOffOn;
            s.defaultValue = 1.0f;
            return s;
        }();
        return &kBrowsePreview;
    }
    case params::SettingId::BrowsePreviewVolume:
    {
        static const utility::Setting kBrowsePreviewVolume = []
        {
            utility::Setting s {};
            s.id = params::SettingId::BrowsePreviewVolume;
            s.key = params::toString(params::SettingId::BrowsePreviewVolume);
            s.column.label = params::settingLabel(params::SettingId::BrowsePreviewVolume);
            s.column.kind = gui::ColumnSpec::Kind::Integer;
            s.column.minValue = 0.0f;
            s.column.maxValue = 127.0f;
            s.column.format = &params::formatInteger;
            s.defaultValue = 50.0f;
            return s;
        }();
        return &kBrowsePreviewVolume;
    }
    case params::SettingId::BrowsePreviewMonitor:
    {
        static const utility::Setting kBrowsePreviewMonitor =
            makeBackendEnum(params::SettingId::BrowsePreviewMonitor, lBrowsePreviewMonitor, 0.0f);
        return &kBrowsePreviewMonitor;
    }
    case params::SettingId::BrowseLoadTo:
    {
        static const utility::Setting kBrowseLoadTo =
            makeBackendEnum(params::SettingId::BrowseLoadTo, lBrowseLoadTo, 0.0f);
        return &kBrowseLoadTo;
    }
    case params::SettingId::MidiInClock:
    case params::SettingId::MidiInStartStop:
    case params::SettingId::MidiInNoteCc:
    case params::SettingId::MidiInSongPosition:
    case params::SettingId::MidiOutClock:
    case params::SettingId::MidiOutStartStop:
    case params::SettingId::MidiOutNoteCc:
    case params::SettingId::MidiOutSongPosition:
    case params::SettingId::MidiInChannel:
    case params::SettingId::MidiOutChannel:
    case params::SettingId::MidiSyncSource:
    case params::SettingId::MidiSyncPort:
    case params::SettingId::MidiClockLoss:
    case params::SettingId::MidiClockWhileStopped:
    case params::SettingId::MidiOutLatency:
    case params::SettingId::MidiPortIn:
    case params::SettingId::MidiPortMode:
    case params::SettingId::MidiCcResend:
    case params::SettingId::MidiPortOffset:
    case params::SettingId::SettingsLinkStartStop:
    case params::SettingId::PdjlMaster:
    case params::SettingId::PdjlSyncMode:
    case params::SettingId::PdjlAllowAllPlayers:
    case params::SettingId::SyncAudioOffset:
    case params::SettingId::SyncAudioSource:
    case params::SettingId::PadsVelocity:
    case params::SettingId::PadsVelocityCurve:
    case params::SettingId::PadsThreshold:
    case params::SettingId::PadsSensitivity:
    case params::SettingId::PadsModeSelectResponse:
    case params::SettingId::TransportMetronomeMonitor:
    case params::SettingId::TransportMetronomeVolume:
    case params::SettingId::TransportPreCount:
    case params::SettingId::TransportNudgeAmount:
    case params::SettingId::LampsBrightness:
    case params::SettingId::LampsMutedBrightness:
    case params::SettingId::SystemLcdBrightness:
    case params::SettingId::SystemScreenSaver:
    case params::SettingId::SystemAutoStandby:
    case params::SettingId::PlaybackSequenceFollow:
    case params::SettingId::SystemDeveloperMode:
    case params::SettingId::SceneBpmPolicy:
    case params::SettingId::ProjectResume:
    case params::SettingId::SettingsAutosave:
    case params::SettingId::UiTheme:
    case params::SettingId::UiScale:
    case params::SettingId::UiEnvAutoZoom:
    case params::SettingId::UiShowDsp:
    case params::SettingId::SceneSwitchMode:
    case params::SettingId::ArrangementLoop:
    case params::SettingId::RibbonApplyTo:
    case params::SettingId::RibbonRepeatZones:
    case params::SettingId::RibbonRepeatPriority:
    case params::SettingId::FxRestartLfoOnPlay:
    case params::SettingId::ExtEnabled:
    case params::SettingId::AudioHybrid:
    case params::SettingId::AudioBufferSize:
    case params::SettingId::AudioParityMode:
    case params::SettingId::AudioMasterLimiter:
    case params::SettingId::AudioHwLimiter:
    case params::SettingId::LiveInputLatency:
    case params::SettingId::AudioStretchBackend:
    case params::SettingId::AudioOutMain:
    case params::SettingId::AudioOutAssign34:
    case params::SettingId::AudioOutAssign56:
    case params::SettingId::AudioOutAssign78:
    case params::SettingId::AudioOutPhones:
    case params::SettingId::AudioOutAfsSend:
    case params::SettingId::AudioInAfsReturn:
    case params::SettingId::RibbonUserBottom:
    case params::SettingId::RibbonUserTop:
    case params::SettingId::Count_:
        return nullptr;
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

const utility::Setting* resolveSetting(params::SettingId id) noexcept
{
    if (const auto* s = utility::findSetting(id))
        return s;
    return findBackendSetting(id);
}
} // namespace

SettingsValues::SettingsValues(std::filesystem::path file) : file_(std::move(file))
{
    load();
}

const gui::ColumnSpec* SettingsValues::spec(params::SettingId id) const
{
    const auto* s = resolveSetting(id);
    return s != nullptr ? &s->column : nullptr;
}

const gui::ColumnSpec* SettingsValues::spec(std::string_view key) const
{
    const auto id = params::settingIdFromString(key);
    return id ? spec(*id) : nullptr;
}

float SettingsValues::get(params::SettingId id, std::uint16_t scope) const
{
    // PR-D2 D-19: light theme removed; canonical dark TORAIZ PRO STUDIO always maps ui.theme to 0 (dark).
    if (id == params::SettingId::UiTheme)
        return 0.0f;
    // PR-D2 D-16: fail-closed developer mode when locked off by hardware/env policy.
    if (id == params::SettingId::SystemDeveloperMode && devModeLockedOff_)
        return 0.0f;
    const auto* s = resolveSetting(id);
    if (s == nullptr)
        return 0.0f;
    if (bus_ != nullptr)
        if (const auto v = domain::system::projectSetting(bus_->project(), params::toString(id), scope))
            return *v;
    if (const auto it = values_.find({id, scope}); it != values_.end())
        return it->second;
    return s->defaultAt(scope);
}

float SettingsValues::get(std::string_view key, std::uint16_t scope) const
{
    const auto id = params::settingIdFromString(key);
    return id ? get(*id, scope) : 0.0f;
}

void SettingsValues::set(params::SettingId id, std::uint16_t scope, float value)
{
    if (! std::isfinite(value))
        return;
    const auto* s = resolveSetting(id);
    if (s == nullptr)
        return;
    // PR-D2 D-19: silently normalize any legacy theme write to dark (0).
    if (id == params::SettingId::UiTheme)
        value = 0.0f;
    // PR-D2 D-16: fail-closed when locked off by hardware/env policy.
    if (id == params::SettingId::SystemDeveloperMode && devModeLockedOff_)
        value = 0.0f;
    const float v = s->column.clamp(value);
    if (get(id, scope) == v)
        return;
    if (bus_ != nullptr && domain::system::setProjectSetting(*bus_, params::toString(id), scope, v))
        return;
    values_[{id, scope}] = v;
    unsaved_ = true;
    ++revision_;
    save();
}

void SettingsValues::set(std::string_view key, std::uint16_t scope, float value)
{
    if (const auto id = params::settingIdFromString(key))
        set(*id, scope, value);
}

bool SettingsValues::sequenceFollow() const noexcept
{
    return get(params::SettingId::PlaybackSequenceFollow, 0) >= 0.5f;
}

void SettingsValues::setSequenceFollow(bool on)
{
    set(params::SettingId::PlaybackSequenceFollow, 0, on ? 1.0f : 0.0f);
}

bool SettingsValues::developerMode() const noexcept
{
    return ! devModeLockedOff_ && get(params::SettingId::SystemDeveloperMode, 0) >= 0.5f;
}

void SettingsValues::setDeveloperMode(bool on)
{
    set(params::SettingId::SystemDeveloperMode, 0, (! devModeLockedOff_ && on) ? 1.0f : 0.0f);
}

bool SettingsValues::masterLimiter() const noexcept
{
    return get(params::SettingId::AudioMasterLimiter, 0) >= 0.5f;
}

void SettingsValues::setMasterLimiter(bool on)
{
    set(params::SettingId::AudioMasterLimiter, 0, on ? 1.0f : 0.0f);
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
                if (params::settingIdFromString(tk) == params::SettingId::UiTheme)
                    continue; // PR-D2 D-19: silently map legacy theme preferences to dark TORAIZ PRO STUDIO
                texts_[std::string(tk)] = std::string(trimmed.substr(space + 1));
            }
            continue;
        }
        // Tolerant legacy key=value theme line (e.g. "theme = light"): silently map to dark without warning.
        if (const auto eq = trimmed.find('='); eq != std::string_view::npos)
        {
            const auto k = trimAscii(trimmed.substr(0, eq));
            if (params::settingIdFromString(k) == params::SettingId::UiTheme)
            {
                values_[{params::SettingId::UiTheme, 0}] = 0.0f;
                continue;
            }
        }
        std::istringstream fields {std::string(trimmed)};
        std::string key;
        unsigned scope = 0;
        std::string rawValue;
        if (! (fields >> key))
            continue;
        const auto parsedId = params::settingIdFromString(key);
        if (! parsedId.has_value())
        {
            ++skipped;
            continue;
        }
        const auto settingId = *parsedId;
        // PR-D2 D-19: tolerate legacy "ui.theme 0 1" / "ui.theme 0 light" / "theme light" -> silently map to dark (0).
        if (settingId == params::SettingId::UiTheme)
        {
            values_[{params::SettingId::UiTheme, 0}] = 0.0f;
            continue;
        }
        float value = 0.0f;
        const auto* s = resolveSetting(settingId);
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
        values_[{settingId, static_cast<std::uint16_t>(scope)}] = s->column.clamp(value);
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
            out << params::toString(k.first) << ' ' << k.second << ' ' << v << '\n';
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
