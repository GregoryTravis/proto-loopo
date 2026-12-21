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
// - Playing, but ppq is exactly what it was for the last block -> the host's
//   position is stale: carry on from where the last block ended. Snapping
//   would replay the same block over and over (a stuck, buzzing note). v1
//   free-ran whenever its position input hadn't changed, so it never hit
//   this. Counted in getStalePositionCount().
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
    // True if the last block took its position from the host (false: it
    // free-ran or carried on).
    bool usedHostPosition() const noexcept     { return snappedToHost; }
    // Blocks where the host said "playing" but repeated the last position.
    int getStalePositionCount() const noexcept { return stalePositions; }

private:
    double sampleRate = 44100.0;
    double bpm = kDefaultBpm;
    double blockStartBeat = 0.0;
    double beatsPerSample = 0.0;
    double freeRunBeat = 0.0;   // where the next block starts if we free-run

    // The last block's host position, to spot a repeated (stale) one.
    bool haveLastHostPosition = false;
    double lastHostPpq = 0.0;
    int stalePositions = 0;
    bool snappedToHost = false;
};

} // namespace loopo2
