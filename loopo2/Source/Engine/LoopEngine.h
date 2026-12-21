#pragma once

#include "LoopTable.h"
#include "TransportTracker.h"

#include <juce_audio_basics/juce_audio_basics.h>
#include <array>
#include <atomic>

namespace loopo2
{

// The real-time part of Loopo2. Owns per-note voice state (held / envelope)
// and renders all sounding loops into up to 15 stereo output buses.
//
// Model: every loop is always "playing" on a virtual timeline 4 beats long
// (scaled by speed). Note-on fades it in at whatever point it is at, note-off
// fades it out. Nothing here allocates, locks or frees memory.
class LoopEngine
{
public:
    static constexpr double kAttackSeconds = 0.001;
    static constexpr double kReleaseSeconds = 0.05;

    // Channel pointers for each output bus. A null left pointer means that
    // bus is unavailable (disabled by the host); its loops go to bus 0
    // instead. A null right pointer means the bus is mono.
    struct Outputs
    {
        std::array<float*, kNumOutputBuses> left {};
        std::array<float*, kNumOutputBuses> right {};
    };

    void prepare (double sampleRate);
    void reset();   // all notes off, envelopes to zero

    // Renders numSamples, *adding* into the outputs (clear them first).
    // `table` may be null (nothing loaded). MIDI events are applied
    // sample-accurately.
    void process (const LoopTable* table,
                  const TransportInfo& transport,
                  double globalSpeed,
                  const juce::MidiBuffer& midi,
                  const Outputs& outputs,
                  int numSamples) noexcept;

    // For the GUI: is this note currently audible (held or releasing)?
    bool isNoteSounding (int note) const noexcept;
    int getNumSounding() const noexcept;   // audio thread

    // Where in its source a loop is at `beat`, as a fraction 0 <= p < 1.
    // Exposed for tests. Handles negative beats.
    static double loopPhaseAt (double beat, double speed) noexcept;

    const TransportTracker& getTransport() const noexcept { return transport; }

    // Linear instead of cubic interpolation, as v1 did (the plugin's
    // Advanced > Linear interpolation setting).
    void setLinearInterpolation (bool shouldBeLinear) noexcept { linearInterpolation = shouldBeLinear; }

private:
    struct Voice
    {
        bool held = false;
        float gain = 0.0f;   // envelope, 0..1
    };

    void handleMidi (const juce::MidiMessage& m) noexcept;
    void renderSegment (const LoopTable& table, double speed, const Outputs& outputs,
                        int startSample, int numSamples) noexcept;
    void advanceEnvelopesOnly (int numSamples) noexcept;
    void publishSounding() noexcept;

    double sampleRate = 44100.0;
    bool linearInterpolation = false;
    float attackStep = 1.0f;
    float releaseStep = 1.0f;
    TransportTracker transport;
    std::array<Voice, kNumNotes> voices {};
    std::array<std::atomic<bool>, kNumNotes> sounding {};
};

} // namespace loopo2
