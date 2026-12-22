#include "Plugin/PluginProcessor.h"

using namespace loopo2;

namespace
{

LoopSamplePtr makeLoop (float value, int numSamples = 2000)
{
    juce::AudioBuffer<float> b (2, numSamples);
    for (int ch = 0; ch < 2; ++ch)
        juce::FloatVectorOperations::fill (b.getWritePointer (ch), value, numSamples);
    return makeLoopFromAudio (b, 44100.0, "dc" + juce::String (value)).sample;
}

class ProcessorTests : public juce::UnitTest
{
public:
    ProcessorTests() : juce::UnitTest ("Processor", "Loopo2") {}

    void runTest() override
    {
        beginTest ("state round trip through the processor");
        {
            Loopo2Processor a;
            a.setLoop (48, makeLoop (0.25f));
            a.setLoop (50, makeLoop (0.5f));
            a.setLoopOutput (50, 7);
            a.setLoopSpeed (50, 0);
            a.setPresetName ("round trip");
            auto* speed = a.getParameters().getParameter (Loopo2Processor::kGlobalSpeedParamId);
            speed->setValueNotifyingHost (speed->convertTo0to1 (4.0f));

            juce::MemoryBlock blob;
            a.getStateInformation (blob);

            Loopo2Processor b;
            b.setStateInformation (blob.getData(), (int) blob.getSize());

            expectEquals (b.getPresetName(), juce::String ("round trip"));
            expect (b.getSlot (48).sample != nullptr && b.getSlot (50).sample != nullptr);
            expect (b.getSlot (49).sample == nullptr);
            expectEquals (b.getSlot (50).outputBus, 7);
            expectEquals (b.getSlot (50).speedIndex, 0);
            expectEquals (b.getSlot (48).sample->name, a.getSlot (48).sample->name);
            expect (b.getSlot (48).sample->flacData == a.getSlot (48).sample->flacData);
            expectEquals (b.getSlot (50).sample->audio.getSample (1, 100), 0.5f);
            auto* bSpeed = b.getParameters().getParameter (Loopo2Processor::kGlobalSpeedParamId);
            expectEquals ((int) std::lround (bSpeed->convertFrom0to1 (bSpeed->getValue())), 4);

            juce::MemoryBlock blob2;
            b.getStateInformation (blob2);
            expect (blob == blob2, "saving a loaded state gives the same bytes");
        }

        beginTest ("bad state leaves the processor as it was");
        {
            Loopo2Processor p;
            p.setLoop (60, makeLoop (0.1f));
            p.setStateInformation ("junk!", 5);
            expect (p.getSlot (60).sample != nullptr);
            expect (p.getStatus().contains ("Couldn't"));
        }

        beginTest ("a loop with undecodable audio is reported; the rest still load");
        {
            state::Snapshot snap;
            state::LoopEntry good, bad;
            good.note = 60; good.name = "good"; good.flac = makeLoop (0.3f)->flacData;
            bad.note = 61;  bad.name = "bad";
            bad.flac = juce::MemoryBlock ("fLaC", 4);
            juce::Random rng (3);
            for (int i = 0; i < 2000; ++i)
                bad.flac.append (&i, 1);   // FLAC magic, then junk
            snap.loops = { good, bad };
            const auto blob = state::serialize (snap);

            Loopo2Processor p;
            p.setStateInformation (blob.getData(), (int) blob.getSize());
            expect (p.getSlot (60).sample != nullptr);
            expect (p.getSlot (61).sample == nullptr);
            expect (p.getStatus().contains ("problem"), p.getStatus());
        }

        beginTest ("processBlock renders a held note with no playhead (free-run)");
        {
            Loopo2Processor p;
            p.setLoop (60, makeLoop (0.5f));
            p.prepareToPlay (44100.0, 512);
            juce::AudioBuffer<float> buffer (p.getTotalNumOutputChannels(), 512);
            juce::MidiBuffer midi;
            midi.addEvent (juce::MidiMessage::noteOn (1, 60, (juce::uint8) 100), 0);
            p.processBlock (buffer, midi);
            midi.clear();
            p.processBlock (buffer, midi);
            expectWithinAbsoluteError (buffer.getSample (0, 300), 0.5f, 1e-5f);
            expect (p.getEngine().isNoteSounding (60));
            p.releaseResources();
        }

        beginTest ("loop changes reach the audio thread; many publishes don't leak or crash");
        {
            Loopo2Processor p;
            p.prepareToPlay (44100.0, 256);
            juce::AudioBuffer<float> buffer (2, 256);
            juce::MidiBuffer midi;
            midi.addEvent (juce::MidiMessage::noteOn (1, 62, (juce::uint8) 100), 0);
            p.processBlock (buffer, midi);

            auto loop = makeLoop (0.3f);
            for (int i = 0; i < 500; ++i)
            {
                p.setLoop (62, (i % 2) ? loop : nullptr);
                if (i % 3 == 0)
                {
                    midi.clear();
                    p.processBlock (buffer, midi);
                }
            }
            p.setLoop (62, loop);
            midi.clear();
            p.processBlock (buffer, midi);
            p.processBlock (buffer, midi);
            expectWithinAbsoluteError (buffer.getSample (0, 200), 0.3f, 1e-5f);
        }

        beginTest ("loop changes while the audio thread runs");
        {
            Loopo2Processor p;
            p.prepareToPlay (44100.0, 64);
            std::atomic<bool> stop { false };
            std::thread audio ([&]
            {
                juce::AudioBuffer<float> buffer (2, 64);
                juce::MidiBuffer midi;
                midi.addEvent (juce::MidiMessage::noteOn (1, 64, (juce::uint8) 100), 0);
                while (! stop)
                {
                    p.processBlock (buffer, midi);
                    midi.clear();
                }
            });
            auto a = makeLoop (0.2f), b = makeLoop (0.4f, 333);
            for (int i = 0; i < 3000; ++i)
                p.setLoop (64, (i % 3 == 0) ? nullptr : ((i % 3 == 1) ? a : b));
            stop = true;
            audio.join();
            expect (true, "no crash");
        }

        beginTest ("linear interpolation setting: saved with the state, and changes the sound");
        {
            // A loop with a curve in it (linear and cubic interpolation differ).
            auto curved = makeLoopFromAudio ([]
            {
                juce::AudioBuffer<float> b (1, 37);
                for (int i = 0; i < 37; ++i)
                    b.setSample (0, i, 0.5f * (float) std::sin (i * 0.9));
                return b;
            }(), 44100.0, "curve").sample;

            auto render = [&] (bool linear)
            {
                Loopo2Processor p;
                p.setLoop (60, curved);
                p.getParameters().getParameter (Loopo2Processor::kLinearInterpolationParamId)
                    ->setValueNotifyingHost (linear ? 1.0f : 0.0f);
                p.prepareToPlay (44100.0, 512);
                juce::AudioBuffer<float> buffer (p.getTotalNumOutputChannels(), 512);
                juce::MidiBuffer midi;
                midi.addEvent (juce::MidiMessage::noteOn (1, 60, (juce::uint8) 100), 0);
                p.processBlock (buffer, midi);
                p.releaseResources();
                return buffer;
            };
            const auto cubic = render (false), linear = render (true);
            float maxDiff = 0.0f;
            for (int i = 100; i < 512; ++i)
                maxDiff = juce::jmax (maxDiff, std::abs (cubic.getSample (0, i) - linear.getSample (0, i)));
            expectGreaterThan (maxDiff, 1.0e-3f, "linear and cubic sound different");

            Loopo2Processor a;
            expect (a.getParameters().getRawParameterValue (Loopo2Processor::kLinearInterpolationParamId)->load() < 0.5f,
                    "cubic by default");
            a.getParameters().getParameter (Loopo2Processor::kLinearInterpolationParamId)->setValueNotifyingHost (1.0f);
            juce::MemoryBlock saved;
            a.getStateInformation (saved);
            Loopo2Processor b;
            b.setStateInformation (saved.getData(), (int) saved.getSize());
            expect (b.getParameters().getRawParameterValue (Loopo2Processor::kLinearInterpolationParamId)->load() >= 0.5f,
                    "restored from state");
            expect (! b.getParameters().getParameter (Loopo2Processor::kLinearInterpolationParamId)->isAutomatable());
        }

        beginTest ("bus layouts");
        {
            Loopo2Processor p;
            using Set = juce::AudioChannelSet;
            juce::AudioProcessor::BusesLayout mainOnly;
            mainOnly.outputBuses.add (Set::stereo());
            for (int i = 1; i < kNumOutputBuses; ++i)
                mainOnly.outputBuses.add (Set::disabled());
            expect (p.checkBusesLayoutSupported (mainOnly));

            auto all = mainOnly;
            for (int i = 1; i < kNumOutputBuses; ++i)
                all.outputBuses.getReference (i) = Set::stereo();
            expect (p.checkBusesLayoutSupported (all));

            auto monoAux = all;
            monoAux.outputBuses.getReference (3) = Set::mono();
            expect (p.checkBusesLayoutSupported (monoAux));

            auto monoMain = mainOnly;   // Logic's Mono variant
            monoMain.outputBuses.getReference (0) = Set::mono();
            expect (p.checkBusesLayoutSupported (monoMain));

            auto quadMain = mainOnly;
            quadMain.outputBuses.getReference (0) = Set::quadraphonic();
            expect (! p.checkBusesLayoutSupported (quadMain));

            auto noMain = all;
            noMain.outputBuses.getReference (0) = Set::disabled();
            expect (! p.checkBusesLayoutSupported (noMain));

            auto withInput = mainOnly;
            withInput.inputBuses.add (Set::stereo());
            expect (! p.isBusesLayoutSupported (withInput));

            expect (p.enableAllBuses());
            expectEquals (p.getTotalNumOutputChannels(), 2 * kNumOutputBuses);
        }

        beginTest ("mono main (Logic's Mono variant) plays the loop mixed to mono");
        {
            Loopo2Processor p;
            using Set = juce::AudioChannelSet;
            juce::AudioProcessor::BusesLayout monoMain;
            monoMain.outputBuses.add (Set::mono());
            for (int i = 1; i < kNumOutputBuses; ++i)
                monoMain.outputBuses.add (Set::disabled());
            expect (p.setBusesLayout (monoMain));
            expectEquals (p.getTotalNumOutputChannels(), 1);
            p.prepareToPlay (44100.0, 512);
            p.setLoop (40, makeLoop (0.5f));
            p.setLoopOutput (40, 3);            // routed to 7-8: off, so it plays on Main
            juce::AudioBuffer<float> buffer (1, 512);
            juce::MidiBuffer midi;
            midi.addEvent (juce::MidiMessage::noteOn (1, 40, (juce::uint8) 100), 0);
            p.processBlock (buffer, midi);
            midi.clear();
            p.processBlock (buffer, midi);
            expect (buffer.getMagnitude (0, 0, 512) > 0.4f, "the mono main has the loop");
        }

        beginTest ("all 15 buses: a loop lands on the last bus");
        {
            Loopo2Processor p;
            p.enableAllBuses();
            p.prepareToPlay (44100.0, 512);
            p.setLoop (40, makeLoop (0.5f));
            p.setLoopOutput (40, kNumOutputBuses - 1);
            juce::AudioBuffer<float> buffer (p.getTotalNumOutputChannels(), 512);
            juce::MidiBuffer midi;
            midi.addEvent (juce::MidiMessage::noteOn (1, 40, (juce::uint8) 100), 0);
            p.processBlock (buffer, midi);
            midi.clear();
            p.processBlock (buffer, midi);
            expect (buffer.getMagnitude (0, 0, 512) == 0.0f, "main silent");
            expect (buffer.getMagnitude (28, 0, 512) > 0.4f && buffer.getMagnitude (29, 0, 512) > 0.4f, "bus 15 has it");
            expectEquals ((int) p.getActiveOutputMask(), 0x7FFF, "readout: all 15 outputs");
            expectEquals (p.getLastBlockChannels(), 30);
        }

        beginTest ("audio stats: load, block size, and position jumps");
        {
            struct Head : juce::AudioPlayHead
            {
                double ppq = 0.0;
                juce::Optional<PositionInfo> getPosition() const override
                {
                    PositionInfo info;
                    info.setIsPlaying (true);
                    info.setPpqPosition (ppq);
                    info.setBpm (120.0);
                    return info;
                }
            } head;

            Loopo2Processor p;
            p.prepareToPlay (48000.0, 480);
            p.setPlayHead (&head);
            juce::AudioBuffer<float> buffer (p.getTotalNumOutputChannels(), 480);
            juce::MidiBuffer midi;
            for (int i = 0; i < 10; ++i)            // 480 samples at 120 bpm, 48k = 0.02 beats
            {
                p.processBlock (buffer, midi);
                head.ppq += 0.02;
            }
            auto s = p.takeAudioStats();
            expectEquals (s.lastBlockSize, 480);
            expectEquals (s.positionJumps, 0, "steady playback: no jumps");
            expect (s.peakLoadPercent > 0.0 && s.peakLoadPercent < 100.0);
            const auto again = p.takeAudioStats();
            expectEquals (again.peakLoadPercent, 0.0, "peak resets when read");
            expect (again.peakLoadEverPercent > 0.0 && again.peakLoadEverPercent >= s.peakLoadPercent,
                    "the all-time peak doesn't");

            expect (s.worstPositionErrorSamples < 0.001, "steady playback: beat matches the sample count");
            expectEquals (s.unevenBlocks, 0);
            expect (! s.v1OffsetSamples.has_value(), "no sample time from this host");

            expectEquals (s.resyncs, 0);
            head.ppq += 3.0 / 24000.0;              // the host is 3 samples late (24000 per beat)
            p.processBlock (buffer, midi);
            s = p.takeAudioStats();
            expectWithinAbsoluteError (s.positionErrorSamples, 3.0, 0.001);
            expectEquals (s.unevenBlocks, 1);
            expectEquals (s.positionJumps, 0);
            expectWithinAbsoluteError (s.hostOffsetSamples, 3.0, 0.001, "Loopo2 kept counting");
            expectEquals (s.resyncs, 0);
            head.ppq += 0.02;
            p.processBlock (buffer, midi);
            s = p.takeAudioStats();
            expectWithinAbsoluteError (s.positionErrorSamples, 0.0, 0.001);
            expectWithinAbsoluteError (s.worstPositionErrorSamples, 3.0, 0.001, "the worst stays");
            expectEquals (s.unevenBlocks, 1);
            expectWithinAbsoluteError (s.worstHostOffsetSamples, 3.0, 0.001);
            head.ppq += 0.02 + 10.0 / 24000.0;      // 10 more: past the tolerance
            p.processBlock (buffer, midi);
            expectEquals (p.takeAudioStats().resyncs, 1);

            head.ppq = 50.0;                        // a locate
            p.processBlock (buffer, midi);
            s = p.takeAudioStats();
            expectEquals (s.positionJumps, 1);
            expectEquals (s.resyncs, 2);
            expectWithinAbsoluteError (s.worstPositionErrorSamples, 10.0, 0.001, "a jump isn't a step error");
            p.setPlayHead (nullptr);
        }

        beginTest ("v1 offset: where v1 would be in the loop");
        {
            const auto offset = Loopo2Processor::v1LoopOffsetSamples;
            // 120 bpm at 48k: 24000 samples a beat, constant tempo: the same place.
            expectWithinAbsoluteError (offset (24000 * 37, 37.0, 120.0, 48000.0), 0.0, 0.001);
            expectWithinAbsoluteError (offset (-24000, -1.0, 120.0, 48000.0), 0.0, 0.001);
            // Bars 1-4 at 120, then 100 bpm: at bar 5 (beat 16) v1 is mid-loop,
            // however playback got there: 384000 % 115200 = 38400.
            expectWithinAbsoluteError (offset (24000 * 16, 16.0, 100.0, 48000.0), 38400.0, 0.001);
            // Constant 117 bpm at 44.1k: a loop isn't a whole number of samples,
            // so v1 creeps ahead: about half a sample per loop.
            const double loop = 4.0 * 60.0 / 117.0 * 44100.0;
            expectWithinAbsoluteError (offset ((juce::int64) std::llround (loop * 100.0), 400.0, 117.0, 44100.0), 53.8, 1.0);
        }

        beginTest ("output names and the outputs readout");
        {
            expectEquals (outputBusName (0), juce::String ("Main"));
            expectEquals (outputBusName (1), juce::String ("3-4"));
            expectEquals (outputBusName (14), juce::String ("29-30"));
            expectEquals (parseOutputBus ("Main"), 0);
            expectEquals (parseOutputBus ("3-4"), 1);
            expectEquals (parseOutputBus ("29-30"), 14);
            expectEquals (parseOutputBus ("1"), 0);
            expectEquals (parseOutputBus ("15"), 14);
            for (auto bad : { "", "0", "16", "4-5", "31-32", "x" })
                expectEquals (parseOutputBus (bad), -1, juce::String ("rejects '") + bad + "'");

            expectEquals (Loopo2Processor::describeOutputs (0), juce::String ("none"));
            expectEquals (Loopo2Processor::describeOutputs (0b101), juce::String ("Main, 5-6"));
            expectEquals (Loopo2Processor::describeOutputs (0x7FFF), juce::String ("all 15 (Main, 3-4 ... 29-30)"));

            // Main only (Logic's Stereo version, if it disables the rest):
            // the readout says so, and a loop routed to 3-4 plays on Main.
            Loopo2Processor p;
            expectEquals (p.getLastBlockChannels(), 0, "nothing processed yet");
            p.prepareToPlay (44100.0, 512);
            p.setLoop (40, makeLoop (0.5f));
            p.setLoopOutput (40, 1);
            juce::AudioBuffer<float> buffer (p.getTotalNumOutputChannels(), 512);
            juce::MidiBuffer midi;
            midi.addEvent (juce::MidiMessage::noteOn (1, 40, (juce::uint8) 100), 0);
            p.processBlock (buffer, midi);
            expectEquals ((int) p.getActiveOutputMask(), 1, "readout: Main only");
            expectEquals (p.getLastBlockChannels(), 2);
            expect (buffer.getMagnitude (0, 100, 400) > 0.4f, "routed to an unavailable output: falls back to Main");
        }

        beginTest ("folder order is byte-wise by name, audio files only");
        {
            auto dir = juce::File::createTempFile ("loopo2-folder");
            dir.createDirectory();
            for (auto name : { "b.wav", "A.wav", "a10.wav", "a2.wav", ".hidden.wav", "notes.txt" })
                dir.getChildFile (name).replaceWithText ("x");
            juce::StringArray names;
            for (const auto& f : Loopo2Processor::getAudioFilesInFolder (dir))
                names.add (f.getFileName());
            expectEquals (names.joinIntoString (" "), juce::String ("A.wav a10.wav a2.wav b.wav"));
            dir.deleteRecursively();
        }

        beginTest ("async file loading assigns consecutive notes");
        {
            auto dir = juce::File::createTempFile ("loopo2-async");
            dir.createDirectory();
            for (int i = 0; i < 3; ++i)
            {
                const auto loop = makeLoop (0.1f * (float) (i + 1));
                writeLoopAsFlac (*loop, dir.getChildFile ("loop" + juce::String (i) + ".flac"));
            }
            Loopo2Processor p;
            p.loadFolderAsync (70, dir);
            p.waitForLoads();
            expect (p.getSlot (70).sample != nullptr && p.getSlot (71).sample != nullptr && p.getSlot (72).sample != nullptr);
            expectEquals (p.getSlot (71).sample->name, juce::String ("loop1"));
            expect (p.getSlot (73).sample == nullptr);
            dir.deleteRecursively();
        }

        beginTest ("presets save and load");
        {
            auto file = juce::File::createTempFile (Loopo2Processor::kPresetExtension);
            Loopo2Processor a;
            a.setLoop (55, makeLoop (0.2f));
            expect (a.savePreset (file));
            expectEquals (a.getPresetName(), file.getFileNameWithoutExtension());

            Loopo2Processor b;
            expect (b.loadPreset (file));
            expect (b.getSlot (55).sample != nullptr);
            expectEquals (b.getPresetName(), file.getFileNameWithoutExtension());

            auto notPreset = juce::File::createTempFile (".loopo2");
            notPreset.replaceWithText ("nope");
            expect (! b.loadPreset (notPreset));
            expect (b.getSlot (55).sample != nullptr, "failed load leaves state alone");
            file.deleteFile();
            notPreset.deleteFile();
        }
    }
};

static ProcessorTests processorTests;

} // namespace
