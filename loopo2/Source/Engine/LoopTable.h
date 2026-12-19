#pragma once

#include "LoopSample.h"

#include <array>

namespace loopo2
{

constexpr int kNumNotes = 128;
constexpr int kNumOutputBuses = 16;
// Every loop file is one 4/4 bar, stretched to fit (decided 2026-12-19).
constexpr double kBeatsPerLoop = 4.0;

// Speed choices, used both for the global speed and the per-loop speed.
// Effective speed = global * per-loop.
constexpr int kNumSpeeds = 5;
constexpr int kDefaultSpeedIndex = 2;   // 1x
constexpr std::array<double, kNumSpeeds> kSpeedValues { 0.25, 0.5, 1.0, 2.0, 4.0 };
inline const char* const kSpeedNames[kNumSpeeds] { "1/4x", "1/2x", "1x", "2x", "4x" };

inline double speedForIndex (int index) noexcept
{
    return kSpeedValues[(size_t) juce::jlimit (0, kNumSpeeds - 1, index)];
}

// Settings for one MIDI note.
struct LoopSlot
{
    LoopSamplePtr sample;              // null = no loop on this note
    int outputBus = 0;                 // 0..kNumOutputBuses-1
    int speedIndex = kDefaultSpeedIndex;
};

// An immutable snapshot of all slots, handed to the audio thread.
struct LoopTable
{
    std::array<LoopSlot, kNumNotes> slots;
};

} // namespace loopo2
