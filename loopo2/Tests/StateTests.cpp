#include "Engine/LoopSample.h"
#include "Plugin/PluginState.h"

using namespace loopo2;

namespace
{

juce::AudioBuffer<float> sine (int numSamples, int channels)
{
    juce::AudioBuffer<float> b (channels, numSamples);
    for (int ch = 0; ch < channels; ++ch)
        for (int i = 0; i < numSamples; ++i)
            b.setSample (ch, i, 0.5f * (float) std::sin (0.01 * i * (ch + 1)));
    return b;
}

class StateTests : public juce::UnitTest
{
public:
    StateTests() : juce::UnitTest ("State", "Loopo2") {}

    void runTest() override
    {
        beginTest ("FLAC round trip: what plays is what's stored");
        {
            const auto src = sine (5000, 2);
            auto made = makeLoopFromAudio (src, 44100.0, "s");
            expect (made.sample != nullptr, made.error);
            expect (! made.sample->flacData.isEmpty());

            for (int i = 0; i < 5000; i += 97)
                expectWithinAbsoluteError (made.sample->audio.getSample (1, i), src.getSample (1, i), 1.0e-6f);

            auto again = loadLoopFromFlac (made.sample->flacData, "s", {});
            expect (again.sample != nullptr);
            bool identical = again.sample->getNumSamples() == made.sample->getNumSamples();
            for (int ch = 0; ch < 2 && identical; ++ch)
                for (int i = 0; i < made.sample->getNumSamples() && identical; ++i)
                    identical = juce::exactlyEqual (again.sample->audio.getSample (ch, i), made.sample->audio.getSample (ch, i));
            expect (identical, "decoding stored FLAC gives bit-identical audio");
        }

        beginTest ("loading files: name, path, mono, errors");
        {
            juce::TemporaryFile temp (".wav");
            {
                auto stream = temp.getFile().createOutputStream();
                juce::WavAudioFormat wav;
                std::unique_ptr<juce::AudioFormatWriter> w (wav.createWriterFor (stream.get(), 48000.0, 1, 24, {}, 0));
                expect (w != nullptr);
                stream.release();
                w->writeFromAudioSampleBuffer (sine (3000, 1), 0, 3000);
            }
            auto r = loadLoopFromFile (temp.getFile());
            expect (r.sample != nullptr, r.error);
            expectEquals (r.sample->getNumChannels(), 1);
            expectEquals (r.sample->getNumSamples(), 3000);
            expectEquals (r.sample->name, temp.getFile().getFileNameWithoutExtension());
            expectEquals (r.sample->originalPath, temp.getFile().getFullPathName());
            expectEquals (r.sample->sourceSampleRate, 48000.0);

            auto missing = loadLoopFromFile (juce::File ("/nonexistent/x.wav"));
            expect (missing.sample == nullptr && missing.error.isNotEmpty());

            juce::TemporaryFile junk (".wav");
            junk.getFile().replaceWithText ("not audio");
            expect (loadLoopFromFile (junk.getFile()).sample == nullptr);

            expect (loadLoopFromFlac (juce::MemoryBlock ("xx", 2), "x", {}).sample == nullptr);
        }

        beginTest ("state round trip");
        {
            state::Snapshot snap;
            snap.presetName = "My Bank";
            snap.params = juce::ValueTree ("PARAMS").setProperty ("x", 3, nullptr);
            state::LoopEntry a;
            a.note = 48; a.output = 3; a.speedIndex = 4; a.name = "kick"; a.path = "/a/kick.wav";
            a.flac = juce::MemoryBlock ("flacbytes", 9);
            snap.loops.push_back (a);

            const auto blob = state::serialize (snap);
            const auto parsed = state::deserialize (blob.getData(), blob.getSize());
            expect (parsed.snapshot.has_value(), parsed.error);
            expect (parsed.error.isEmpty());
            expectEquals (parsed.loadedVersion, state::kCurrentVersion);
            const auto& s = *parsed.snapshot;
            expectEquals (s.presetName, juce::String ("My Bank"));
            expect (s.params.isEquivalentTo (snap.params));
            expectEquals ((int) s.loops.size(), 1);
            expectEquals (s.loops[0].note, 48);
            expectEquals (s.loops[0].output, 3);
            expectEquals (s.loops[0].speedIndex, 4);
            expectEquals (s.loops[0].name, juce::String ("kick"));
            expectEquals (s.loops[0].path, juce::String ("/a/kick.wav"));
            expect (s.loops[0].flac == a.flac);
        }

        beginTest ("garbage and truncated state are rejected without crashing");
        {
            expect (! state::deserialize (nullptr, 0).snapshot.has_value());
            expect (! state::deserialize ("hello", 5).snapshot.has_value());

            state::Snapshot snap;
            state::LoopEntry e;
            e.note = 1;
            e.flac = juce::MemoryBlock (1000, true);
            snap.loops.push_back (e);
            const auto blob = state::serialize (snap);
            for (size_t cut : { (size_t) 4, (size_t) 10, blob.getSize() / 2, blob.getSize() - 1 })
                expect (! state::deserialize (blob.getData(), cut).snapshot.has_value(), "truncated data rejected");

            // Any flipped byte is caught by the size/checksum before JUCE's
            // ValueTree reader sees it (that reader can spin or allocate
            // gigabytes on a corrupted count).
            juce::Random rng (42);
            int rejected = 0;
            for (int i = 0; i < 200; ++i)
            {
                juce::MemoryBlock junk (blob);
                const int at = 4 + rng.nextInt ((int) junk.getSize() - 4);
                auto& byte = static_cast<char*> (junk.getData())[at];
                byte = (char) (byte ^ (1 + rng.nextInt (255)));
                if (! state::deserialize (junk.getData(), junk.getSize()).snapshot.has_value())
                    ++rejected;
            }
            expectEquals (rejected, 200, "every corrupted copy rejected");
        }

        beginTest ("damaged loop entries are skipped, the rest load");
        {
            state::Snapshot snap;
            state::LoopEntry good, badNote, noAudio;
            good.note = 60; good.flac = juce::MemoryBlock ("x", 1);
            badNote.note = 300; badNote.flac = juce::MemoryBlock ("x", 1);
            noAudio.note = 61;
            snap.loops = { good, badNote, noAudio };
            const auto blob = state::serialize (snap);
            const auto parsed = state::deserialize (blob.getData(), blob.getSize());
            expectEquals ((int) parsed.snapshot->loops.size(), 1);
            expectEquals (parsed.snapshot->loops[0].note, 60);
        }

        beginTest ("state from a newer version loads with a warning");
        {
            const auto blob = state::serialize ({});
            // Rewrite the version inside the tree.
            juce::String error;
            auto tree = state::unframeTree (blob.getData(), blob.getSize(), error);
            expect (tree.isValid(), error);
            tree.setProperty (state::ids::stateVersion, 99, nullptr);
            tree.setProperty ("someFutureThing", "x", nullptr);
            const auto newer = state::frameTree (tree);

            const auto parsed = state::deserialize (newer.getData(), newer.getSize());
            expect (parsed.snapshot.has_value());
            expect (parsed.error.contains ("newer"));
            expectEquals (parsed.loadedVersion, 99);
        }

        beginTest ("migrations run in order from the stored version");
        {
            juce::StringArray log;
            std::vector<state::Migration> steps {
                [&] (juce::ValueTree& t) { log.add ("1->2"); t.setProperty ("renamed", t.getProperty ("old"), nullptr); },
                [&] (juce::ValueTree&)   { log.add ("2->3"); },
                [&] (juce::ValueTree&)   { log.add ("3->4"); },
            };

            juce::ValueTree v1 (state::ids::root);
            v1.setProperty (state::ids::stateVersion, 1, nullptr);
            v1.setProperty ("old", 7, nullptr);
            expect (state::migrate (v1, steps, 4));
            expectEquals (log.joinIntoString (","), juce::String ("1->2,2->3,3->4"));
            expectEquals ((int) v1.getProperty ("renamed"), 7);
            expectEquals ((int) v1.getProperty (state::ids::stateVersion), 4);

            log.clear();
            juce::ValueTree v3 (state::ids::root);
            v3.setProperty (state::ids::stateVersion, 3, nullptr);
            expect (state::migrate (v3, steps, 4));
            expectEquals (log.joinIntoString (","), juce::String ("3->4"));

            juce::ValueTree v9 (state::ids::root);
            v9.setProperty (state::ids::stateVersion, 9, nullptr);
            expect (! state::migrate (v9, steps, 4), "newer than target is reported");

            expectEquals ((int) state::getMigrations().size(), state::kCurrentVersion - 1,
                          "one migration per version bump");
        }
    }
};

static StateTests stateTests;

} // namespace
