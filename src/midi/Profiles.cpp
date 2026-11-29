#include "midi/Profiles.h"

#include <cstdio>

namespace midi
{
namespace
{
// General MIDI / MIDI 1.0 controller names (the standard's assignments).
constexpr CcName kGmNames[] = {
    {0, "Bank Select"},          {1, "Modulation"},          {2, "Breath Controller"},  {4, "Foot Controller"},
    {5, "Portamento Time"},      {6, "Data Entry MSB"},      {7, "Volume"},             {8, "Balance"},
    {10, "Pan"},                 {11, "Expression"},         {12, "Effect Control 1"},  {13, "Effect Control 2"},
    {64, "Sustain"},             {65, "Portamento"},         {66, "Sostenuto"},         {67, "Soft Pedal"},
    {68, "Legato"},              {69, "Hold 2"},             {70, "Sound Variation"},   {71, "Resonance"},
    {72, "Release Time"},        {73, "Attack Time"},        {74, "Cutoff"},            {75, "Decay Time"},
    {76, "Vibrato Rate"},        {77, "Vibrato Depth"},      {78, "Vibrato Delay"},     {84, "Portamento Control"},
    {91, "Reverb Send"},         {92, "Tremolo Depth"},      {93, "Chorus Send"},       {94, "Detune Depth"},
    {95, "Phaser Depth"},        {96, "Data Increment"},     {97, "Data Decrement"},    {98, "NRPN LSB"},
    {99, "NRPN MSB"},            {100, "RPN LSB"},           {101, "RPN MSB"},          {120, "All Sound Off"},
    {121, "Reset All Controllers"}, {122, "Local Control"},  {123, "All Notes Off"},
};

// TORAIZ AS-1 (Appendix A.4).
constexpr CcName kAs1Names[] = {
    {3, "Arpeggiator / Sequencer BPM"}, {5, "Glide Time"},         {8, "Sub Level"},
    {39, "Volume"},                     {40, "AMP Env Amount"},    {41, "AMP Env Velocity"},
    {43, "AMP Env Attack"},             {44, "AMP Env Decay"},     {45, "AMP Env Sustain"},
    {46, "AMP Env Release"},            {47, "F.Env LP Amount"},   {50, "F.Env Attack"},
    {51, "F.Env Decay"},                {52, "F.Env Sustain"},     {53, "F.Env Release"},
    {54, "F.Env HP Amount"},            {58, "Arp On"},            {59, "Arp Mode"},
    {60, "Arp Range"},                  {62, "Arp Time Division"}, {65, "Glide On"},
    {67, "Osc1 Frequency"},             {69, "Osc1 Level"},        {70, "Osc1 Shape"},
    {71, "Osc1 Pulse Width"},           {75, "Osc2 Frequency"},    {76, "Osc2 Fine"},
    {77, "Osc2 Level"},                 {78, "Osc2 Shape"},        {79, "Osc2 Pulse Width"},
    {102, "LPF Cutoff"},                {103, "LPF Resonance"},    {104, "LPF Key Amount"},
    {105, "LPF Velocity"},              {106, "HPF Cutoff"},       {107, "HPF Resonance"},
    {108, "HPF Key Amount"},            {109, "HPF Velocity"},
};

constexpr int kAs1UserBanks = 5, kAs1Banks = 10, kAs1Programs = 99;

const InstrumentProfile kGeneric {
    "MIDI", &engine::midi_rt::kGenericTx, true, 128, 128, {{{7, 0}, {1, 0}, {2, 0}, {10, 0}}},
    {{{71, 0}, {72, 0}, {73, 0}, {74, 0}, {75, 0}, {76, 0}}}, kGmNames};

const InstrumentProfile kAs1 {
    "TORAIZ AS-1", &engine::midi_rt::kAs1Tx, false, kAs1Banks, kAs1Programs,
    {{{70, 64}, {71, 127}, {78, 64}, {79, 127}}}, {{{47, 64}, {54, 64}, {50, 0}, {51, 0}, {52, 0}, {53, 0}}},
    kAs1Names};

static_assert(engine::midi_rt::kAs1Tx.maxNotes == 1 && engine::midi_rt::kGenericTx.maxNotes == base::kMidiNotesPerStep);
} // namespace

const InstrumentProfile& genericMidi() noexcept { return kGeneric; }
const InstrumentProfile& toraizAs1() noexcept { return kAs1; }

std::string_view ccName(const InstrumentProfile& p, int cc) noexcept
{
    for (const auto& n : p.ccNames)
        if (n.cc == cc)
            return n.name;
    return {};
}

int ccCaption(const InstrumentProfile& p, int cc, char* buffer, int size) noexcept
{
    const auto name = ccName(p, cc);
    if (name.empty())
        return std::snprintf(buffer, static_cast<std::size_t>(size), "MIDI CC #%d", cc);
    return std::snprintf(buffer, static_cast<std::size_t>(size), "MIDI CC #%d (%.*s)", cc, static_cast<int>(name.size()),
                         name.data());
}

int as1BankName(int lsb, char* buffer, int size) noexcept
{
    const int b = lsb < 0 ? 0 : (lsb >= kAs1Banks ? kAs1Banks - 1 : lsb);
    return std::snprintf(buffer, static_cast<std::size_t>(size), "%c%d", b < kAs1UserBanks ? 'U' : 'F',
                         b % kAs1UserBanks + 1);
}

int as1ProgramName(int program, char* buffer, int size) noexcept
{
    const int p = program < 0 ? 0 : (program >= kAs1Programs ? kAs1Programs - 1 : program);
    return std::snprintf(buffer, static_cast<std::size_t>(size), "P%02d", p + 1);
}

engine::midi_rt::TxTrack defaultsFor(const InstrumentProfile& p) noexcept
{
    engine::midi_rt::TxTrack t;
    for (std::size_t i = 0; i < p.cc1.size(); ++i)
    {
        t.ccNumber[i] = p.cc1[i].cc;
        t.ccValue[i] = p.cc1[i].value;
    }
    for (std::size_t i = 0; i < p.cc2.size(); ++i)
    {
        t.ccNumber[p.cc1.size() + i] = p.cc2[i].cc;
        t.ccValue[p.cc1.size() + i] = p.cc2[i].value;
    }
    return t; // NOTE2–4 OFF, bank / program 0, every ACTIVE off
}
} // namespace midi
