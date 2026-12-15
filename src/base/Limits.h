// The instrument's fixed dimensions. These are the only literal counts the code base may use (lint-specifics flags
// a bare 16 or 6 used as a track/scene/knob count elsewhere). Manual references: A = v1.60 addendum, BM = v1.00.
#pragma once

#include <cstddef>

namespace base
{
inline constexpr int kScenes = 16;            // BM: 16 scenes per project
inline constexpr int kRacks = kScenes;        // v5: 16 concurrent Racks per project
inline constexpr int kTracks = 16;            // BM: 16 tracks per scene
inline constexpr int kRackBuses = 16;         // two-layer model: 16 rack buses per scene (legacy alias)
inline constexpr int kGlobalVoices = 48;      // shared polyphonic voice pool across all scenes/tracks
inline constexpr int kSoftVoiceCap = 32;      // DspBudgetGovernor soft cap on new polyphonic voices (ADR-TWL-03)
inline constexpr int kPatterns = 16;          // A: 16 patterns per scene (stock files store 4 PatternData nodes)
inline constexpr int kStepsPerPattern = 64;   // BM: up to 64 steps
inline constexpr int kMinPatternSteps = 4;    // A p.83: minimum pattern length 4 steps
inline constexpr int kKnobs = 6;              // the six parameter encoders under the screen
inline constexpr int kInsertsPerTrack = 2;    // FX1, FX2 (legacy base insert count)
inline constexpr int kTrackChainMax = 6;      // DeviceChain: 2 base inserts + 4 extras per track (ADR-TWL-02)
inline constexpr int kRackChainMax = 4;       // DeviceChain: 4 slots per rack bus (ADR-TWL-02)
inline constexpr int kSendBuses = 2;          // v5: Send A + Send B global buses
inline constexpr int kSendChainMax = 4;       // DeviceChain: 1 base send + 3 extras per send bus (ADR-TWL-02)
inline constexpr int kMasterChainMax = 6;     // DeviceChain: 1 base master + 5 extras per project (ADR-TWL-02)
inline constexpr int kExtraInsertsPerTrack = kTrackChainMax - kInsertsPerTrack;
inline constexpr int kExtraSendSlots = kSendChainMax - 1;
inline constexpr int kExtraMasterSlots = kMasterChainMax - 1;
inline constexpr int kMaxActiveTrackChains = 64; // v5: sparse pool of active Track FX chains across 256 tracks
inline constexpr int kTotalFxChainSlots =
    kTracks * kTrackChainMax + kRackBuses * kRackChainMax + kSendBuses * kSendChainMax +
    kMasterChainMax; // 96 + 64 + 8 + 6 = 174
inline constexpr int kSparseTotalFxChainSlots =
    kMaxActiveTrackChains * kTrackChainMax + kRacks * kRackChainMax + kSendBuses * kSendChainMax +
    kMasterChainMax; // 384 + 64 + 8 + 6 = 462
inline constexpr int kPads = 16;
inline constexpr int kMidiChannels = 16;
inline constexpr int kMidiNotesPerStep = 4;   // NOTE + NOTE2..4
inline constexpr int kArrangerRows = 999;     // A: arranger rows

inline constexpr double kEngineRate = 44100.0; // the engine's only sample rate (the codec domain)
inline constexpr int kBlockFrames = 64;        // the engine's fixed block (the stock firmware also renders 64)
inline constexpr int kMaxDevicePeriod = 2048;  // frames
inline constexpr int kPpqn = 24;               // MIDI clock ticks per quarter note

inline constexpr float kIdleSleepThreshold = 3.16227766e-5f; // 10^(-90/20) = -90.0 dBFS (S16_LE Main / buses)
inline constexpr float kPhonesSleepThreshold = 1.0e-6f;      // 10^(-120/20) = -120.0 dBFS (S24_LE Phones / Cue)
inline constexpr int kIdleSleepHoldBlocks = 4;               // holdout blocks before idle-sleep
inline constexpr float kDenormalThreshold = 1e-30f;          // flush denormals to 0.0f at strip boundaries
} // namespace base
