#include "TestHelpers.h"

using namespace loopo2;
using namespace loopo2::test;

namespace
{

// 48 kHz, 120 bpm => 24000 samples per beat, 96000 per 4-beat loop.
constexpr double kSr = 48000.0;
constexpr double kBpm = 120.0;
constexpr double kBeatsPerSample = kBpm / 60.0 / kSr;

// A ramp loop: sample i has value i/N, so the output (after the attack) *is*
// the loop phase. Cubic Hermite reproduces straight lines exactly, so this
// holds anywhere except right at the wrap point.
LoopSamplePtr rampLoop (int n = 1000)
{
    return makeRawLoop (n, 2, [n] (int, int i) { return (double) i / n; });
}

LoopSamplePtr dcLoop (float value, int channels = 2)
{
    return makeRawLoop (500, channels, [value] (int, int) { return value; });
}

double frac (double x) { return x - std::floor (x); }

class EngineTests : public juce::UnitTest
{
public:
    EngineTests() : juce::UnitTest ("Engine", "Loopo2") {}

    void runTest() override
    {
        beginTest ("loop phase handles negative beats");
        {
            expectWithinAbsoluteError (LoopEngine::loopPhaseAt (-1.0, 1.0), 0.75, 1e-12);
            expectWithinAbsoluteError (LoopEngine::loopPhaseAt (-4.0, 1.0), 0.0, 1e-12);
            expectWithinAbsoluteError (LoopEngine::loopPhaseAt (-5.0, 1.0), 0.75, 1e-12);
            const double p = LoopEngine::loopPhaseAt (-1.0e-12, 1.0);
            expect (p >= 0.0 && p < 1.0, "phase just below zero stays in [0,1)");
            expectWithinAbsoluteError (LoopEngine::loopPhaseAt (1.0, 2.0), 0.5, 1e-12);
            expectWithinAbsoluteError (LoopEngine::loopPhaseAt (1.0, 0.25), 1.0 / 16.0, 1e-12);
            expect (LoopEngine::loopPhaseAt (std::numeric_limits<double>::quiet_NaN(), 1.0) == 0.0);
        }

        beginTest ("note-on plays from the current point in the loop, not the start");
        {
            EngineRig rig (kSr);
            rig.table.slots[48].sample = rampLoop();
            auto out = rig.render (4800, EngineRig::playingAt (1.0, kBpm), EngineRig::noteOn (48));
            for (int k : { 1000, 2000, 4000 })
            {
                const double expected = frac ((1.0 + k * kBeatsPerSample) / 4.0);
                expectWithinAbsoluteError ((double) out.getSample (0, k), expected, 1e-4);
                expectWithinAbsoluteError ((double) out.getSample (1, k), expected, 1e-4);
            }
        }

        beginTest ("negative host time (count-in) reads inside the loop");
        {
            EngineRig rig (kSr);
            rig.table.slots[48].sample = rampLoop();
            auto out = rig.render (9600, EngineRig::playingAt (-3.0, kBpm), EngineRig::noteOn (48));
            for (int k : { 1000, 5000, 9000 })
            {
                const double expected = frac ((-3.0 + k * kBeatsPerSample) / 4.0);
                expectWithinAbsoluteError ((double) out.getSample (0, k), expected, 1e-4);
            }
            const auto range = out.findMinMax (0, 0, 9600);
            expect (range.getStart() >= -1e-4f && range.getEnd() <= 1.0f + 1e-4f, "output stays within the loop's values");
        }

        beginTest ("time from timeInSamples when the host gives no ppq");
        {
            EngineRig rig (kSr);
            rig.table.slots[48].sample = rampLoop();
            TransportInfo t;
            t.isPlaying = true;
            t.timeInSamples = -48000;   // beat -2 at 120 bpm
            t.bpm = kBpm;
            auto out = rig.render (4800, t, EngineRig::noteOn (48));
            expectWithinAbsoluteError ((double) out.getSample (0, 1000), frac ((-2.0 + 1000 * kBeatsPerSample) / 4.0), 1e-4);
        }

        beginTest ("tempo change keeps the loop locked to the beat");
        {
            EngineRig rig (kSr);
            rig.table.slots[48].sample = rampLoop();
            rig.render (4800, EngineRig::playingAt (0.0, 120.0), EngineRig::noteOn (48));
            // Host continues at the same beat but now at 60 bpm.
            const double beatNow = 4800 * kBeatsPerSample;
            auto out = rig.render (4800, EngineRig::playingAt (beatNow, 60.0));
            expectWithinAbsoluteError ((double) out.getSample (0, 0), frac (beatNow / 4.0), 1e-4);
            const double later = beatNow + 2400 * (60.0 / 60.0 / kSr);
            expectWithinAbsoluteError ((double) out.getSample (0, 2400), frac (later / 4.0), 1e-4);
        }

        beginTest ("global and per-loop speeds multiply");
        {
            EngineRig rig (kSr);
            rig.table.slots[48].sample = rampLoop();
            rig.table.slots[48].speedIndex = 3;   // 2x
            auto out = rig.render (4800, EngineRig::playingAt (0.3, kBpm), EngineRig::noteOn (48), 2.0);
            // speed 4 => one loop per beat
            const double beat = 0.3 + 3000 * kBeatsPerSample;
            expectWithinAbsoluteError ((double) out.getSample (0, 3000), frac (beat * 4.0 / 4.0), 1e-4);
        }

        beginTest ("MIDI is sample-accurate");
        {
            EngineRig rig (kSr);
            rig.table.slots[60].sample = dcLoop (0.5f);
            auto out = rig.render (512, EngineRig::playingAt (0.0, kBpm), EngineRig::noteOn (60, 100));
            expect (out.getMagnitude (0, 0, 100) == 0.0f, "silent before the note-on");
            expect (out.getSample (0, 100) > 0.0f, "sound starts at the note-on");
        }

        beginTest ("attack reaches full level, release fades to silence and frees the note");
        {
            EngineRig rig (kSr);
            rig.table.slots[60].sample = dcLoop (0.5f);
            auto held = rig.render (4800, EngineRig::playingAt (0.0, kBpm), EngineRig::noteOn (60));
            expectWithinAbsoluteError (held.getSample (0, 4000), 0.5f, 1e-6f);
            expect (rig.engine.isNoteSounding (60));

            const int releaseSamples = (int) (LoopEngine::kReleaseSeconds * kSr);
            auto releasing = rig.render (releaseSamples + 10, EngineRig::playingAt (0.1, kBpm), EngineRig::noteOff (60));
            expect (releasing.getSample (0, 10) > 0.0f && releasing.getSample (0, 10) < 0.5f, "fading");
            expect (releasing.getMagnitude (0, releaseSamples + 2, 8) == 0.0f, "silent after the release time");
            expect (! rig.engine.isNoteSounding (60));
        }

        beginTest ("re-trigger during release fades up from the current level (no click)");
        {
            EngineRig rig (kSr);
            rig.table.slots[60].sample = dcLoop (0.5f);
            rig.render (4800, EngineRig::playingAt (0.0, kBpm), EngineRig::noteOn (60));
            auto rel = rig.render (480, EngineRig::playingAt (0.1, kBpm), EngineRig::noteOff (60));
            const float lastLevel = rel.getSample (0, 479);
            auto again = rig.render (480, EngineRig::playingAt (0.2, kBpm), EngineRig::noteOn (60));
            expect (again.getSample (0, 0) >= lastLevel, "no drop to zero on re-trigger");
        }

        beginTest ("loops go to their output bus, or to main if that bus is off");
        {
            EngineRig rig (kSr);
            rig.table.slots[60].sample = dcLoop (0.5f);
            rig.table.slots[60].outputBus = 1;
            auto out = rig.render (4800, EngineRig::playingAt (0.0, kBpm), EngineRig::noteOn (60));
            expect (out.getMagnitude (0, 0, 4800) == 0.0f && out.getMagnitude (1, 0, 4800) == 0.0f, "main is silent");
            expect (out.getMagnitude (2, 0, 4800) > 0.4f, "bus 2 has the loop");

            EngineRig rig2 (kSr);
            rig2.table = rig.table;
            auto fallback = rig2.render (4800, EngineRig::playingAt (0.0, kBpm), EngineRig::noteOn (60), 1.0, false);
            expect (fallback.getMagnitude (0, 0, 4800) > 0.4f, "falls back to main when bus 2 is unavailable");
        }

        beginTest ("mono loop plays on both channels");
        {
            EngineRig rig (kSr);
            rig.table.slots[60].sample = rampLoop();
            rig.table.slots[60].sample = makeRawLoop (1000, 1, [] (int, int i) { return i / 1000.0; });
            auto out = rig.render (4800, EngineRig::playingAt (0.0, kBpm), EngineRig::noteOn (60));
            expectWithinAbsoluteError (out.getSample (0, 3000), out.getSample (1, 3000), 1e-7f);
            expect (out.getSample (0, 3000) > 0.0f);
        }

        beginTest ("stopped transport free-runs so held notes keep looping");
        {
            EngineRig rig (kSr);
            rig.table.slots[48].sample = rampLoop();
            TransportInfo stopped;
            stopped.isPlaying = false;
            stopped.ppqPosition = 7.0;   // a stopped host keeps reporting where it sits
            stopped.bpm = kBpm;
            rig.render (4800, stopped, EngineRig::noteOn (48));
            auto out = rig.render (4800, stopped);
            // Continued from beat 0.2 rather than jumping back to the stopped position.
            expectWithinAbsoluteError ((double) out.getSample (0, 0), frac ((4800 * kBeatsPerSample) / 4.0), 1e-4);
        }

        beginTest ("bad host values don't break playback");
        {
            EngineRig rig (kSr);
            rig.table.slots[48].sample = rampLoop();
            TransportInfo t;
            t.isPlaying = true;
            t.ppqPosition = std::numeric_limits<double>::quiet_NaN();
            t.bpm = 0.0;
            auto out = rig.render (4800, t, EngineRig::noteOn (48), std::numeric_limits<double>::infinity());
            bool finite = true;
            for (int i = 0; i < 4800; ++i)
                finite = finite && std::isfinite (out.getSample (0, i));
            expect (finite, "all output finite");
            expectWithinAbsoluteError (rig.engine.getTransport().getBpm(), 120.0, 1e-9);
        }

        beginTest ("no table, or a note with no loop, is silent and safe");
        {
            LoopEngine engine;
            engine.prepare (kSr);
            juce::AudioBuffer<float> out (2, 256);
            out.clear();
            LoopEngine::Outputs outputs;
            outputs.left[0] = out.getWritePointer (0);
            outputs.right[0] = out.getWritePointer (1);
            engine.process (nullptr, EngineRig::playingAt (0.0, kBpm), 1.0, EngineRig::noteOn (10), outputs, 256);
            expect (out.getMagnitude (0, 256) == 0.0f);

            EngineRig rig (kSr);
            auto silent = rig.render (256, EngineRig::playingAt (0.0, kBpm), EngineRig::noteOn (10));
            expect (silent.getMagnitude (0, 256) == 0.0f);
        }

        beginTest ("tiny loops (1-3 samples) don't read out of range");
        {
            for (int n = 1; n <= 3; ++n)
            {
                EngineRig rig (kSr);
                rig.table.slots[48].sample = makeRawLoop (n, 2, [] (int, int) { return 0.25; });
                auto out = rig.render (1000, EngineRig::playingAt (-0.5, kBpm), EngineRig::noteOn (48));
                expectWithinAbsoluteError (out.getSample (0, 900), 0.25f, 1e-6f);
            }
        }
    }
};

static EngineTests engineTests;

} // namespace
