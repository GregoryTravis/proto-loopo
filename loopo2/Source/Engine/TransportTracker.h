#pragma once

#include <juce_core/juce_core.h>
#include <optional>

namespace loopo2
{

// What we take from the host's playhead each block. Kept separate from
// juce::AudioPlayHead::PositionInfo so the engine and its tests don't need a
// plugin host.
struct TransportInfo
{
    bool isPlaying = false;
    std::optional<double> ppqPosition;          // beats since project start; may be negative
    std::optional<juce::int64> timeInSamples;   // may be negative
    std::optional<double> bpm;
};

// Turns host transport info into a beat position for each block.
//
// Position is tracked in *beats* (quarter notes), not samples: a loop's phase
// is (beat * speed / 4) mod 1. Using beats keeps every loop locked to the bar
// even when the tempo changes; a sample count only maps to beats at a fixed
// tempo, which is why v1 drifted when the tempo changed.
//
// - Playing, host gives ppq        -> use it (it can be negative: count-in,
//                                     pre-roll, before the project start).
// - Playing, only timeInSamples    -> convert at the current tempo.
// - Stopped / no position          -> free-run from where we were, at the last
//                                     known tempo, so held notes keep looping.
class TransportTracker
{
public:
    static constexpr double kDefaultBpm = 120.0;

    void prepare (double sampleRate);
    void reset();

    // Call once at the start of every block.
    void beginBlock (const TransportInfo& info, int numSamples);

    double getBlockStartBeat() const noexcept  { return blockStartBeat; }
    double getBeatsPerSample() const noexcept  { return beatsPerSample; }
    double getBpm() const noexcept             { return bpm; }

private:
    double sampleRate = 44100.0;
    double bpm = kDefaultBpm;
    double blockStartBeat = 0.0;
    double beatsPerSample = 0.0;
    double freeRunBeat = 0.0;   // where the next block starts if we free-run
};

} // namespace loopo2
