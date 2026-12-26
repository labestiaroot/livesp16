#include "params/Params.h"

#include "model/Project.h"
#include "model/Reflect.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <limits>
#include <type_traits>

namespace params
{
namespace
{
// ---- Labels (manual wording; v1 EnumStrings for the ones the manual does not list)
constexpr std::string_view kOffOn[] = {"OFF", "ON"};
constexpr std::string_view kTrackTypeLabels[] = {"SAMPLE", "THRU", "MIDI", "AS-1", "PLUGIN"};
constexpr std::string_view kTriggerModeLabels[] = {"ONE SHOT", "GATE", "TOGGLE"};
constexpr std::string_view kMuteModeLabels[] = {"SOUND", "STEPS"};
constexpr std::string_view kOutputLabels[] = {"--", "OUT1-2", "OUT3-4", "OUT5-6", "OUT7-8", "1", "2",
                                              "3",  "4",      "5",      "6",      "7",      "8"};
constexpr std::string_view kSendOutputLabels[] = {"MASTER", "OUT1-2", "OUT3-4", "OUT5-6", "OUT7-8"};
constexpr std::string_view kHeadphoneLabels[] = {"MASTER", "OUT1-2", "OUT3-4", "OUT5-6", "OUT7-8", "1", "2",
                                                 "3",      "4",      "5",      "6",      "7",      "8"};
constexpr std::string_view kStretchLabels[] = {"OFF", "RESAMPLE", "MASTER TEMPO"};
constexpr std::string_view kCurveLabels[] = {"LINEAR", "CURVE"};
constexpr std::string_view kRetrigSpeedLabels[] = {"1/128", "1/96", "1/64", "1/48", "1/32", "1/16"};
constexpr std::string_view kShiftAreaLabels[] = {"BAR", "ALL"};
constexpr std::string_view kScaleLabels[] = {
    "CHROMATIC", "IONIAN",      "DORIAN",     "PHRYGIAN", "LYDIAN",   "MIXOLYDIAN", "AEOLIAN",   "LOCRIAN",
    "MAJ PENTA", "MIN PENTA",   "WHOLE TONE", "DIMINISH", "COMB DIM", "ALTERED",    "MAJ BLUES", "MIN BLUES",
    "BHAIRAV",   "GAMANASRAMA", "TODI",       "HAWAIIAN", "RYUKYU",   "MIYAKOBUSHI"};
constexpr std::string_view kLfoShapeLabels[] = {"SINE",   "TRIANGLE", "SAW UP",  "SAW",
                                                "SQUARE", "RANDOM",   "PULSE25", "PULSE12"};
constexpr std::string_view kLfoModeLabels[] = {"FREE", "TRIGGER", "ONE SHOT"};
constexpr std::string_view kLfoTriggerOnLabels[] = {"PAD", "STEP", "PAD & STEP"};
constexpr std::string_view kSyncTableLabels[] = {"STEPS", "MUSICAL"};
constexpr std::string_view kAssignModeLabels[] = {"M + 6CH", "8CH"};
constexpr std::string_view kFxModeLabels[] = {"BOTH", "SEND", "MASTER"};
constexpr std::string_view kQuantizeLabels[] = {"OFF", "STEP", "BEAT", "BAR", "PATTERN"};

// ---- Model value ↔ double
template <typename T> struct IsOptional : std::false_type
{
};
template <typename T> struct IsOptional<std::optional<T>> : std::true_type
{
};

template <typename T> double toParam(const T& v) noexcept
{
    if constexpr (IsOptional<T>::value)
        return v ? toParam(*v) : 0.0;
    else if constexpr (std::is_same_v<T, bool>)
        return v ? 1.0 : 0.0;
    else if constexpr (std::is_enum_v<T>)
        return static_cast<double>(static_cast<std::underlying_type_t<T>>(v));
    else
        return static_cast<double>(v);
}

template <typename T> void fromParam(T& out, double v) noexcept
{
    if constexpr (IsOptional<T>::value)
    {
        if (! std::isfinite(v) || v == 0.0)
            out.reset();
        else
        {
            typename T::value_type x{};
            fromParam(x, v);
            out = x;
        }
    }
    else if constexpr (std::is_same_v<T, bool>)
        out = std::isfinite(v) && v >= 0.5;
    else if constexpr (std::is_enum_v<T>)
    {
        using U = std::underlying_type_t<T>;
        if (! std::isfinite(v))
        {
            out = T{};
            return;
        }
        const double lo = static_cast<double>(std::numeric_limits<U>::min());
        const double hi = static_cast<double>(std::numeric_limits<U>::max());
        out = static_cast<T>(static_cast<U>(std::llround(std::clamp(v, lo, hi))));
    }
    else if constexpr (std::is_integral_v<T>)
    {
        if (! std::isfinite(v))
        {
            out = T{};
            return;
        }
        if constexpr (sizeof(T) < sizeof(long long))
        {
            const double lo = static_cast<double>(std::numeric_limits<T>::min());
            const double hi = static_cast<double>(std::numeric_limits<T>::max());
            out = static_cast<T>(std::llround(std::clamp(v, lo, hi)));
        }
        else if constexpr (std::is_signed_v<T>)
        {
            constexpr double kMin = -9223372036854775808.0; // -2^63, exact in IEEE 754 double
            constexpr double kMax = 9223372036854774784.0;  // 2^63 - 1024, largest double < 2^63
            if (v <= kMin)
                out = std::numeric_limits<T>::min();
            else if (v >= kMax)
                out = std::numeric_limits<T>::max();
            else
                out = static_cast<T>(std::llround(v));
        }
        else
        {
            constexpr double kMax = 18446744073709549568.0; // 2^64 - 2048, largest double < 2^64
            if (v <= 0.0)
                out = 0;
            else if (v >= kMax)
                out = std::numeric_limits<T>::max();
            else
                out = static_cast<T>(std::round(v));
        }
    }
    else if constexpr (std::is_floating_point_v<T>)
    {
        if (! std::isfinite(v))
        {
            out = T{};
            return;
        }
        const auto cast = static_cast<T>(v);
        out = std::isfinite(cast) ? cast : (v > 0.0 ? std::numeric_limits<T>::max() : std::numeric_limits<T>::lowest());
    }
    else
        out = std::isfinite(v) ? static_cast<T>(v) : T{};
}

// The param key fields.def gives a member.
template <typename Owner, typename T> constexpr std::string_view keyOf(T Owner::*member)
{
    std::string_view key{};
    model::forEachField<Owner>(
        [&](const auto& field)
        {
            if constexpr (std::is_same_v<typename std::decay_t<decltype(field)>::Type, T>)
                if (field.member == member)
                    key = field.param;
        });
    return key;
}

// ---- The table
#define APP_ROOT_Project(path)                                                                                         \
    .getProject = [](const model::Project& r) noexcept { return toParam(r.path); },                                    \
    .setProject = [](model::Project& r, double v) noexcept { fromParam(r.path, v); }
#define APP_ROOT_Scene(path)                                                                                           \
    .getScene = [](const model::Scene& r) noexcept { return toParam(r.path); },                                        \
    .setScene = [](model::Scene& r, double v) noexcept { fromParam(r.path, v); }
#define APP_ROOT_Track(path)                                                                                           \
    .getTrack = [](const model::Track& r) noexcept { return toParam(r.path); },                                        \
    .setTrack = [](model::Track& r, double v) noexcept { fromParam(r.path, v); }
#define APP_ON(Root, Owner, member, path) .bind = {APP_ROOT_##Root(path), .fieldKey = keyOf(&model::Owner::member)}
#define APP_LOCK_ONLY .bind = {}
#define APP_PARAM(Name, binding, ...) ParamSpec{.id = ParamId::Name, __VA_ARGS__, binding},

constexpr ParamSpec kSpecs[] = {
#include "params/catalogue.def"
};

#undef APP_PARAM
#undef APP_LOCK_ONLY
#undef APP_ON
#undef APP_ROOT_Track
#undef APP_ROOT_Scene
#undef APP_ROOT_Project

static_assert(std::size(kSpecs) == static_cast<std::size_t>(kParamCount));

// Every param key of fields.def, "" included.
constexpr std::string_view kFieldKeys[] = {
#define APP_MODEL_STRUCT(S)
#define APP_FIELD(S, m, tag, param) std::string_view{param},
#define APP_MODEL_END(S)
#include "model/fields.def"
#undef APP_MODEL_STRUCT
#undef APP_FIELD
#undef APP_MODEL_END
};

// ---- Compile-time checks: each returns the index of the first offending row (−1 = none), so the compiler's
// "the comparison reduces to (n == -1)" names the row.
constexpr int duplicateKey()
{
    for (std::size_t i = 0; i < std::size(kSpecs); ++i)
        for (std::size_t j = i + 1; j < std::size(kSpecs); ++j)
            if (kSpecs[i].key == kSpecs[j].key)
                return static_cast<int>(j);
    return -1;
}

constexpr bool rootMatches(const ParamSpec& s)
{
    const auto& b = s.bind;
    const int roots = (b.getProject != nullptr) + (b.getScene != nullptr) + (b.getTrack != nullptr);
    if (roots != 1)
        return false;
    switch (s.scope)
    {
    case ParamScope::Project:
        return b.getProject != nullptr && b.setProject != nullptr;
    case ParamScope::Scene:
        return b.getScene != nullptr && b.setScene != nullptr;
    case ParamScope::Track:
        return b.getTrack != nullptr && b.setTrack != nullptr;
    }
    return false;
}

constexpr int badBinding()
{
    for (std::size_t i = 0; i < std::size(kSpecs); ++i)
    {
        const auto& s = kSpecs[i];
        const bool ok = s.has(kLockOnly)
                            ? ! s.bind.bound() && s.has(kLockable)
                            : rootMatches(s) && ! s.bind.fieldKey.empty() && s.key.starts_with(s.bind.fieldKey);
        if (! ok)
            return static_cast<int>(i);
    }
    return -1;
}

// A fields.def key no parameter is bound to, or one given to two members.
constexpr int orphanFieldKey()
{
    for (std::size_t i = 0; i < std::size(kFieldKeys); ++i)
    {
        const auto key = kFieldKeys[i];
        if (key.empty())
            continue;
        bool used = false;
        for (const auto& s : kSpecs)
            used = used || s.bind.fieldKey == key;
        for (std::size_t j = i + 1; j < std::size(kFieldKeys); ++j)
            used = used && kFieldKeys[j] != key;
        if (! used)
            return static_cast<int>(i);
    }
    return -1;
}

// Every LockSlot is locked by exactly one parameter; kLockable ⇔ a lock slot.
constexpr int badLockSlot()
{
    for (int slot = 0; slot < model::kLockSlotCount; ++slot)
    {
        int n = 0;
        for (const auto& s : kSpecs)
            n += s.lockSlot && static_cast<int>(*s.lockSlot) == slot;
        if (n != 1)
            return slot;
    }
    for (std::size_t i = 0; i < std::size(kSpecs); ++i)
        if (kSpecs[i].has(kLockable) != kSpecs[i].lockSlot.has_value())
            return 1000 + static_cast<int>(i);
    return -1;
}

constexpr bool whole(double v)
{
    return static_cast<double>(static_cast<long long>(v)) == v;
}

constexpr int badRange()
{
    for (std::size_t i = 0; i < std::size(kSpecs); ++i)
    {
        const auto& s = kSpecs[i];
        bool ok = s.minValue < s.maxValue && s.defaultValue >= s.minValue && s.defaultValue <= s.maxValue &&
                  s.coarseStep > 0 && s.fineStep > 0 && s.modelScale > 0 && ! s.label.empty() &&
                  ! s.shortLabel.empty() && s.shortLabel.size() <= 8 && s.midiCc < 128;
        if (s.integral())
            ok = ok && whole(s.minValue) && whole(s.maxValue) && whole(s.defaultValue);
        if (s.type == ParamType::Enum || s.type == ParamType::Bool)
            ok = ok && static_cast<int>(s.enumLabels.size()) == s.enumCount();
        else
            ok = ok && s.enumLabels.empty();
        if (s.type == ParamType::Bool)
            ok = ok && s.minValue == 0 && s.maxValue == 1;
        if (s.specialValue)
            ok = ok && *s.specialValue >= s.minValue && *s.specialValue <= s.maxValue && ! s.specialLabel.empty();
        if (! ok)
            return static_cast<int>(i);
    }
    return -1;
}

constexpr int duplicateCc()
{
    for (std::size_t i = 0; i < std::size(kSpecs); ++i)
        for (std::size_t j = i + 1; j < std::size(kSpecs); ++j)
            if (kSpecs[i].midiCc >= 0 && kSpecs[i].midiCc == kSpecs[j].midiCc)
                return static_cast<int>(j);
    return -1;
}

static_assert(duplicateKey() == -1, "catalogue.def: two parameters share a key");
static_assert(badBinding() == -1,
              "catalogue.def: a binding's root is not its scope, its fields.def key is empty, or the key does not "
              "start with it (lock-only rows: no binding, kLockable)");
static_assert(orphanFieldKey() == -1, "fields.def: a param key no catalogue row is bound to, or one used twice");
static_assert(badLockSlot() == -1, "catalogue.def: a LockSlot without exactly one parameter, or kLockable without a "
                                   "lock slot (1000 + row)");
static_assert(badRange() == -1, "catalogue.def: a bad range, default, step, label count or short label");
static_assert(duplicateCc() == -1, "catalogue.def: two parameters share a MIDI CC");

// ---- Lookup tables
constexpr auto kByKey = []
{
    std::array<std::uint16_t, std::size(kSpecs)> order{};
    for (std::size_t i = 0; i < order.size(); ++i)
        order[i] = static_cast<std::uint16_t>(i);
    std::sort(order.begin(), order.end(),
              [](std::uint16_t a, std::uint16_t b) { return kSpecs[a].key < kSpecs[b].key; });
    return order;
}();

constexpr std::uint16_t kNone = 0xFFFF;

constexpr auto kByLock = []
{
    std::array<std::uint16_t, model::kLockSlotCount> table{};
    table.fill(kNone);
    for (std::size_t i = 0; i < std::size(kSpecs); ++i)
        if (kSpecs[i].lockSlot)
            table[static_cast<std::size_t>(*kSpecs[i].lockSlot)] = static_cast<std::uint16_t>(i);
    return table;
}();

constexpr auto kByCc = []
{
    std::array<std::uint16_t, 128> table{};
    table.fill(kNone);
    for (std::size_t i = 0; i < std::size(kSpecs); ++i)
        if (kSpecs[i].midiCc >= 0)
            table[static_cast<std::size_t>(kSpecs[i].midiCc)] = static_cast<std::uint16_t>(i);
    return table;
}();

const model::Scene* sceneOf(const model::Project& p, base::Scope s) noexcept
{
    return s.scene.valid() ? &p.scenes[static_cast<std::size_t>(s.scene.value())] : nullptr;
}

// Calls f(get, set, root) with the binding of the parameter's scope root, or returns `none` when the scope does not
// fit.
template <typename P, typename F, typename R>
R withRoot(P& project, const ParamSpec& s, base::Scope scope, R none, F&& f) noexcept
{
    constexpr bool writable = ! std::is_const_v<P>;
    using SceneT = std::conditional_t<writable, model::Scene, const model::Scene>;
    switch (s.scope)
    {
    case ParamScope::Project:
        return s.bind.getProject != nullptr ? f(s.bind.getProject, s.bind.setProject, project) : none;
    case ParamScope::Scene:
        if (! scope.scene.valid() || s.bind.getScene == nullptr)
            return none;
        return f(s.bind.getScene, s.bind.setScene,
                 static_cast<SceneT&>(project.scenes[static_cast<std::size_t>(scope.scene.value())]));
    case ParamScope::Track:
        if (! scope.scene.valid() || ! scope.track.valid() || s.bind.getTrack == nullptr)
            return none;
        return f(s.bind.getTrack, s.bind.setTrack,
                 project.scenes[static_cast<std::size_t>(scope.scene.value())]
                     .tracks[static_cast<std::size_t>(scope.track.value())]);
    }
    return none;
}

double toUnit(const ParamSpec& s, double model) noexcept
{
    const double v = model / s.modelScale;
    return s.integral() ? std::round(v) : v;
}

template <typename Root>
bool write(const ParamSpec& s, double (*get)(const Root&) noexcept, void (*put)(Root&, double) noexcept, Root& root,
           double value) noexcept
{
    const double before = get(root);
    put(root, s.clamp(value) * s.modelScale);
    return get(root) != before;
}
} // namespace

// ---- ParamSpec
double ParamSpec::clamp(double v) const noexcept
{
    if (std::isnan(v))
        return defaultValue;
    v = std::clamp(v, minValue, maxValue);
    return integral() ? std::round(v) : v;
}

double ParamSpec::step(double v, int detents, bool fine) const noexcept
{
    return clamp(clamp(v) + static_cast<double>(detents) * (fine ? fineStep : coarseStep));
}

double ParamSpec::normalised(double v) const noexcept
{
    return (clamp(v) - minValue) / (maxValue - minValue);
}

double ParamSpec::fromNormalised(double n) const noexcept
{
    return clamp(minValue + std::clamp(n, 0.0, 1.0) * (maxValue - minValue));
}

double ParamSpec::fromMidi(int cc) const noexcept
{
    const double c = std::clamp(cc, 0, 127);
    if (has(kBipolar) && minValue < 0 && maxValue > 0)
        return clamp(c >= 64 ? (c - 64) / 63.0 * maxValue : minValue * (64 - c) / 64.0);
    return clamp(minValue + c / 127.0 * (maxValue - minValue));
}

int ParamSpec::toMidi(double v) const noexcept
{
    v = clamp(v);
    double c;
    if (has(kBipolar) && minValue < 0 && maxValue > 0)
        c = v >= 0 ? 64 + v / maxValue * 63 : 64 - v / minValue * 64;
    else
        c = (v - minValue) / (maxValue - minValue) * 127;
    return std::clamp(static_cast<int>(std::lround(c)), 0, 127);
}

int ParamSpec::format(double v, char* buffer, int size) const noexcept
{
    static constexpr const char* kNotes[] = {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};
    v = clamp(v);
    char text[96];
    int n = 0;
    const auto put = [&](std::string_view word)
    {
        n = static_cast<int>(std::min(word.size(), sizeof text - 1));
        std::memcpy(text, word.data(), static_cast<std::size_t>(n));
        text[n] = '\0';
    };
    const char* sign = has(kBipolar) && v > 0 ? "+" : "";
    if (specialValue && v == *specialValue)
        put(specialLabel);
    else if ((type == ParamType::Enum || type == ParamType::Bool) && ! enumLabels.empty())
        put(enumLabels[static_cast<std::size_t>(std::clamp(static_cast<int>(v - minValue), 0, enumCount() - 1))]);
    else if (type == ParamType::Note)
    {
        const int note = static_cast<int>(v);
        const int pitchClass = ((note % 12) + 12) % 12;
        n = std::snprintf(text, sizeof text, "%s%d", kNotes[pitchClass], note / 12);
    }
    else if (type == ParamType::Continuous)
    {
        int decimals = 0;
        for (double scaled = fineStep; decimals < 4 && std::fabs(scaled - std::round(scaled)) > 1e-9; scaled *= 10)
            ++decimals;
        n = std::snprintf(text, sizeof text, "%s%.*f", sign, decimals, v);
    }
    else
        n = std::snprintf(text, sizeof text, "%s%lld", sign, static_cast<long long>(v));
    if (n < 0)
    {
        n = 0;
        text[0] = '\0';
    }
    std::size_t used = std::min<std::size_t>(static_cast<std::size_t>(n), sizeof(text) - 1);
    if (! unit.empty() && ! (specialValue && v == *specialValue))
    {
        const char* gap = unit == "%" ? "" : " ";
        const int extra =
            std::snprintf(text + used, sizeof(text) - used, "%s%.*s", gap, static_cast<int>(unit.size()), unit.data());
        if (extra > 0)
            used = std::min<std::size_t>(used + static_cast<std::size_t>(extra), sizeof(text) - 1);
    }
    if (buffer != nullptr && size > 0)
    {
        const std::size_t copied = std::min<std::size_t>(used, static_cast<std::size_t>(size - 1));
        std::memcpy(buffer, text, copied);
        buffer[copied] = '\0';
    }
    return static_cast<int>(used);
}

// ---- Lookups
const ParamSpec& spec(ParamId id) noexcept
{
    const auto idx = static_cast<std::size_t>(id);
    return idx < std::size(kSpecs) ? kSpecs[idx] : kSpecs[0];
}

std::span<const ParamSpec> catalogue() noexcept
{
    return kSpecs;
}

const ParamSpec* find(std::string_view key) noexcept
{
    const auto it = std::lower_bound(kByKey.begin(), kByKey.end(), key,
                                     [](std::uint16_t i, std::string_view k) { return kSpecs[i].key < k; });
    return it != kByKey.end() && kSpecs[*it].key == key ? &kSpecs[*it] : nullptr;
}

const ParamSpec* forLock(model::LockSlot slot) noexcept
{
    const auto i = static_cast<std::size_t>(slot);
    return i < kByLock.size() && kByLock[i] != kNone ? &kSpecs[kByLock[i]] : nullptr;
}

const ParamSpec* forMidiCc(int cc) noexcept
{
    return cc >= 0 && cc < 128 && kByCc[static_cast<std::size_t>(cc)] != kNone
               ? &kSpecs[kByCc[static_cast<std::size_t>(cc)]]
               : nullptr;
}

// ---- Model access
std::optional<double> get(const model::Track& track, ParamId id) noexcept
{
    const auto& s = spec(id);
    if (s.scope != ParamScope::Track || s.bind.getTrack == nullptr)
        return std::nullopt;
    return toUnit(s, s.bind.getTrack(track));
}

bool set(model::Track& track, ParamId id, double value) noexcept
{
    const auto& s = spec(id);
    if (s.scope != ParamScope::Track || s.bind.setTrack == nullptr)
        return false;
    return write(s, s.bind.getTrack, s.bind.setTrack, track, value);
}

std::optional<double> get(const model::Scene& scene, ParamId id) noexcept
{
    const auto& s = spec(id);
    if (s.scope != ParamScope::Scene || s.bind.getScene == nullptr)
        return std::nullopt;
    return toUnit(s, s.bind.getScene(scene));
}

bool set(model::Scene& scene, ParamId id, double value) noexcept
{
    const auto& s = spec(id);
    if (s.scope != ParamScope::Scene || s.bind.setScene == nullptr)
        return false;
    return write(s, s.bind.getScene, s.bind.setScene, scene, value);
}

std::optional<double> get(const model::Project& project, ParamId id, base::Scope scope) noexcept
{
    const auto& s = spec(id);
    switch (s.scope)
    {
    case ParamScope::Project:
        if (s.bind.getProject == nullptr)
            return std::nullopt;
        return toUnit(s, s.bind.getProject(project));
    case ParamScope::Scene:
        if (const auto* scene = sceneOf(project, scope))
            return get(*scene, id);
        return std::nullopt;
    case ParamScope::Track:
        if (const auto* scene = sceneOf(project, scope); scene != nullptr && scope.track.valid())
            return get(scene->tracks[static_cast<std::size_t>(scope.track.value())], id);
        return std::nullopt;
    }
    return std::nullopt;
}

std::optional<double> getRaw(const model::Project& project, ParamId id, base::Scope scope) noexcept
{
    return withRoot(project, spec(id), scope, std::optional<double>{},
                    [](auto get, auto, const auto& root) { return std::optional<double>{get(root)}; });
}

bool setRaw(model::Project& project, ParamId id, base::Scope scope, double modelValue) noexcept
{
    return withRoot(project, spec(id), scope, false,
                    [modelValue](auto get, auto put, auto& root)
                    {
                        const double before = get(root);
                        put(root, modelValue);
                        return get(root) != before;
                    });
}

bool set(model::Project& project, ParamId id, base::Scope scope, double value) noexcept
{
    const auto& s = spec(id);
    switch (s.scope)
    {
    case ParamScope::Project:
        return s.bind.setProject != nullptr && write(s, s.bind.getProject, s.bind.setProject, project, value);
    case ParamScope::Scene:
        return scope.scene.valid() && set(project.scenes[static_cast<std::size_t>(scope.scene.value())], id, value);
    case ParamScope::Track:
        return scope.scene.valid() && scope.track.valid() &&
               set(project.scenes[static_cast<std::size_t>(scope.scene.value())]
                       .tracks[static_cast<std::size_t>(scope.track.value())],
                   id, value);
    }
    return false;
}
} // namespace params
