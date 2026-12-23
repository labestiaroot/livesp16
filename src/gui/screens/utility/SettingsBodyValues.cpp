#include "gui/screens/utility/SettingsBody.h"

#include "base/Limits.h"
#include "gui/popups/InputSourcesView.h"
#include "gui/popups/SourcePicker.h"
#include "viewmodel/FeedsView.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace gui::screens::utility
{
namespace
{
int formatStorage(std::uint64_t freeBytes, std::uint64_t totalBytes, char* buf, std::size_t size) noexcept
{
    constexpr std::uint64_t kGiB = 1024ULL * 1024ULL * 1024ULL;
    constexpr std::uint64_t kMiB = 1024ULL * 1024ULL;
    if (totalBytes >= kGiB)
        return std::snprintf(buf, size, "%.1f GB FREE / %.1f GB",
                             static_cast<double>(freeBytes) / static_cast<double>(kGiB),
                             static_cast<double>(totalBytes) / static_cast<double>(kGiB));
    return std::snprintf(buf, size, "%llu MB FREE / %llu MB", static_cast<unsigned long long>(freeBytes / kMiB),
                         static_cast<unsigned long long>(totalBytes / kMiB));
}
} // namespace
// The EXPERIMENTAL tag (v2) at the right of the value, in the warning colour, also while the value is edited:
// SYNC SOURCE SELECT on AUDIO IN, an external AUDIO INTERFACE, HYBRID on.
bool SettingsBody::experimental(const SettingsRow& row, float v) const
{
    if (row.kind != SettingsRow::Kind::Value)
        return false;
    const int o = static_cast<int>(std::lround(v));
    switch (row.bind.store)
    {
    case Binding::Store::Sync:
        return o >= 0 && o < static_cast<int>(syncPorts_.size()) &&
               syncPorts_[static_cast<std::size_t>(o)] == kSyncAudioIn;
    case Binding::Store::Interface:
        return o != 0;
    case Binding::Store::None:
    case Binding::Store::Param:
    case Binding::Store::Choice:
    case Binding::Store::Pitch:
    case Binding::Store::MidiRack:
        return o != 0 && row.bind.settingId == params::SettingId::AudioHybrid;
    }
    return false;
}

// AUDIO IN SOURCE's code (L+R summed is not offered to an input tap: LINE IN).
int SettingsBody::audioInSource() const
{
    const auto key = params::toString(params::SettingId::SyncAudioSource);
    if (values().spec(key) == nullptr)
        return popups::kSourceLine;
    const int code = popups::clampSource(static_cast<int>(std::lround(values().get(key, 0))));
    return code == popups::kSourceLineSum ? popups::kSourceLine : code;
}

// SYNC SOURCE SELECT (manual 1.60 p.13): INTERNAL / PRO DJ LINK / AUDIO IN / DIN MIDI / USB MIDI whatever is
// connected (SYNC PORT 1 = DIN, 2 = USB), then any further port by name (ours), and a SYNC PORT saved for a port
// that is not there now. PRO DJ LINK (midi.syncSource 2) and AUDIO IN (3, v2: the beat of the monitored input)
// are offered where the setting has those values (LINK, SYN-014, is P2).
void SettingsBody::makeSyncOptions()
{
    syncOptions_.assign(1, "INTERNAL");
    syncPorts_.assign(1, 0);
    if (const auto* spec = values().spec("midi.syncSource"); spec != nullptr && spec->maxValue >= 2)
    {
        syncOptions_.push_back("PRO DJ LINK");
        syncPorts_.push_back(kSyncProDjLink);
    }
    if (const auto* spec = values().spec("midi.syncSource"); spec != nullptr && spec->maxValue >= 3)
    {
        syncOptions_.push_back("AUDIO IN");
        syncPorts_.push_back(kSyncAudioIn);
    }
    for (int p = 1; p <= 2; ++p)
    {
        syncOptions_.push_back(p == 1 ? "DIN MIDI" : "USB MIDI");
        syncPorts_.push_back(p);
    }
    const auto* v = view();
    int saved = 0;
    if (values().spec("midi.syncPort") != nullptr)
        saved = static_cast<int>(std::lround(values().get("midi.syncPort", 0)));
    for (int p = 3; p <= kMaxPorts; ++p)
    {
        const auto i = static_cast<std::size_t>(p - 1);
        const bool named = v != nullptr && i < v->midiPorts.size() && ! v->midiPorts[i].empty();
        if (! named && p != saved)
            continue;
        syncOptions_.push_back("MIDI CLOCK (" + (named ? v->midiPorts[i] : "PORT " + std::to_string(p)) + ")");
        syncPorts_.push_back(p);
    }
}

// AUDIO INTERFACE (external USB audio interface plan §4.1): INTERNAL, the connected interfaces by name, and the
// saved one when it is not connected.
int SettingsBody::interfaceCount() const
{
    const auto* v = view();
    if (v == nullptr || v->interfaces.empty())
        return 1;
    return static_cast<int>(v->interfaces.size()) + (v->interfaces.front().key.empty() ? 0 : 1);
}

std::string_view SettingsBody::interfaceLabel(int i) const
{
    const auto* v = view();
    if (v == nullptr || v->interfaces.empty())
        return "INTERNAL";
    const int offset = v->interfaces.front().key.empty() ? 0 : 1;
    if (i < offset)
        return "INTERNAL";
    const int last = static_cast<int>(v->interfaces.size()) - 1;
    return v->interfaces[static_cast<std::size_t>(std::clamp(i - offset, 0, last))].label;
}

int SettingsBody::interfaceIndex() const
{
    const auto* v = view();
    if (v == nullptr || v->interfaces.empty())
        return 0;
    const int offset = v->interfaces.front().key.empty() ? 0 : 1;
    for (std::size_t i = 0; i < v->interfaces.size(); ++i)
        if (v->interfaces[i].key == v->interfaceKey)
            return static_cast<int>(i) + offset;
    return 0;
}

bool SettingsBody::available(const SettingsRow& row) const
{
    if (row.disabled || row.devStage)
        return false;
    switch (row.kind)
    {
    case SettingsRow::Kind::Header:
        return false;
    case SettingsRow::Kind::Info:
        return true;
    case SettingsRow::Kind::Action:
        if (startsWith(row.action, "library.remove:"))
        {
            const auto* v = view();
            if (v == nullptr)
                return false;
            const std::string_view target = std::string_view(row.action).substr(15);
            return std::find(v->savedLocations.begin(), v->savedLocations.end(), target) != v->savedLocations.end();
        }
        return ! row.opens.empty() || ! row.action.empty();
    case SettingsRow::Kind::Value:
        if (row.bind.store == Binding::Store::Interface || row.bind.store == Binding::Store::MidiRack)
            return true;
        if (row.bind.store == Binding::Store::None || row.bind.spec == nullptr)
            return false;
        if (row.needs == "sync.link")
            return false; // SYNC SOURCE has no LINK option yet (SYN-014, P2)
        if (row.needs == "midi.port")
        {
            const auto* v = view();
            return v != nullptr && ! v->midiPorts.empty(); // MIDI output latency needs a MIDI output port
        }
        return true;
    }
    return false;
}

bool SettingsBody::focusable(int i) const
{
    if (i < 0 || i >= static_cast<int>(rows_.size()))
        return false;
    return available(rows_[static_cast<std::size_t>(i)]);
}

// PITCH RANGE: the option of a symmetric ±N range, −1 for an asymmetric one (an imported project).
int SettingsBody::pitchOption() const
{
    const long top = std::lround(values().get("ribbon.pitchTop", 0));
    const long bottom = std::lround(values().get("ribbon.pitchBottom", 0));
    if (top != -bottom || top % 100 != 0)
        return -1;
    for (int i = 0; i < static_cast<int>(std::size(kPitchOptions)); ++i)
        if (kPitchOptions[i] * 100 == top)
            return i;
    return -1;
}

float SettingsBody::currentValue(const SettingsRow& row) const
{
    const auto& b = row.bind;
    switch (b.store)
    {
    case Binding::Store::None:
        return 0;
    case Binding::Store::Interface:
        return static_cast<float>(interfaceIndex());
    case Binding::Store::MidiRack:
        return static_cast<float>(midiMapRack_);
    case Binding::Store::Param:
        return values().get(b.key, b.scope);
    case Binding::Store::Pitch:
        return static_cast<float>(pitchOption());
    case Binding::Store::Choice:
    {
        int v = static_cast<int>(std::lround(values().get(b.key, b.scope)));
        if (b.settingId == params::SettingId::MidiPortMode) // a value the port cannot take shows as what it means
            v = legalPortMode(b.scope, v);
        for (std::size_t o = 0; o < b.choices.size(); ++o)
            if (b.choices[o].value == v)
                return static_cast<float>(o);
        return 0;
    }
    case Binding::Store::Sync:
    {
        const float source = values().get(b.key, 0);
        if (source < 0.5f)
            return 0;
        const int pi =
            source > 2.5f ? kSyncAudioIn
            : source > 1.5f
                ? kSyncProDjLink
                : static_cast<int>(std::lround(values().get(params::toString(params::SettingId::MidiSyncPort), 0)));
        const auto it = std::find(syncPorts_.begin(), syncPorts_.end(), pi);
        return it != syncPorts_.end() ? static_cast<float>(it - syncPorts_.begin()) : 1.0f;
    }
    }
    return 0;
}

int SettingsBody::optionCount(const SettingsRow& row) const
{
    const auto& b = row.bind;
    switch (b.store)
    {
    case Binding::Store::Sync:
        return static_cast<int>(syncOptions_.size());
    case Binding::Store::Interface:
        return interfaceCount();
    case Binding::Store::Choice:
        return static_cast<int>(b.choices.size());
    case Binding::Store::Pitch:
        return static_cast<int>(std::size(kPitchOptions));
    case Binding::Store::MidiRack:
        return base::kRacks;
    case Binding::Store::Param:
    {
        const bool list = b.spec->kind == ColumnSpec::Kind::Enum || b.spec->kind == ColumnSpec::Kind::Bool ||
                          b.settingId == params::SettingId::MidiInChannel ||
                          b.settingId == params::SettingId::MidiOutChannel || b.key == "midi.in.rackChannel" ||
                          b.key == "midi.out.rackChannel" || b.key == "midi.in.rackTrackChannel" ||
                          b.key == "midi.out.rackTrackChannel";
        return list ? static_cast<int>(std::lround(b.spec->maxValue - b.spec->minValue)) + 1 : 0;
    }
    case Binding::Store::None:
        break;
    }
    return 0;
}

float SettingsBody::stepValue(const SettingsRow& row, float v, int detents, bool fine) const
{
    const auto& b = row.bind;
    if (b.store == Binding::Store::Param)
        return b.spec->step(v, detents, fine);
    if (b.store == Binding::Store::Pitch && v < 0)
        v = 0; // an imported asymmetric range: the first turn lands on ±2 (option 1)
    return static_cast<float>(std::clamp(static_cast<int>(std::lround(v)) + detents, 0, optionCount(row) - 1));
}

int SettingsBody::valueText(const SettingsRow& row, float v, char* buf, int n) const
{
    buf[0] = 0;
    const auto size = static_cast<std::size_t>(n);
    if (row.devStage)
        return std::snprintf(buf, size, "DEV STAGE");
    if (row.kind == SettingsRow::Kind::Info || row.kind == SettingsRow::Kind::Action)
        return infoText(row.info, buf, n);
    if (row.kind != SettingsRow::Kind::Value)
        return 0;
    const auto& b = row.bind;
    auto put = [&](std::string_view s)
    { return std::snprintf(buf, size, "%.*s", static_cast<int>(s.size()), s.data()); };
    switch (b.store)
    {
    case Binding::Store::Interface:
        return put(interfaceLabel(static_cast<int>(std::lround(v))));
    case Binding::Store::None:
        return put(kDash);
    case Binding::Store::Sync:
    {
        const auto i = static_cast<std::size_t>(
            std::clamp(static_cast<int>(std::lround(v)), 0, static_cast<int>(syncOptions_.size()) - 1));
        return put(syncOptions_[i]);
    }
    case Binding::Store::Choice:
    {
        const int last = static_cast<int>(b.choices.size()) - 1;
        return put(b.choices[static_cast<std::size_t>(std::clamp(static_cast<int>(std::lround(v)), 0, last))].label);
    }
    case Binding::Store::Pitch:
    {
        const int o = static_cast<int>(std::lround(v));
        if (o >= 0)
        {
            const int semis = kPitchOptions[std::clamp(o, 0, static_cast<int>(std::size(kPitchOptions)) - 1)];
            return std::snprintf(buf, size, semis == 1 ? "%d Bipolar Semitone" : "%d Bipolar Semitones", semis);
        }
        // An imported asymmetric range (utility.md): "−200 / +700 cents".
        return std::snprintf(buf, size, "\xE2\x88\x92%ld / +%ld cents",
                             -std::lround(values().get("ribbon.pitchBottom", 0)),
                             std::lround(values().get("ribbon.pitchTop", 0)));
    }
    case Binding::Store::MidiRack:
    {
        const int r0 = std::clamp(static_cast<int>(std::lround(v)), 0, base::kRacks - 1);
        return std::snprintf(buf, size, "R%02d", r0 + 1);
    }
    case Binding::Store::Param:
        return std::max(0, b.spec->formatValue(v, buf, n));
    }
    return 0;
}

int SettingsBody::infoText(const std::string& source, char* buf, int n) const
{
    const auto size = static_cast<std::size_t>(n);
    const auto* v = view();
    auto put = [&](std::string_view s)
    {
        if (s.empty())
            s = kDash;
        return std::snprintf(buf, size, "%.*s", static_cast<int>(s.size()), s.data());
    };
    if (source.empty())
        return 0;
    if (source[0] == '=')
        return put(std::string_view(source).substr(1));
    if (source == "version")
        return put(v != nullptr ? std::string_view(v->version) : std::string_view());
    if (startsWith(source, "sys."))
    {
        const auto* sysInfo =
            host_ != nullptr ? host_->viewAs<viewmodel::SystemInfoTelemetry>(viewmodel::kSystemInfoView) : nullptr;
        if (source == "sys.internalStorage")
        {
            if (sysInfo == nullptr || sysInfo->internalTotalBytes == 0)
                return put(kDash);
            return formatStorage(sysInfo->internalFreeBytes, sysInfo->internalTotalBytes, buf, size);
        }
        if (source == "sys.usbStorage")
        {
            if (sysInfo == nullptr || ! sysInfo->usbMounted || sysInfo->usbTotalBytes == 0)
                return put("NOT MOUNTED");
            return formatStorage(sysInfo->usbFreeBytes, sysInfo->usbTotalBytes, buf, size);
        }
        if (source == "sys.ram")
        {
            if (sysInfo == nullptr || sysInfo->ramTotalBytes == 0)
                return put(kDash);
            constexpr std::uint64_t kMiB = 1024ULL * 1024ULL;
            return std::snprintf(buf, size, "%llu / %llu MiB",
                                 static_cast<unsigned long long>(sysInfo->ramFreeBytes / kMiB),
                                 static_cast<unsigned long long>(sysInfo->ramTotalBytes / kMiB));
        }
        if (source == "sys.dspLoad")
        {
            if (sysInfo == nullptr)
                return put(kDash);
            const float pct = std::isfinite(sysInfo->dspLoadPct) ? std::max(0.0f, sysInfo->dspLoadPct) : 0.0f;
            return std::snprintf(buf, size, "%.1f%%", static_cast<double>(pct));
        }
        if (source == "sys.activeVoices")
        {
            if (sysInfo == nullptr)
                return put(kDash);
            return std::snprintf(buf, size, "%u / %u", static_cast<unsigned>(sysInfo->activeVoices),
                                 static_cast<unsigned>(sysInfo->maxVoices));
        }
        if (source == "sys.activeChains")
        {
            if (sysInfo == nullptr)
                return put(kDash);
            return std::snprintf(buf, size, "%u / %u", static_cast<unsigned>(sysInfo->activeChains),
                                 static_cast<unsigned>(sysInfo->maxChains));
        }
        return put(kDash);
    }
    if (source == "audio.device")
        return put(v != nullptr ? std::string_view(v->audioDevice) : std::string_view());
    if (source == "audio.format")
        return put(v != nullptr ? std::string_view(v->audioFormat) : std::string_view());
    if (source == "audio.inputs")
        return put(v != nullptr ? std::string_view(v->inputs) : std::string_view());
    if (source == "audio.filter")
        return put(v != nullptr ? std::string_view(v->filter) : std::string_view());
    if (source == "audio.usb.state")
        return put(v != nullptr ? std::string_view(v->interfaceState) : std::string_view());
    if (source == "audio.usb.latency")
        return put(v != nullptr ? std::string_view(v->interfaceLatency) : std::string_view());
    if (source == "audio.usb.drift")
        return put(v != nullptr ? std::string_view(v->interfaceDrift) : std::string_view());
    if (source == "audio.usb.drops")
        return put(v != nullptr ? std::string_view(v->interfaceDrops) : std::string_view());
    if (source == "audio.usb.routing")
        return put(v != nullptr ? std::string_view(v->interfaceRouting) : std::string_view());
    if (source == "sync.audioSource") // "LINE IN", "USB 3/4 · Scarlett 8i6 USB", "… (NOT CONNECTED)"
    {
        const int code = audioInSource();
        const auto* inputs = host_->viewAs<popups::InputSourcesView>(popups::kInputSourcesView);
        char shortText[24];
        popups::sourceShort(code, shortText, sizeof shortText, popups::SourceUse::Monitor);
        const bool usb = popups::decodeSource(code).usb;
        const bool present = popups::sourcePresent(inputs, code, popups::SourceUse::Monitor);
        const std::string_view device = usb && inputs != nullptr ? std::string_view(inputs->interfaceName) : "";
        return std::snprintf(buf, size, "%s%s%.*s%s", shortText, device.empty() ? "" : " \xC2\xB7 ",
                             static_cast<int>(device.size()), device.data(), present ? "" : " (NOT CONNECTED)");
    }
    if (source == "controllers")
    {
        const int c = v != nullptr ? v->controllers : -1;
        return c < 0 ? put(kDash) : std::snprintf(buf, size, "%d connected", c);
    }
    if (source == "library.count")
    {
        const auto l = v != nullptr ? v->libraryLocations.size() : 0;
        return std::snprintf(buf, size, "%zu location%s", l, l == 1 ? "" : "s");
    }
    if (source == "midi.count")
    {
        const auto l = v != nullptr ? v->midiPorts.size() : 0;
        return std::snprintf(buf, size, "%zu port%s", l, l == 1 ? "" : "s");
    }
    return 0;
}
} // namespace gui::screens::utility
