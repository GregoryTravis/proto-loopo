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
    beatsPerSample = bpm / 60.0 / sampleRate;
}

void TransportTracker::beginBlock (const TransportInfo& info, int numSamples)
{
    if (info.bpm.has_value() && isUsableBpm (*info.bpm))
        bpm = *info.bpm;

    beatsPerSample = bpm / 60.0 / sampleRate;

    double start = freeRunBeat;

    if (info.isPlaying)
    {
        if (info.ppqPosition.has_value() && isUsableBeat (*info.ppqPosition))
            start = *info.ppqPosition;
        else if (info.timeInSamples.has_value())
        {
            const auto fromSamples = (double) *info.timeInSamples * beatsPerSample;
            if (isUsableBeat (fromSamples))
                start = fromSamples;
        }
    }

    blockStartBeat = start;
    freeRunBeat = start + (double) juce::jmax (0, numSamples) * beatsPerSample;

    // Keep free-running positions from growing without bound (precision).
    // Wrapping by a multiple of every loop period (4 beats / speed, speeds are
    // powers of two down to 1/16) keeps all phases unchanged.
    constexpr double wrapBeats = 4.0 * 16.0 * 1024.0;
    if (std::abs (freeRunBeat) > wrapBeats * 4.0)
        freeRunBeat = std::fmod (freeRunBeat, wrapBeats);
}

} // namespace loopo2
