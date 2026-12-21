#include "LoopEngine.h"

#include <cmath>

namespace loopo2
{

namespace
{
    // 4-point, 3rd-order Hermite interpolation between x0 and x1, t in [0,1).
    inline float hermite (float xm1, float x0, float x1, float x2, float t) noexcept
    {
        const float c = (x1 - xm1) * 0.5f;
        const float v = x0 - x1;
        const float w = c + v;
        const float a = w + v + (x2 - x0) * 0.5f;
        const float b = w + a;
        return (((a * t) - b) * t + c) * t + x0;
    }
}

double LoopEngine::loopPhaseAt (double beat, double speed) noexcept
{
    const double cycles = beat * speed / kBeatsPerLoop;
    double phase = cycles - std::floor (cycles);   // floor, not fmod: correct for negatives
    if (! (phase >= 0.0 && phase < 1.0))           // rounding to 1.0, or NaN
        phase = 0.0;
    return phase;
}

void LoopEngine::prepare (double newSampleRate)
{
    sampleRate = (std::isfinite (newSampleRate) && newSampleRate > 0.0) ? newSampleRate : 44100.0;
    attackStep  = (float) (1.0 / juce::jmax (1.0, kAttackSeconds  * sampleRate));
    releaseStep = (float) (1.0 / juce::jmax (1.0, kReleaseSeconds * sampleRate));
    transport.prepare (sampleRate);
    reset();
}

void LoopEngine::reset()
{
    for (auto& v : voices)
        v = {};
    transport.reset();
    publishSounding();
}

int LoopEngine::getNumSounding() const noexcept
{
    int n = 0;
    for (const auto& v : voices)
        n += (v.held || v.gain > 0.0f) ? 1 : 0;
    return n;
}

bool LoopEngine::isNoteSounding (int note) const noexcept
{
    return juce::isPositiveAndBelow (note, kNumNotes)
        && sounding[(size_t) note].load (std::memory_order_relaxed);
}

void LoopEngine::handleMidi (const juce::MidiMessage& m) noexcept
{
    if (m.isNoteOn())
    {
        voices[(size_t) m.getNoteNumber()].held = true;
        // Gain is *not* reset: re-triggering while releasing fades back up
        // from where it is, so there's no click.
    }
    else if (m.isNoteOff())
    {
        voices[(size_t) m.getNoteNumber()].held = false;
    }
    else if (m.isAllNotesOff() || m.isAllSoundOff())
    {
        for (auto& v : voices)
        {
            v.held = false;
            if (m.isAllSoundOff())
                v.gain = 0.0f;
        }
    }
}

void LoopEngine::process (const LoopTable* table,
                          const TransportInfo& transportInfo,
                          double globalSpeed,
                          const juce::MidiBuffer& midi,
                          const Outputs& outputs,
                          int numSamples) noexcept
{
    if (numSamples <= 0)
        return;

    transport.beginBlock (transportInfo, numSamples);

    if (! (std::isfinite (globalSpeed) && globalSpeed > 0.0))
        globalSpeed = 1.0;

    int position = 0;

    auto renderUpTo = [&] (int end)
    {
        if (end <= position)
            return;
        if (table != nullptr)
            renderSegment (*table, globalSpeed, outputs, position, end - position);
        else
            advanceEnvelopesOnly (end - position);
        position = end;
    };

    for (const auto metadata : midi)
    {
        renderUpTo (juce::jlimit (0, numSamples, metadata.samplePosition));
        handleMidi (metadata.getMessage());
    }
    renderUpTo (numSamples);

    publishSounding();
}

void LoopEngine::advanceEnvelopesOnly (int numSamples) noexcept
{
    for (auto& v : voices)
    {
        if (v.held)
            v.gain = juce::jmin (1.0f, v.gain + attackStep * (float) numSamples);
        else
            v.gain = juce::jmax (0.0f, v.gain - releaseStep * (float) numSamples);
    }
}

void LoopEngine::renderSegment (const LoopTable& table, double globalSpeed, const Outputs& outputs,
                                int startSample, int numSamples) noexcept
{
    const double bps = transport.getBeatsPerSample();
    const double segmentStartBeat = transport.getBlockStartBeat() + (double) startSample * bps;

    for (int note = 0; note < kNumNotes; ++note)
    {
        auto& voice = voices[(size_t) note];

        if (! voice.held && voice.gain <= 0.0f)
            continue;

        const auto& slot = table.slots[(size_t) note];
        const LoopSample* sample = slot.sample.get();

        if (sample == nullptr || sample->getNumSamples() <= 0 || sample->getNumChannels() <= 0)
        {
            // Nothing to play, but keep the envelope moving so the state is right
            // if a loop is assigned while the note is held.
            if (voice.held)
                voice.gain = juce::jmin (1.0f, voice.gain + attackStep * (float) numSamples);
            else
                voice.gain = juce::jmax (0.0f, voice.gain - releaseStep * (float) numSamples);
            continue;
        }

        // Destination: the slot's bus if available, otherwise the main bus.
        int bus = juce::jlimit (0, kNumOutputBuses - 1, slot.outputBus);
        if (outputs.left[(size_t) bus] == nullptr)
            bus = 0;
        float* outL = outputs.left[(size_t) bus];
        float* outR = outputs.right[(size_t) bus];
        if (outL == nullptr)
        {
            // No main bus either; just keep the envelope moving.
            voice.gain = voice.held ? juce::jmin (1.0f, voice.gain + attackStep * (float) numSamples)
                                    : juce::jmax (0.0f, voice.gain - releaseStep * (float) numSamples);
            continue;
        }
        outL += startSample;
        if (outR != nullptr)
            outR += startSample;

        const int n = sample->getNumSamples();
        const float* srcL = sample->audio.getReadPointer (0);
        const float* srcR = sample->getNumChannels() > 1 ? sample->audio.getReadPointer (1) : srcL;

        // Reads the loop at `phase` (0 <= phase < 1). Every index is wrapped
        // and clamped into [0, n), whatever the phase.
        auto readAt = [&] (double ph, float& l, float& r) noexcept
        {
            const double pos = ph * (double) n;
            int i0 = (int) pos;
            if (i0 >= n) i0 = n - 1;
            if (i0 < 0)  i0 = 0;
            double fracPart = pos - (double) i0;
            if (! (fracPart >= 0.0)) fracPart = 0.0;
            float t = (float) fracPart;
            if (t >= 1.0f)   // rounded up to the next sample (or pos was past the end)
            {
                t = 0.0f;
                i0 = i0 + 1 >= n ? 0 : i0 + 1;
            }
            const int im1 = i0 == 0 ? n - 1 : i0 - 1;
            const int i1  = i0 + 1 >= n ? 0 : i0 + 1;
            const int i2  = i1 + 1 >= n ? 0 : i1 + 1;
            if (linearInterpolation)
            {
                l = srcL[i0] + t * (srcL[i1] - srcL[i0]);
                r = srcR[i0] + t * (srcR[i1] - srcR[i0]);
                return;
            }
            l = hermite (srcL[im1], srcL[i0], srcL[i1], srcL[i2], t);
            r = hermite (srcR[im1], srcR[i0], srcR[i1], srcR[i2], t);
        };

        const double speed = globalSpeed * speedForIndex (slot.speedIndex);
        double phase = loopPhaseAt (segmentStartBeat, speed);
        const double phaseStep = bps * speed / kBeatsPerLoop;

        float gain = voice.gain;
        const bool held = voice.held;

        for (int i = 0; i < numSamples; ++i)
        {
            if (held)
                gain = juce::jmin (1.0f, gain + attackStep);
            else
            {
                gain -= releaseStep;
                if (gain <= 0.0f)
                {
                    gain = 0.0f;
                    break;
                }
            }

            float l, r;
            readAt (phase, l, r);

            l *= gain;
            r *= gain;

            if (outR != nullptr)
            {
                outL[i] += l;
                outR[i] += r;
            }
            else
            {
                outL[i] += 0.5f * (l + r);
            }

            phase += phaseStep;
            if (phase >= 1.0)
                phase -= std::floor (phase);
        }

        voice.gain = gain;
    }
}

void LoopEngine::publishSounding() noexcept
{
    for (int note = 0; note < kNumNotes; ++note)
    {
        const auto& v = voices[(size_t) note];
        sounding[(size_t) note].store (v.held || v.gain > 0.0f, std::memory_order_relaxed);
    }
}

} // namespace loopo2
