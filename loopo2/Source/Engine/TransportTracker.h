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
// - Playing, host gives ppq        -> count samples at the host's tempo from
//                                     where the last block ended, as long as
//                                     that stays within a few samples of the
//                                     host's ppq; otherwise (start, locate,
//                                     cycle, a tempo change it can't express)
//                                     snap to the ppq. Logic 10.7.7 rounds ppq
//                                     up to 1/15360 beat (1.4 samples at 120
//                                     bpm, more at slow tempos), so snapping
//                                     every block made every block start up to
//                                     a sample early or late. The error stays
//                                     bounded and never accumulates.
//                                     (ppq can be negative: count-in, pre-roll.)
// - Playing, only timeInSamples    -> the same, converted at the current tempo.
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
    // How far the count may be from the host before snapping: this many
    // samples, or two of Logic's ppq steps if those are bigger (slow tempos).
    static constexpr double kSnapToleranceSamples = 4.0;
    static constexpr double kHostPpqStep = 1.0 / 15360.0;

    void prepare (double sampleRate);
    void reset();

    // Call once at the start of every block.
    void beginBlock (const TransportInfo& info, int numSamples);

    double getBlockStartBeat() const noexcept  { return blockStartBeat; }
    double getBeatsPerSample() const noexcept  { return beatsPerSample; }
    double getBpm() const noexcept             { return bpm; }
    // True if the last block snapped to the host's position.
    bool usedHostPosition() const noexcept     { return snappedToHost; }
    // True if it counted on from the last block and the host agreed.
    bool countedWithHost() const noexcept      { return counted; }
    // Host position minus where the last block started, in beats (0 when
    // there was no host position or it was stale).
    double getHostOffsetBeats() const noexcept { return hostOffsetBeats; }
    // Snaps while already playing along with the host (not counting the
    // first block after starting). In steady playback this stays put.
    int getResyncCount() const noexcept        { return resyncs; }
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
    bool counted = false;
    bool followingHost = false;   // the last block was playing with a host position
    double hostOffsetBeats = 0.0;
    int resyncs = 0;
};

} // namespace loopo2
