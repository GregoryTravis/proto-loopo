#pragma once

#include "LoopSample.h"

#include <array>

namespace loopo2
{

constexpr int kNumNotes = 128;
// 15, not 16: JUCE's AudioBuffer holds up to 31 channel pointers without a
// heap allocation (32 slots, one for a null end marker), and the AU wrapper
// builds one every block, so 32 channels would malloc on the audio thread
// each block. 15 stereo buses = 30 channels. (Still so in JUCE 9.0.7.)
constexpr int kNumOutputBuses = 15;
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

// Output names as Logic shows them: bus 0 is "Main" (the instrument's own
// channel strip); bus 1 is "3-4" (the aux fed by channels 3-4), and so on up
// to "29-30". Logic's own instruments (Sampler etc.) label outputs this way.
inline juce::String outputBusName (int bus)
{
    if (bus <= 0)
        return "Main";
    return juce::String (bus * 2 + 1) + "-" + juce::String (bus * 2 + 2);
}

// Parses "Main", "3-4" (or just "3"), or a bus number 1..15 (1 = Main).
// Returns -1 if it isn't one.
inline int parseOutputBus (const juce::String& text)
{
    const auto t = text.trim();
    if (t.equalsIgnoreCase ("main"))
        return 0;
    if (t.containsChar ('-'))
    {
        const int first = t.upToFirstOccurrenceOf ("-", false, false).getIntValue();
        const int second = t.fromFirstOccurrenceOf ("-", false, false).getIntValue();
        if (first >= 3 && first % 2 == 1 && second == first + 1 && (first - 1) / 2 < kNumOutputBuses)
            return (first - 1) / 2;
        return -1;
    }
    const int n = t.getIntValue();
    return (t.containsOnly ("0123456789") && n >= 1 && n <= kNumOutputBuses) ? n - 1 : -1;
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
