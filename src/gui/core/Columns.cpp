#include "gui/core/Columns.h"

#include "gui/popups/InputSourcesView.h"
#include "params/Display.h"
#include "params/Params.h"

#include "base/Compiler.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>

namespace gui::columns
{
namespace
{
using params::ParamType;

int put(char* buf, int n, const char* fmt, ...) APP_PRINTF_FORMAT(3, 4);
int put(char* buf, int n, const char* fmt, ...)
{
    std::va_list args;
    va_start(args, fmt);
    const int r = std::vsnprintf(buf, static_cast<std::size_t>(n > 0 ? n : 0), fmt, args);
    va_end(args);
    return r;
}

// ---- display formats (v1 core/params/catalogue/*.cpp wording)
int formatPan(const void*, float v, char* buf, int n) noexcept
{
    const long p = std::lround(v);
    if (p == 0)
        return put(buf, n, "C");
    return put(buf, n, "%c%ld", p < 0 ? 'L' : 'R', p < 0 ? -p : p);
}

int formatPitch(const void*, float v, char* buf, int n) noexcept
{
    if (std::fabs(v) < 0.05f)
        return put(buf, n, "0.0");
    return put(buf, n, "%+.1f", static_cast<double>(v));
}

// AMP ENVELOPE times (v1 core/params/catalogue/ampenv.cpp): the model's time law, "0 ms" … "32.0 s", "INF".
namespace env = ::params::display::ampenv;
template <env::EnvStage S> int formatEnv(const void*, float v, char* buf, int n) noexcept
{
    return env::formatEnvTime(S, env::clampIndex(S, v), false, buf, n);
}

// LFO SPEED (free: Hz from the model's law; the LFO screen shows the SYNC division itself) and PHASE OFFSET (°).
namespace lfo = ::params::display::lfo;
int formatLfoSpeed(const void*, float v, char* buf, int n) noexcept
{
    const float hz = lfo::speedHz(v);
    return put(buf, n, hz < 1.0f ? "%.2f Hz" : (hz < 10.0f ? "%.1f Hz" : "%.0f Hz"), static_cast<double>(hz));
}
int formatLfoPhase(const void*, float v, char* buf, int n) noexcept // 0–127 → 0°…357°
{
    return put(buf, n, "%d\xC2\xB0", static_cast<int>(lfo::phase01(v) * 360.0f + 0.5f));
}

// The catalogue row's text (enums, special values, notes), without the unit.
int formatSpec(const void* ctx, float v, char* buf, int n) noexcept
{
    const auto& s = *static_cast<const params::ParamSpec*>(ctx);
    if (! s.unit.empty() && s.type != ParamType::Enum && s.type != ParamType::Bool &&
        ! (s.specialValue && static_cast<double>(v) == *s.specialValue))
    {
        auto copy = s;
        copy.unit = {};
        return copy.format(static_cast<double>(v), buf, n);
    }
    return s.format(static_cast<double>(v), buf, n);
}

// v1 ParamSpec::formatValue's defaults: Integer "%ld", Bool OFF / ON, Continuous "%.1f".
int formatInteger(const void*, float v, char* buf, int n) noexcept
{
    return put(buf, n, "%ld", std::lround(v));
}
int formatContinuous(const void*, float v, char* buf, int n) noexcept
{
    return put(buf, n, "%.1f", static_cast<double>(v));
}

// MIDI NOTE LENGTH in steps (v1 midi.cpp formatSteps).
int formatSteps(const void*, float v, char* buf, int n) noexcept
{
    return put(buf, n, "%.2f", static_cast<double>(v));
}

// PAD COLOR names (v1 track.cpp colourLabels, model::PaletteColour order).
constexpr std::string_view kColourNames[] = {"RED",    "VERMILION", "ORANGE", "AMBER", "GOLD",     "YELLOW",
                                             "LIME",   "GREEN",     "JADE",   "CYAN",  "SKY BLUE", "PERIWINKLE",
                                             "VIOLET", "ORCHID",    "PINK",   "ROSE"};
int formatPadColour(const void*, float v, char* buf, int n) noexcept
{
    const auto i = static_cast<std::size_t>(
        std::clamp(static_cast<int>(std::lround(v)), 0, static_cast<int>(std::size(kColourNames)) - 1));
    return put(buf, n, "%.*s", static_cast<int>(kColourNames[i].size()), kColourNames[i].data());
}

// MUTE MODE (v1 mixer.cpp muteModeLabels).
int formatMuteMode(const void*, float v, char* buf, int n) noexcept
{
    return put(buf, n, "%s", std::lround(v) != 0 ? "STOP STEPS" : "STOP SOUND");
}

// THRU SOURCE (track.input): "LINE IN L", "LINE IN L+R", "USB 3/4", "USB 5" instead of the code.
int formatThruSource(const void*, float v, char* buf, int n) noexcept
{
    return popups::sourceShort(static_cast<int>(std::lround(v)), buf, n);
}

struct Override
{
    std::string_view key;
    int (*format)(const void*, float, char*, int) noexcept; // null: the default
    bool asEnum = false;      // a Bool v1 drew as an enum (the ‹ › track): v1 typed it Enum OFF / ON
    std::string_view label{}; // v1's caption where the catalogue's differs
};
// Keys whose display differs from the defaults (v1 .format functions and v1 parameter types).
constexpr Override kOverrides[] = {
    {"env.attack", &formatEnv<env::EnvStage::Attack>},
    {"env.hold", &formatEnv<env::EnvStage::Hold>},
    {"env.release", &formatEnv<env::EnvStage::Release>},
    {"env.velocitySensitive", nullptr, true},
    {"lfo.phase", &formatLfoPhase},
    {"lfo.speed", &formatLfoSpeed},
    {"playback.loop", nullptr, true},
    {"playback.pitch", &formatPitch},
    {"midi.cc1.p3", nullptr, false, "PARAM 3"},
    {"midi.cc1.p4", nullptr, false, "PARAM 4"},
    {"midi.cc1.p5", nullptr, false, "PARAM 5"},
    {"midi.cc1.p6", nullptr, false, "PARAM 6"},
    {"midi.cc2.p1", nullptr, false, "PARAM 1"},
    {"midi.cc2.p2", nullptr, false, "PARAM 2"},
    {"midi.cc2.p3", nullptr, false, "PARAM 3"},
    {"midi.cc2.p4", nullptr, false, "PARAM 4"},
    {"midi.cc2.p5", nullptr, false, "PARAM 5"},
    {"midi.cc2.p6", nullptr, false, "PARAM 6"},
    {"midi.length", &formatSteps},
    {"midi.note", nullptr, false, "NOTE 1"},
    {"midi.note2", nullptr, false, "NOTE 2"},
    {"midi.note3", nullptr, false, "NOTE 3"},
    {"midi.note4", nullptr, false, "NOTE 4"},
    {"midi.scale.root", nullptr, false, "ROOT"},
    {"track.choke", nullptr, true},
    {"track.colour", &formatPadColour, true},
    {"track.input", &formatThruSource, true},
    {"track.motionRec", nullptr, true},
    {"track.muteMode", &formatMuteMode},
    {"track.pan", &formatPan},
};

ColumnSpec make(const params::ParamSpec& s) noexcept
{
    ColumnSpec c;
    c.label = s.label;
    switch (s.type)
    {
    case ParamType::Continuous:
        c.kind = ColumnSpec::Kind::Continuous;
        break;
    case ParamType::Enum:
        c.kind = ColumnSpec::Kind::Enum;
        break;
    case ParamType::Bool:
        c.kind = ColumnSpec::Kind::Bool;
        break;
    case ParamType::Integer:
    case ParamType::Note:
    case ParamType::Frames:
        c.kind = ColumnSpec::Kind::Integer;
        break;
    }
    c.minValue = static_cast<float>(s.minValue);
    c.maxValue = static_cast<float>(s.maxValue);
    c.lockable = s.has(params::kLockable);
    c.bipolar = s.has(params::kBipolar);
    c.coarseStep = static_cast<float>(s.coarseStep);
    c.fineStep = static_cast<float>(s.fineStep);
    c.ctx = &s;
    c.defaultValue = static_cast<float>(s.defaultValue);
    c.hasDefault = true;
    const bool special = s.specialValue.has_value();
    if (s.type == ParamType::Enum || s.type == ParamType::Bool || s.type == ParamType::Note || special)
        c.format = &formatSpec;
    else if (s.type == ParamType::Continuous)
        c.format = &formatContinuous;
    else if (s.type == ParamType::Frames)
        c.format = &formatSpec;
    else
        c.format = &formatInteger;
    for (const auto& o : kOverrides)
        if (o.key == s.key)
        {
            if (o.format != nullptr)
                c.format = o.format;
            if (o.asEnum)
                c.kind = ColumnSpec::Kind::Enum;
            if (! o.label.empty())
                c.label = o.label;
        }
    return c;
}

struct Table
{
    std::array<ColumnSpec, params::kParamCount> columns{};
    std::array<std::uint16_t, params::kParamCount> byKey{}; // indices sorted by key
    Table()
    {
        const auto cat = params::catalogue();
        for (std::size_t i = 0; i < cat.size(); ++i)
        {
            columns[i] = make(cat[i]);
            byKey[i] = static_cast<std::uint16_t>(i);
        }
        std::sort(byKey.begin(), byKey.end(), [&](auto a, auto b) { return cat[a].key < cat[b].key; });
    }
};

const Table& table()
{
    static const Table t; // rt-ok: message thread, built once
    return t;
}
} // namespace

const ColumnSpec* find(std::string_view key) noexcept
{
    const auto& t = table();
    const auto cat = params::catalogue();
    const auto it = std::lower_bound(t.byKey.begin(), t.byKey.end(), key,
                                     [&](std::uint16_t i, std::string_view k) { return cat[i].key < k; });
    if (it == t.byKey.end() || cat[*it].key != key)
        return nullptr;
    return &t.columns[*it];
}

ColumnSpec of(const params::ParamSpec& s) noexcept
{
    if (const auto* c = find(s.key); c != nullptr && c->ctx == &s)
        return *c;
    return make(s);
}

std::span<const ColumnSpec> all() noexcept
{
    return table().columns;
}
} // namespace gui::columns
