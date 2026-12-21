#include "Engine/LoopSample.h"
#include "Engine/LoopTable.h"
#include "Plugin/PluginState.h"

#include <set>

using namespace loopo2;

namespace
{

juce::AudioBuffer<float> sine (int numSamples, int channels, float amplitude = 0.5f)
{
    juce::AudioBuffer<float> b (channels, numSamples);
    for (int ch = 0; ch < channels; ++ch)
        for (int i = 0; i < numSamples; ++i)
            b.setSample (ch, i, amplitude * (float) std::sin (0.01 * i * (ch + 1)));
    return b;
}

juce::MemoryBlock fakeFlac (const char* body = "data")
{
    juce::MemoryBlock b ("fLaC", 4);
    b.append (body, std::strlen (body));
    return b;
}

void writeWav (const juce::File& file, const juce::AudioBuffer<float>& audio, int bits = 24)
{
    file.deleteFile();
    auto stream = file.createOutputStream();
    juce::WavAudioFormat wav;
    std::unique_ptr<juce::AudioFormatWriter> w (wav.createWriterFor (stream.get(), 48000.0,
                                                                     (unsigned int) audio.getNumChannels(), bits, {}, 0));
    stream.release();
    w->writeFromAudioSampleBuffer (audio, 0, audio.getNumSamples());
}

// Edits the header of a valid state and re-frames it with a correct checksum,
// so the edit gets past the checksum and tests the validation behind it.
juce::MemoryBlock withHeader (const juce::MemoryBlock& state, std::function<juce::String (juce::String)> edit)
{
    juce::String header, error;
    juce::MemoryBlock blobs;
    state::unframe (state.getData(), state.getSize(), header, blobs, error);
    return state::frame (edit (header), blobs);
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

        beginTest ("files are normalized to 0 dBFS when first loaded, not when restored");
        {
            juce::TemporaryFile quiet (".wav");
            writeWav (quiet.getFile(), sine (4800, 2, 0.25f));
            auto r = loadLoopFromFile (quiet.getFile());
            expect (r.sample != nullptr, r.error);
            float peak = 0.0f;
            for (int ch = 0; ch < 2; ++ch)
                peak = juce::jmax (peak, r.sample->audio.getMagnitude (ch, 0, r.sample->getNumSamples()));
            expectWithinAbsoluteError (peak, 1.0f, 1.0e-5f);

            // Restoring from stored FLAC does not touch the level.
            auto made = makeLoopFromAudio (sine (4800, 2, 0.25f), 48000.0, "q");
            auto restored = loadLoopFromFlac (made.sample->flacData, "q", {});
            expectWithinAbsoluteError (restored.sample->audio.getMagnitude (0, 0, 4800), 0.25f, 1.0e-3f);

            // Both channels get the same gain (stereo image kept).
            juce::AudioBuffer<float> lopsided (2, 100);
            lopsided.clear();
            lopsided.setSample (0, 10, 0.5f);
            lopsided.setSample (1, 10, 0.1f);
            normalizePeak (lopsided);
            expectWithinAbsoluteError (lopsided.getSample (0, 10), 1.0f, 1e-6f);
            expectWithinAbsoluteError (lopsided.getSample (1, 10), 0.2f, 1e-6f);

            // Silence isn't boosted into noise.
            juce::AudioBuffer<float> silent (1, 100);
            silent.clear();
            silent.setSample (0, 5, 1.0e-8f);
            expectEquals (normalizePeak (silent), 1.0f);

            // A float file with overs is brought down, not clipped.
            juce::TemporaryFile hot (".wav");
            writeWav (hot.getFile(), sine (4800, 1, 2.0f), 32);
            auto h = loadLoopFromFile (hot.getFile());
            expect (h.sample != nullptr, h.error);
            expectWithinAbsoluteError (h.sample->audio.getMagnitude (0, 0, 4800), 1.0f, 1.0e-5f);
            expectWithinAbsoluteError (h.sample->audio.getSample (0, 100), (float) std::sin (1.0), 1.0e-4f);
        }

        beginTest ("loading files: name, path, mono, errors");
        {
            juce::TemporaryFile temp (".wav");
            writeWav (temp.getFile(), sine (3000, 1));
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
            expect (loadLoopFromFlac (fakeFlac ("garbage after the magic"), "x", {}).sample == nullptr,
                    "FLAC magic followed by junk fails cleanly");
        }

        beginTest ("state round trip");
        {
            state::Snapshot snap;
            snap.presetName = "My Bank";
            snap.params = juce::ValueTree ("PARAMS").setProperty ("x", 3, nullptr);
            state::LoopEntry a;
            a.note = 48; a.output = 3; a.speedIndex = 4; a.name = "kick"; a.path = "/a/kick.wav";
            a.flac = fakeFlac ("one");
            state::LoopEntry b;
            b.note = 50; b.name = "snare & \"hat\" <x>"; b.flac = fakeFlac ("two-two");
            snap.loops = { a, b };

            const auto blob = state::serialize (snap);
            const auto parsed = state::deserialize (blob.getData(), blob.getSize());
            expect (parsed.snapshot.has_value(), parsed.error);
            expect (parsed.warnings.isEmpty(), parsed.warnings.joinIntoString ("; "));
            expectEquals (parsed.loadedVersion, state::kCurrentVersion);
            const auto& s = *parsed.snapshot;
            expectEquals (s.presetName, juce::String ("My Bank"));
            expectEquals (s.params.getProperty ("x").toString(), juce::String ("3"));
            expectEquals ((int) s.loops.size(), 2);
            expectEquals (s.loops[0].note, 48);
            expectEquals (s.loops[0].output, 3);
            expectEquals (s.loops[0].speedIndex, 4);
            expectEquals (s.loops[0].name, juce::String ("kick"));
            expectEquals (s.loops[0].path, juce::String ("/a/kick.wav"));
            expect (s.loops[0].flac == a.flac);
            expectEquals (s.loops[1].name, b.name, "XML special characters survive");
            expect (s.loops[1].flac == b.flac);
        }

        beginTest ("strict integer parsing");
        {
            expect (state::parseInteger ("48", 0, 127) == juce::int64 (48));
            expect (state::parseInteger (" 7 ", 0, 127) == juce::int64 (7));
            expect (state::parseInteger ("-1", -5, 5) == juce::int64 (-1));
            for (auto bad : { "", "abc", "12abc", "1.5", "128", "-1", "99999999999999999999", "0x10", "--3" })
                expect (! state::parseInteger (bad, 0, 127).has_value(), juce::String ("rejects '") + bad + "'");
        }

        beginTest ("damaged framing is rejected without crashing");
        {
            expect (! state::deserialize (nullptr, 0).snapshot.has_value());
            expect (! state::deserialize ("hello", 5).snapshot.has_value());

            state::Snapshot snap;
            state::LoopEntry e;
            e.note = 1;
            e.flac = fakeFlac();
            e.flac.append (juce::MemoryBlock (1000, true).getData(), 1000);
            snap.loops.push_back (e);
            const auto blob = state::serialize (snap);
            for (size_t cut : { (size_t) 4, (size_t) 10, (size_t) 16, blob.getSize() / 2, blob.getSize() - 1 })
                expect (! state::deserialize (blob.getData(), cut).snapshot.has_value(), "truncated data rejected");

            juce::Random rng (42);
            int rejected = 0;
            for (int i = 0; i < 300; ++i)
            {
                juce::MemoryBlock junk (blob);
                const int at = 4 + rng.nextInt ((int) junk.getSize() - 4);
                auto& byte = static_cast<char*> (junk.getData())[at];
                byte = (char) (byte ^ (1 + rng.nextInt (255)));
                if (! state::deserialize (junk.getData(), junk.getSize()).snapshot.has_value())
                    ++rejected;
            }
            expectEquals (rejected, 300, "every corrupted copy rejected");
        }

        beginTest ("validation behind the checksum: bad fields are skipped or clamped, with warnings");
        {
            state::Snapshot snap;
            snap.presetName = "ok";
            for (int n : { 60, 61 })
            {
                state::LoopEntry e;
                e.note = n;
                e.name = "loop" + juce::String (n);
                e.flac = fakeFlac();
                snap.loops.push_back (e);
            }
            const auto good = state::serialize (snap);

            struct Case { const char* description; std::function<juce::String (juce::String)> edit; int expectLoops; };
            const std::vector<Case> cases {
                { "note out of range",     [] (juce::String h) { return h.replace ("note=\"60\"", "note=\"200\""); }, 1 },
                { "note not a number",     [] (juce::String h) { return h.replace ("note=\"60\"", "note=\"C3\""); }, 1 },
                { "note missing",          [] (juce::String h) { return h.replace ("note=\"60\"", "x=\"1\""); }, 1 },
                { "duplicate note",        [] (juce::String h) { return h.replace ("note=\"61\"", "note=\"60\""); }, 1 },
                { "bad output -> main",    [] (juce::String h) { return h.replaceFirstOccurrenceOf ("output=\"0\"", "output=\"99\""); }, 2 },
                { "bad speed -> 1x",       [] (juce::String h) { return h.replaceFirstOccurrenceOf ("speed=\"2\"", "speed=\"-4\""); }, 2 },
                { "audio past the end",    [] (juce::String h) { return h.replaceFirstOccurrenceOf ("flacSize=\"8\"", "flacSize=\"80000\""); }, 1 },
                { "audio offset negative", [] (juce::String h) { return h.replaceFirstOccurrenceOf ("flacOffset=\"0\"", "flacOffset=\"-8\""); }, 1 },
                { "audio size zero",       [] (juce::String h) { return h.replaceFirstOccurrenceOf ("flacSize=\"8\"", "flacSize=\"0\""); }, 1 },
                { "audio not FLAC",        [] (juce::String h) { return h.replaceFirstOccurrenceOf ("flacOffset=\"0\"", "flacOffset=\"1\"").replaceFirstOccurrenceOf ("flacSize=\"8\"", "flacSize=\"7\""); }, 1 },
                { "control chars in name", [] (juce::String h) { return h.replace ("name=\"loop60\"", "name=\"lo&#7;op60\""); }, 2 },
                { "huge name",             [] (juce::String h) { return h.replace ("name=\"loop60\"", "name=\"" + juce::String::repeatedString ("n", 5000) + "\""); }, 2 },
            };

            for (const auto& c : cases)
            {
                const auto edited = withHeader (good, c.edit);
                const auto parsed = state::deserialize (edited.getData(), edited.getSize());
                expect (parsed.snapshot.has_value(), juce::String (c.description) + ": " + parsed.error);
                if (! parsed.snapshot.has_value())
                    continue;
                expectEquals ((int) parsed.snapshot->loops.size(), c.expectLoops, c.description);
                expect (! parsed.warnings.isEmpty(), juce::String (c.description) + " should warn");
                for (const auto& e : parsed.snapshot->loops)
                {
                    expect (juce::isPositiveAndBelow (e.note, 128) && juce::isPositiveAndBelow (e.output, kNumOutputBuses)
                                && juce::isPositiveAndBelow (e.speedIndex, 5),
                            juce::String (c.description) + ": loaded values in range");
                    expect (e.name.length() <= state::kMaxNameLength);
                    expect (! e.name.containsChar (7));
                }
            }

            for (auto badHeader : { "", "not xml at all", "<OTHER/>", "<LOOPO2_STATE/>",
                                    "<LOOPO2_STATE stateVersion=\"zero\"/>", "<LOOPO2_STATE stateVersion=\"1\"><LOOPS><LOOP" })
            {
                const auto framed = state::frame (badHeader, {});
                expect (! state::deserialize (framed.getData(), framed.getSize()).snapshot.has_value(),
                        juce::String ("rejected header: ") + badHeader);
            }
        }

        beginTest ("random edits to a valid header never crash or load out-of-range values");
        {
            state::Snapshot snap;
            for (int n = 40; n < 48; ++n)
            {
                state::LoopEntry e;
                e.note = n; e.output = n % kNumOutputBuses; e.speedIndex = n % 5; e.name = "n" + juce::String (n);
                e.flac = fakeFlac ("abcdef");
                snap.loops.push_back (e);
            }
            const auto good = state::serialize (snap);
            juce::String header, error;
            juce::MemoryBlock blobs;
            state::unframe (good.getData(), good.getSize(), header, blobs, error);

            juce::Random rng (7);
            const juce::String alphabet ("0123456789-\"<>=/ abcLOPfx");
            for (int i = 0; i < 2000; ++i)
            {
                auto h = header;
                const int edits = 1 + rng.nextInt (4);
                for (int j = 0; j < edits; ++j)
                {
                    const int at = rng.nextInt (h.length());
                    const auto ch = alphabet[rng.nextInt (alphabet.length())];
                    h = h.substring (0, at) + juce::String::charToString (ch) + h.substring (at + (rng.nextBool() ? 1 : 0));
                }
                const auto framed = state::frame (h, blobs);
                const auto parsed = state::deserialize (framed.getData(), framed.getSize());
                if (! parsed.snapshot.has_value())
                    continue;
                std::set<int> notes;
                for (const auto& e : parsed.snapshot->loops)
                {
                    if (! (juce::isPositiveAndBelow (e.note, 128) && juce::isPositiveAndBelow (e.output, kNumOutputBuses)
                           && juce::isPositiveAndBelow (e.speedIndex, 5) && notes.insert (e.note).second
                           && e.flac.getSize() >= 4 && std::memcmp (e.flac.getData(), "fLaC", 4) == 0))
                    {
                        expect (false, "invalid entry loaded from: " + h);
                        break;
                    }
                }
            }
            expect (true, "2000 random header edits survived");
        }

        beginTest ("state from a newer version loads with a warning");
        {
            const auto blob = state::serialize ({});
            const auto newer = withHeader (blob, [] (juce::String h)
            {
                return h.replace ("stateVersion=\"1\"", "stateVersion=\"99\" someFutureThing=\"x\"");
            });
            const auto parsed = state::deserialize (newer.getData(), newer.getSize());
            expect (parsed.snapshot.has_value(), parsed.error);
            expect (parsed.warnings.joinIntoString (" ").contains ("newer"));
            expectEquals (parsed.loadedVersion, 99);
        }

        beginTest ("migrations run in order from the stored version");
        {
            juce::StringArray log;
            std::vector<state::Migration> steps {
                [&] (juce::XmlElement& x) { log.add ("1->2"); x.setAttribute ("renamed", x.getStringAttribute ("old")); },
                [&] (juce::XmlElement&)   { log.add ("2->3"); },
                [&] (juce::XmlElement&)   { log.add ("3->4"); },
            };

            juce::XmlElement v1 (state::ids::root);
            v1.setAttribute (state::ids::stateVersion, 1);
            v1.setAttribute ("old", 7);
            expect (state::migrate (v1, steps, 4));
            expectEquals (log.joinIntoString (","), juce::String ("1->2,2->3,3->4"));
            expectEquals (v1.getIntAttribute ("renamed"), 7);
            expectEquals (v1.getIntAttribute (state::ids::stateVersion), 4);

            log.clear();
            juce::XmlElement v3 (state::ids::root);
            v3.setAttribute (state::ids::stateVersion, 3);
            expect (state::migrate (v3, steps, 4));
            expectEquals (log.joinIntoString (","), juce::String ("3->4"));

            juce::XmlElement v9 (state::ids::root);
            v9.setAttribute (state::ids::stateVersion, 9);
            expect (! state::migrate (v9, steps, 4), "newer than target is reported");

            expectEquals ((int) state::getMigrations().size(), state::kCurrentVersion - 1,
                          "one migration per version bump");
        }
    }
};

static StateTests stateTests;

} // namespace
