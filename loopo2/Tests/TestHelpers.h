#pragma once

#include "Engine/LoopEngine.h"

#include <juce_audio_basics/juce_audio_basics.h>

namespace loopo2::test
{

// A loop whose samples are exactly `value(i)`, without going through FLAC
// (engine tests want exact values).
template <typename Fn>
inline LoopSamplePtr makeRawLoop (int numSamples, int numChannels, Fn value)
{
    auto s = std::make_shared<LoopSample>();
    s->audio.setSize (numChannels, numSamples);
    for (int ch = 0; ch < numChannels; ++ch)
        for (int i = 0; i < numSamples; ++i)
            s->audio.setSample (ch, i, (float) value (ch, i));
    s->name = "raw";
    return s;
}

// Renders `numSamples` through the engine into a stereo main bus plus a
// second stereo bus. Returns a 4-channel buffer: L1 R1 L2 R2.
struct EngineRig
{
    LoopEngine engine;
    LoopTable table;
    double sampleRate = 48000.0;

    explicit EngineRig (double sr = 48000.0) : sampleRate (sr) { engine.prepare (sr); }

    juce::AudioBuffer<float> render (int numSamples, const TransportInfo& transport,
                                     const juce::MidiBuffer& midi = {}, double globalSpeed = 1.0,
                                     bool bus2Available = true)
    {
        juce::AudioBuffer<float> out (4, numSamples);
        out.clear();
        LoopEngine::Outputs outputs;
        outputs.left[0] = out.getWritePointer (0);
        outputs.right[0] = out.getWritePointer (1);
        if (bus2Available)
        {
            outputs.left[1] = out.getWritePointer (2);
            outputs.right[1] = out.getWritePointer (3);
        }
        engine.process (&table, transport, globalSpeed, midi, outputs, numSamples);
        return out;
    }

    static TransportInfo playingAt (double ppq, double bpm)
    {
        TransportInfo t;
        t.isPlaying = true;
        t.ppqPosition = ppq;
        t.bpm = bpm;
        return t;
    }

    static juce::MidiBuffer noteOn (int note, int offset = 0)
    {
        juce::MidiBuffer m;
        m.addEvent (juce::MidiMessage::noteOn (1, note, (juce::uint8) 100), offset);
        return m;
    }

    static juce::MidiBuffer noteOff (int note, int offset = 0)
    {
        juce::MidiBuffer m;
        m.addEvent (juce::MidiMessage::noteOff (1, note), offset);
        return m;
    }
};

} // namespace loopo2::test
