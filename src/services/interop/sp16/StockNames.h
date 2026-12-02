// The stock spellings of the model's enums, shared by the importer (any spelling a file may hold → the value) and
// the exporter (the value → the first spelling the table lists for it: the one real 1.6x files use, unprefixed).
// Internal to services/interop/sp16.
#pragma once

#include "base/Limits.h"
#include "model/Enums.h"

#include <cstddef>
#include <initializer_list>
#include <optional>
#include <string_view>

namespace services::interop::sp16::names
{
inline constexpr int kFxFirstSlot = 23; // FX1 P1…P6, FX2 P1…P6 (word position; both track kinds)

// Stock LFO destination rows (id % 100): the effect and its knob (0-based) — research FxParamIndex table, v1 kModTargets.
struct ModRow
{
    model::EffectType effect;
    int knob;
};
inline constexpr ModRow kModRows[] = {
    {model::EffectType::Chorus, 0},          {model::EffectType::Chorus, 1},          {model::EffectType::Chorus, 2},
    {model::EffectType::Chorus, 3},          {model::EffectType::Chorus, 5},          {model::EffectType::Flanger, 0},
    {model::EffectType::Flanger, 1},         {model::EffectType::Flanger, 2},         {model::EffectType::Flanger, 3},
    {model::EffectType::Flanger, 4},         {model::EffectType::Flanger, 5},         {model::EffectType::ParametricEq2, 2},
    {model::EffectType::ParametricEq2, 0},   {model::EffectType::ParametricEq2, 1},   {model::EffectType::ParametricEq2, 5},
    {model::EffectType::ParametricEq2, 3},   {model::EffectType::ParametricEq2, 4},   {model::EffectType::MultiModeFilter, 0},
    {model::EffectType::MultiModeFilter, 1}, {model::EffectType::MultiModeFilter, 2}, {model::EffectType::MultiModeFilter, 3},
    {model::EffectType::MultiModeFilter, 5}, {model::EffectType::InsertDelay, 0},     {model::EffectType::InsertDelay, 1},
    {model::EffectType::InsertDelay, 2},     {model::EffectType::InsertDelay, 5},     {model::EffectType::LoFi, 0},
    {model::EffectType::LoFi, 1},            {model::EffectType::LoFi, 2},            {model::EffectType::LoFi, 3},
    {model::EffectType::LoFi, 4},            {model::EffectType::LoFi, 5},            {model::EffectType::Compressor, 0},
    {model::EffectType::Compressor, 1},      {model::EffectType::Compressor, 2},      {model::EffectType::Compressor, 3},
    {model::EffectType::Compressor, 4},      {model::EffectType::Compressor, 5},      {model::EffectType::Distortion, 0},
    {model::EffectType::Distortion, 1},      {model::EffectType::Distortion, 2},      {model::EffectType::Distortion, 3},
    {model::EffectType::Distortion, 4},      {model::EffectType::Distortion, 5},      {model::EffectType::Phaser, 0},
    {model::EffectType::Phaser, 1},          {model::EffectType::Phaser, 2},          {model::EffectType::Phaser, 3},
    {model::EffectType::Phaser, 4},          {model::EffectType::Phaser, 5},          {model::EffectType::Ducker, 0},
    {model::EffectType::Ducker, 1},          {model::EffectType::Ducker, 2},          {model::EffectType::Ducker, 3},
    {model::EffectType::Off, -1},            {model::EffectType::Ducker, 5},
};

// Stock LFO destination ids of the track parameters (FW fn_00039470, the list at 0x00f58d20; 0 = NONE).
struct LfoDest
{
    int id;
    std::string_view key;
};
inline constexpr LfoDest kLfoDests[] = {
    {10, "playback.pitch"}, {11, "playback.start"}, {12, "playback.loopStart"}, {13, "playback.length"},
    {20, "env.velocity"},   {21, "env.attack"},     {22, "env.hold"},           {23, "env.release"},
    {30, "track.volume"},   {31, "track.pan"},      {32, "send.amount"},        {1000, "midi.velocity"},
    {1001, "midi.length"},  {1020, "midi.pitchBend"}, {1021, "midi.aftertouch"}, {1022, "midi.cc1.p3"},
    {1023, "midi.cc1.p4"},  {1024, "midi.cc1.p5"},  {1025, "midi.cc1.p6"},      {1040, "midi.cc2.p1"},
    {1041, "midi.cc2.p2"},  {1042, "midi.cc2.p3"},  {1043, "midi.cc2.p4"},      {1044, "midi.cc2.p5"},
    {1045, "midi.cc2.p6"},
};

// ── enum tables ──────────────────────────────────────────────────────────────────────────────────────────────────
template <typename E>
struct Name
{
    std::string_view text;
    E value;
};

template <typename E, std::size_t N>
std::optional<E> lookup(std::string_view s, const Name<E> (&table)[N], std::initializer_list<std::string_view> prefixes)
{
    for (const auto& n : table)
        if (n.text == s)
            return n.value;
    for (const auto p : prefixes)
        if (s.starts_with(p))
            for (const auto& n : table)
                if (n.text == s.substr(p.size()))
                    return n.value;
    return std::nullopt;
}

using model::EffectType;
inline constexpr Name<model::TriggerMode> kTriggerModes[] = {{"OneShot", model::TriggerMode::OneShot},
                                                      {"Gate", model::TriggerMode::Gate}};
inline constexpr Name<model::StretchMode> kStretch[] = {{"Off", model::StretchMode::Off},
                                                 {"MT", model::StretchMode::MasterTempo},
                                                 {"MasterTempo", model::StretchMode::MasterTempo},
                                                 {"RS", model::StretchMode::Resample},
                                                 {"Resample", model::StretchMode::Resample}};
inline constexpr Name<model::EnvelopeCurve> kCurves[] = {{"Linear", model::EnvelopeCurve::Linear},
                                                  {"Curve", model::EnvelopeCurve::Curve}};
inline constexpr Name<EffectType> kEffects[] = {
    {"Off", EffectType::Off},           {"None", EffectType::Off},
    {"Chorus", EffectType::Chorus},     {"Flanger", EffectType::Flanger},
    {"Phaser", EffectType::Phaser},     {"2BandEQ", EffectType::ParametricEq2},
    {"ParametricEq2", EffectType::ParametricEq2},
    {"MultiModeFilter", EffectType::MultiModeFilter},
    {"Filter", EffectType::MultiModeFilter},
    {"InsertDelay", EffectType::InsertDelay},
    {"Delay", EffectType::SendDelay},   {"SendDelay", EffectType::SendDelay},
    {"Reverb", EffectType::Reverb},     {"LoFi", EffectType::LoFi},
    {"Distortion", EffectType::Distortion},
    {"Compressor", EffectType::Compressor},
    {"Ducker", EffectType::Ducker},     {"VintagePitch", EffectType::VintagePitch},
};
inline constexpr Name<model::LfoShape> kShapes[] = {
    {"Sine", model::LfoShape::Sine},       {"Triangle", model::LfoShape::Triangle}, {"SawUp", model::LfoShape::SawUp},
    {"SawDown", model::LfoShape::SawDown}, {"Saw", model::LfoShape::SawDown},       {"Square", model::LfoShape::Square},
    {"Random", model::LfoShape::Random},   {"Pulse25", model::LfoShape::Pulse25},   {"Pulse12", model::LfoShape::Pulse12},
};
inline constexpr Name<model::LfoTriggerMode> kLfoTriggerModes[] = {{"Free", model::LfoTriggerMode::Free},
                                                            {"Trigger", model::LfoTriggerMode::Retrigger},
                                                            {"Retrigger", model::LfoTriggerMode::Retrigger},
                                                            {"OneShot", model::LfoTriggerMode::OneShot}};
inline constexpr Name<model::LfoTriggerOn> kLfoTriggerOn[] = {{"Pad", model::LfoTriggerOn::Pad},
                                                       {"Step", model::LfoTriggerOn::Step},
                                                       {"Both", model::LfoTriggerOn::Both}};
inline constexpr Name<model::OutputAssign> kOutputs[] = {
    {"AssignToNull", model::OutputAssign::Master}, {"Master", model::OutputAssign::Master},
    {"AssignTo12", model::OutputAssign::Out12},    {"Out12", model::OutputAssign::Out12},
    {"AssignTo34", model::OutputAssign::Out34},    {"Out34", model::OutputAssign::Out34},
    {"AssignTo56", model::OutputAssign::Out56},    {"Out56", model::OutputAssign::Out56},
    {"AssignTo78", model::OutputAssign::Out78},    {"Out78", model::OutputAssign::Out78},
    {"AssignTo1", model::OutputAssign::Mono1},     {"Mono1", model::OutputAssign::Mono1},
    {"AssignTo2", model::OutputAssign::Mono2},     {"Mono2", model::OutputAssign::Mono2},
    {"AssignTo3", model::OutputAssign::Mono3},     {"Mono3", model::OutputAssign::Mono3},
    {"AssignTo4", model::OutputAssign::Mono4},     {"Mono4", model::OutputAssign::Mono4},
    {"AssignTo5", model::OutputAssign::Mono5},     {"Mono5", model::OutputAssign::Mono5},
    {"AssignTo6", model::OutputAssign::Mono6},     {"Mono6", model::OutputAssign::Mono6},
    {"AssignTo7", model::OutputAssign::Mono7},     {"Mono7", model::OutputAssign::Mono7},
    {"AssignTo8", model::OutputAssign::Mono8},     {"Mono8", model::OutputAssign::Mono8},
};
inline constexpr Name<model::QuantizeUnit> kQuantize[] = {
    {"Off", model::QuantizeUnit::Off},   {"Step", model::QuantizeUnit::Step}, {"1/16", model::QuantizeUnit::Step},
    {"Beat", model::QuantizeUnit::Beat}, {"1/4", model::QuantizeUnit::Beat},  {"Bar", model::QuantizeUnit::Bar},
    {"1bar", model::QuantizeUnit::Bar},  {"Pattern", model::QuantizeUnit::Pattern},
};
inline constexpr Name<model::AssignMode> kAssignModes[] = {{"Master", model::AssignMode::MasterPlus6},
                                                    {"M+6CH", model::AssignMode::MasterPlus6},
                                                    {"4Assign", model::AssignMode::EightChannel},
                                                    {"8CH", model::AssignMode::EightChannel}};
inline constexpr Name<model::FxMode> kFxModes[] = {{"EffectModeBoth", model::FxMode::Both},     {"Both", model::FxMode::Both},
                                            {"EffectModeSend", model::FxMode::Send},     {"Send", model::FxMode::Send},
                                            {"EffectModeMaster", model::FxMode::Master}, {"Master", model::FxMode::Master}};
inline constexpr Name<int> kHeadphone[] = {{"CueMaster", 0}, {"Cue12", 1}, {"Cue34", 2}, {"Cue56", 3}, {"Cue78", 4},
                                    {"Cue1", 5},      {"Cue2", 6},  {"Cue3", 7},  {"Cue4", 8},  {"Cue5", 9},
                                    {"Cue6", 10},     {"Cue7", 11}, {"Cue8", 12}};
inline constexpr Name<model::AfsRouteMode> kAfsRoutes[] = {{"Off", model::AfsRouteMode::Off},
                                                    {"Pre", model::AfsRouteMode::Pre},
                                                    {"Post", model::AfsRouteMode::Post},
                                                    {"Master", model::AfsRouteMode::Master}};
inline constexpr Name<int> kAfsSends[] = {{"PreFx", 0}, {"Pre", 0}, {"PostFx", 1}, {"Post", 1}};
inline constexpr Name<int> kShiftAreas[] = {{"Bar", 0}, {"All", 1}};
// The manual's 22 scales (stock strings seen: "Chromatic"; the 1.60 display shows CHROMA).
inline constexpr std::string_view kScales[] = {
    "Chromatic",       "Ionian",         "Dorian",        "Phrygian",     "Lydian",          "Mixolydian",
    "Aeolian",         "Locrian",        "MajorPentatonic", "MinorPentatonic", "WholeTone",  "Diminish",
    "CombinationDiminish", "Altered",    "MajorBlues",    "MinorBlues",   "RagaBhairav",     "RagaGamanasrama",
    "RagaTodi",        "Hawaiian",       "Ryukyu",        "JapaneseMiyakobushi",
};

// Effect option strings (bType1 / bType2) per effect.
inline constexpr Name<int> kMmf1[] = {{"FilterTypeLowPass", 0}, {"FilterTypeHighPass", 1}, {"FilterTypeBandPass", 2},
                               {"FilterTypeOff", 3}};
inline constexpr Name<int> kMmf2[] = {{"FilterOrder2", 0}, {"FilterOrder4", 1}};
inline constexpr Name<int> kLoFi1[] = {{"FilterTypeHighPass", 0}, {"FilterTypeLowPass", 1}, {"FilterTypeBandPass", 2},
                                {"FilterTypeOff", 3}};
inline constexpr Name<int> kLoFi2[] = {{"FilterPositionPre", 0}, {"FilterPositionPost", 1}};
inline constexpr Name<int> kEqBand[] = {{"FilterTypeHighPass", 0},    {"FilterTypeLowPass", 1},     {"FilterTypePeaking", 2},
                                 {"FilterTypePeak", 2},        {"FilterTypeHighShelving", 3}, {"FilterTypeLowShelving", 4}};


// The first spelling of `v` in `table` (nullopt: the stock has none).
template <typename E, std::size_t N>
constexpr std::optional<std::string_view> spelling(E v, const Name<E> (&table)[N])
{
    for (const auto& n : table)
        if (n.value == v)
            return n.text;
    return std::nullopt;
}
} // namespace services::interop::sp16::names
