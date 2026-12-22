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

        beginTest ("stopping in the middle of a note keeps looping from where it was (like v1)");
        {
            // Playing at beat 10.3, then the host stops. Logic may report the
            // playhead jumping back to where playback started; we ignore
            // positions while stopped and carry on seamlessly.
            EngineRig rig (kSr);
            rig.table.slots[48].sample = rampLoop();
            rig.render (4800, EngineRig::playingAt (10.3, kBpm), EngineRig::noteOn (48));
            TransportInfo stopped;
            stopped.isPlaying = false;
            stopped.ppqPosition = 0.0;
            stopped.bpm = kBpm;
            auto out = rig.render (48000, stopped);   // a full second stopped
            const double startBeat = 10.3 + 4800 * kBeatsPerSample;
            for (int i : { 0, 1, 24000, 47999 })
                expectWithinAbsoluteError ((double) out.getSample (0, i),
                                           frac ((startBeat + i * kBeatsPerSample) / 4.0), 1e-4,
                                           "sample " + juce::String (i));

            // Moving the playhead while stopped doesn't move the loop either.
            stopped.ppqPosition = 3.0;
            auto later = rig.render (100, stopped);
            expectWithinAbsoluteError ((double) later.getSample (0, 0),
                                       frac ((startBeat + 48000 * kBeatsPerSample) / 4.0), 1e-4);

            // Starting again snaps back to the host's position.
            auto playing = rig.render (100, EngineRig::playingAt (5.0, kBpm));
            expectWithinAbsoluteError ((double) playing.getSample (0, 0), frac (5.0 / 4.0), 1e-4);
        }

        beginTest ("a playing host that repeats its position doesn't replay the same block");
        {
            // Logic may hand back the same ppq for consecutive render calls.
            // Snapping to it would play one block's slice over and over.
            EngineRig rig (kSr);
            rig.table.slots[48].sample = rampLoop();
            auto info = EngineRig::playingAt (10.0, kBpm);
            info.timeInSamples = 0;
            rig.render (480, info, EngineRig::noteOn (48));
            info.timeInSamples = 480;                       // time moved, ppq didn't
            auto out = rig.render (480, info);
            expectWithinAbsoluteError ((double) out.getSample (0, 0),
                                       frac ((10.0 + 480 * kBeatsPerSample) / 4.0), 1e-4, "carries on");
            expectEquals (rig.engine.getTransport().getStalePositionCount(), 1);

            info.timeInSamples.reset();                     // no time at all: same rule
            out = rig.render (480, info);
            expectWithinAbsoluteError ((double) out.getSample (0, 0),
                                       frac ((10.0 + 960 * kBeatsPerSample) / 4.0), 1e-4, "still carries on");
            expectEquals (rig.engine.getTransport().getStalePositionCount(), 2);

            // A moving position snaps as always.
            info = EngineRig::playingAt (20.0, kBpm);
            info.timeInSamples = 5000;
            out = rig.render (480, info);
            expectWithinAbsoluteError ((double) out.getSample (0, 0), frac (20.0 / 4.0), 1e-4, "snaps");

            // Same position AND same sample time, which is what a frozen
            // playhead reports (both come from the same host callback): that
            // must carry on too, or the block repeats for as long as it lasts.
            auto again = rig.render (480, info);
            expectWithinAbsoluteError ((double) again.getSample (0, 0),
                                       frac ((20.0 + 480 * kBeatsPerSample) / 4.0), 1e-4, "frozen position and time");
            again = rig.render (480, info);
            expectWithinAbsoluteError ((double) again.getSample (0, 0),
                                       frac ((20.0 + 960 * kBeatsPerSample) / 4.0), 1e-4, "still frozen");
            expectEquals (rig.engine.getTransport().getStalePositionCount(), 4);

            // When the host moves again, snap to it.
            info.ppqPosition = 30.0;
            info.timeInSamples = 9000;
            out = rig.render (480, info);
            expectWithinAbsoluteError ((double) out.getSample (0, 0), frac (30.0 / 4.0), 1e-4, "snaps again");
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

        beginTest ("a host far from the sample count gets snapped to: beats line up exactly");
        {
            // The host's tempo drops from 120 to 60 bpm 100 samples into a
            // block, which it can't express. The next block must start exactly
            // where the host says (a jump in the read position is accepted),
            // so the loop's beats line up with the bar's from then on.
            EngineRig rig (kSr);
            rig.table.slots[48].sample = rampLoop();
            constexpr int block = 512;
            const double changeAt = 3.0 * block + 100.0;
            auto trueBeat = [&] (double sample)
            {
                return sample <= changeAt ? sample * (120.0 / 60.0 / kSr)
                                          : changeAt * (120.0 / 60.0 / kSr) + (sample - changeAt) * (60.0 / 60.0 / kSr);
            };
            for (int b = 0; b < 10; ++b)
            {
                const double start = (double) b * block;
                auto chunk = rig.render (block, EngineRig::playingAt (trueBeat (start), start <= changeAt ? 120.0 : 60.0),
                                         b == 0 ? EngineRig::noteOn (48) : juce::MidiBuffer());
                if (b >= 4)
                {
                    expectWithinAbsoluteError ((double) chunk.getSample (0, 0), frac (trueBeat (start) / 4.0), 1e-4,
                                               "block " + juce::String (b) + " starts at the host's position");
                    expectWithinAbsoluteError ((double) chunk.getSample (0, 300), frac (trueBeat (start + 300) / 4.0), 1e-4);
                }
            }

            // A relocation lands exactly too.
            auto out = rig.render (512, EngineRig::playingAt (37.0, 120.0));
            expectWithinAbsoluteError ((double) out.getSample (0, 0), frac (37.0 / 4.0), 1e-4);
        }

        beginTest ("Logic's rounded positions: counts samples, no per-block wobble, no re-syncs");
        {
            // Logic 10.7.7 reports ppq rounded up to 1/15360 beat. Snapping
            // to that every block would start each block up to a sample and a
            // half early or late.
            for (double bpm : { 120.0, 61.0, 20.0 })
            {
                EngineRig rig (kSr);
                rig.table.slots[48].sample = rampLoop();
                const double bps = bpm / 60.0 / kSr;
                double prevEnd = 0.0;
                bool smooth = true;
                for (int b = 0; b < 200; ++b)
                {
                    const double trueBeat = 3.0 + b * 1000 * bps;
                    rig.render (1000, EngineRig::playingAt (std::ceil (trueBeat * 15360.0 - 1e-9) / 15360.0, bpm),
                                b == 0 ? EngineRig::noteOn (48) : juce::MidiBuffer());
                    const double start = rig.engine.getTransport().getBlockStartBeat();
                    if (b > 0)
                        smooth = smooth && std::abs (start - prevEnd) < 1e-9;
                    prevEnd = start + 1000 * bps;
                    expect (std::abs (start - trueBeat) <= 2.0 / 15360.0 + 1e-9, "stays within the host's rounding");
                }
                expect (smooth, "every block starts where the last ended, at " + juce::String (bpm) + " bpm");
                expectEquals (rig.engine.getTransport().getResyncCount(), 0);
            }
        }

        beginTest ("a tempo ramp the host can't express: the offset stays bounded");
        {
            // The host's tempo rises smoothly; it reports the start-of-block
            // tempo. Counting at that tempo falls behind; re-syncs keep the
            // offset within the tolerance.
            EngineRig rig (kSr);
            rig.table.slots[48].sample = rampLoop();
            double beat = 0.0;
            double worst = 0.0;
            for (int b = 0; b < 300; ++b)
            {
                const double bpmStart = 100.0 + b * 0.2, bpmEnd = 100.0 + (b + 1) * 0.2;
                rig.render (512, EngineRig::playingAt (beat, bpmStart), b == 0 ? EngineRig::noteOn (48) : juce::MidiBuffer());
                worst = std::max (worst, std::abs (rig.engine.getTransport().getBlockStartBeat() - beat) * kSr * 60.0 / bpmStart);
                beat += 512.0 * 0.5 * (bpmStart + bpmEnd) / 60.0 / kSr;
            }
            expect (worst <= TransportTracker::kSnapToleranceSamples + 1e-6, "worst " + juce::String (worst) + " samples");
            expect (rig.engine.getTransport().getResyncCount() > 0, "re-synced along the way");
        }

        beginTest ("random tempos, positions, block sizes and speeds: always finite and in range");
        {
            juce::Random rng (1234);
            for (int run = 0; run < 20; ++run)
            {
                EngineRig rig (rng.nextBool() ? 44100.0 : 8000.0 + rng.nextInt (184000));
                rig.table.slots[48].sample = makeRawLoop (1 + rng.nextInt (5000), 2, [] (int, int) { return 0.25; });
                rig.table.slots[50].sample = makeRawLoop (1 + rng.nextInt (3), 1, [] (int, int) { return 0.25; });
                rig.table.slots[50].speedIndex = rng.nextInt (kNumSpeeds);
                double beat = (rng.nextDouble() - 0.5) * 1.0e6;
                bool ok = true;
                for (int b = 0; b < 300 && ok; ++b)
                {
                    TransportInfo t;
                    t.isPlaying = rng.nextInt (10) != 0;
                    const int pick = rng.nextInt (12);
                    if (pick == 0)      beat = (rng.nextDouble() - 0.5) * 1.0e12;           // absurd
                    else if (pick == 1) beat = std::numeric_limits<double>::quiet_NaN();
                    else if (pick == 2) beat = (rng.nextDouble() - 0.5) * 100.0;            // relocate
                    else                beat += rng.nextDouble() * 0.2;                     // normal-ish
                    t.ppqPosition = beat;
                    if (std::isnan (beat)) beat = 0.0;
                    const int bpmPick = rng.nextInt (6);
                    t.bpm = bpmPick == 0 ? 0.0 : bpmPick == 1 ? 1.0e9 : bpmPick == 2 ? -50.0 : 1.0 + rng.nextDouble() * 1999.0;
                    juce::MidiBuffer midi;
                    if (b == 0)
                    {
                        midi.addEvent (juce::MidiMessage::noteOn (1, 48, (juce::uint8) 100), 0);
                        midi.addEvent (juce::MidiMessage::noteOn (1, 50, (juce::uint8) 100), 0);
                    }
                    const double speeds[] = { 1.0, 0.25, 4.0, 0.0, -1.0, std::numeric_limits<double>::infinity() };
                    auto out = rig.render (1 + rng.nextInt (2048), t, midi, speeds[rng.nextInt (6)]);
                    for (int ch = 0; ch < 2 && ok; ++ch)
                        for (int i = 0; i < out.getNumSamples() && ok; ++i)
                        {
                            const float v = out.getSample (ch, i);
                            ok = std::isfinite (v) && std::abs (v) <= 0.5f + 1e-5f;   // two loops of 0.25
                        }
                }
                expect (ok, "run " + juce::String (run) + ": output finite and bounded");
            }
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
