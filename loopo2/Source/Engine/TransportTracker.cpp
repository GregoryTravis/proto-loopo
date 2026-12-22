#include "TransportTracker.h"

#include <cmath>

namespace loopo2
{

namespace
{
    bool isUsableBpm (double b)        { return std::isfinite (b) && b >= 1.0 && b <= 2000.0; }
    bool isUsableBeat (double b)       { return std::isfinite (b) && std::abs (b) < 1.0e9; }
}

void TransportTracker::prepare (double newSampleRate)
{
    sampleRate = (std::isfinite (newSampleRate) && newSampleRate > 0.0) ? newSampleRate : 44100.0;
    reset();
}

void TransportTracker::reset()
{
    bpm = kDefaultBpm;
    blockStartBeat = 0.0;
    freeRunBeat = 0.0;
    haveLastHostPosition = false;
    followingHost = false;
    hostOffsetBeats = 0.0;
    beatsPerSample = bpm / 60.0 / sampleRate;
}

void TransportTracker::beginBlock (const TransportInfo& info, int numSamples)
{
    if (info.bpm.has_value() && isUsableBpm (*info.bpm))
        bpm = *info.bpm;

    beatsPerSample = bpm / 60.0 / sampleRate;

    double start = freeRunBeat;

    bool hostPositionUsed = false;
    bool snapped = false;
    bool countedOn = false;
    bool usedPpq = false;
    hostOffsetBeats = 0.0;
    const double tolerance = std::max (kSnapToleranceSamples * beatsPerSample, 2.0 * kHostPpqStep);

    // Count on from the last block if the host agrees to within the
    // tolerance; otherwise go where the host says.
    const auto follow = [&] (double hostBeat)
    {
        hostOffsetBeats = hostBeat - freeRunBeat;
        if (followingHost && std::abs (hostOffsetBeats) <= tolerance)
        {
            countedOn = true;      // start stays at freeRunBeat
        }
        else
        {
            if (followingHost)
                ++resyncs;
            start = hostBeat;
            snapped = true;
            hostOffsetBeats = 0.0;
        }
    };

    if (info.isPlaying)
    {
        if (info.ppqPosition.has_value() && isUsableBeat (*info.ppqPosition))
        {
            const double ppq = *info.ppqPosition;
            // Same ppq as the last block: the host's position is stale. Carry
            // on from where the last block ended; snapping would replay the
            // same slice over and over. This holds whatever the host's sample
            // time says: a frozen playhead repeats its sample time too (JUCE's
            // AU wrapper takes timeInSamples from the same transport callback
            // as ppq, not from the render timestamp), and v1 carried on
            // whenever its position input hadn't changed.
            const bool samePpq = haveLastHostPosition && juce::exactlyEqual (ppq, lastHostPpq);   // exact: a real host repeat
            if (samePpq && numSamples > 0)
                ++stalePositions;          // start stays at freeRunBeat: carry on
            else
                follow (ppq);
            haveLastHostPosition = true;
            lastHostPpq = ppq;
            hostPositionUsed = true;
            usedPpq = true;
        }
        else if (info.timeInSamples.has_value())
        {
            const auto fromSamples = (double) *info.timeInSamples * beatsPerSample;
            if (isUsableBeat (fromSamples))
            {
                follow (fromSamples);
                hostPositionUsed = true;
            }
        }
    }

    if (! usedPpq)
        haveLastHostPosition = false;
    followingHost = hostPositionUsed;

    blockStartBeat = start;
    snappedToHost = snapped;
    counted = countedOn;
    freeRunBeat = start + (double) juce::jmax (0, numSamples) * beatsPerSample;

    // Keep free-running positions from growing without bound (precision).
    // Wrapping by a multiple of every loop period (4 beats / speed, speeds are
    // powers of two down to 1/16) keeps all phases unchanged.
    constexpr double wrapBeats = 4.0 * 16.0 * 1024.0;
    // (Not while following the host: its position doesn't wrap.)
    if (! followingHost && std::abs (freeRunBeat) > wrapBeats * 4.0)
        freeRunBeat = std::fmod (freeRunBeat, wrapBeats);
}

} // namespace loopo2
