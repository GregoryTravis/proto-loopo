#include "Fixtures.h"

#include <juce_audio_formats/juce_audio_formats.h>
#include <cmath>

namespace loopo2::render
{

namespace
{
    constexpr double kFixtureRate = 44100.0;

    bool writeWav (const juce::File& file, const juce::AudioBuffer<float>& audio, juce::String& error)
    {
        file.deleteFile();
        auto stream = file.createOutputStream();
        if (stream == nullptr)
        {
            error = "Can't write " + file.getFullPathName();
            return false;
        }

        juce::WavAudioFormat wav;
        std::unique_ptr<juce::AudioFormatWriter> writer (
            wav.createWriterFor (stream.get(), kFixtureRate, (unsigned int) audio.getNumChannels(), 24, {}, 0));
        if (writer == nullptr)
        {
            error = "Can't create WAV writer for " + file.getFullPathName();
            return false;
        }
        stream.release();   // the writer owns it now
        return writer->writeFromAudioSampleBuffer (audio, 0, audio.getNumSamples());
    }

    juce::AudioBuffer<float> makeLoopA()
    {
        const int n = (int) (1.7 * kFixtureRate);
        juce::AudioBuffer<float> b (2, n);
        for (int i = 0; i < n; ++i)
        {
            const double t = i / kFixtureRate;
            const double click = i < 900 ? 0.2 * std::exp (-i / 120.0) : 0.0;
            b.setSample (0, i, (float) (0.15 * std::sin (2.0 * juce::MathConstants<double>::pi * 220.0 * t) + click));
            b.setSample (1, i, (float) (0.15 * std::sin (2.0 * juce::MathConstants<double>::pi * 330.0 * t) + click));
        }
        return b;
    }

    juce::AudioBuffer<float> makeLoopB()
    {
        const int n = (int) (0.9 * kFixtureRate);
        juce::AudioBuffer<float> b (1, n);
        const double period = kFixtureRate / 110.0;
        for (int i = 0; i < n; ++i)
        {
            const double phase = std::fmod (i, period) / period;
            b.setSample (0, i, (float) (0.12 * (2.0 * phase - 1.0)));
        }
        return b;
    }

    juce::AudioBuffer<float> makeLoopC()
    {
        const int n = (int) (2.5 * kFixtureRate);
        juce::AudioBuffer<float> b (2, n);
        juce::uint32 lcg = 12345;
        auto next = [&lcg]
        {
            lcg = lcg * 1664525u + 1013904223u;
            return (float) ((lcg >> 8) & 0xffff) / 32768.0f - 1.0f;
        };
        for (int i = 0; i < n; ++i)
        {
            const int beatLength = n / 4;
            const bool tick = (i % beatLength) < 200;
            b.setSample (0, i, 0.06f * next() + (tick ? 0.25f : 0.0f));
            b.setSample (1, i, 0.06f * next() + (tick ? 0.25f : 0.0f));
        }
        return b;
    }

    struct Note { int note; double on; double off; };

    bool writeMidi (const juce::File& file, const std::vector<std::pair<double, double>>& tempos,
                    const std::vector<Note>& notes, juce::String& error)
    {
        constexpr int tpq = 960;
        juce::MidiMessageSequence conductor, track;

        for (const auto& [beat, bpm] : tempos)
        {
            auto m = juce::MidiMessage::tempoMetaEvent ((int) std::lround (60000000.0 / bpm));
            m.setTimeStamp (beat * tpq);
            conductor.addEvent (m);
        }

        for (const auto& n : notes)
        {
            auto on = juce::MidiMessage::noteOn (1, n.note, (juce::uint8) 100);
            on.setTimeStamp (n.on * tpq);
            auto off = juce::MidiMessage::noteOff (1, n.note);
            off.setTimeStamp (n.off * tpq);
            track.addEvent (on);
            track.addEvent (off);
        }
        track.updateMatchedPairs();

        juce::MidiFile mf;
        mf.setTicksPerQuarterNote (tpq);
        mf.addTrack (conductor);
        mf.addTrack (track);

        file.deleteFile();
        juce::FileOutputStream out (file);
        if (! out.openedOk() || ! mf.writeTo (out))
        {
            error = "Can't write " + file.getFullPathName();
            return false;
        }
        return true;
    }
}

namespace
{
    std::vector<Note> tourNotes()
    {
        std::vector<Note> notes;
        for (int i = 0; i < 32; ++i)
            notes.push_back ({ 48 + i, (double) i, (double) i + 3.0 });
        return notes;
    }
}

bool writeFixtures (const juce::File& dir, juce::String& error)
{
    if (! dir.createDirectory())
    {
        error = "Can't create " + dir.getFullPathName();
        return false;
    }

    return writeWav (dir.getChildFile ("loop-a.wav"), makeLoopA(), error)
        && writeWav (dir.getChildFile ("loop-b.wav"), makeLoopB(), error)
        && writeWav (dir.getChildFile ("loop-c.wav"), makeLoopC(), error)
        // Three loops at a steady tempo, overlapping notes.
        && writeMidi (dir.getChildFile ("basic.mid"), { { 0.0, 120.0 } },
                      { { 48, 1.0, 9.0 }, { 50, 3.0, 7.0 }, { 52, 5.5, 8.0 } }, error)
        // Tempo changes while loops are held: they must stay on the beat.
        && writeMidi (dir.getChildFile ("tempo-change.mid"), { { 0.0, 120.0 }, { 4.0, 90.0 }, { 8.0, 150.0 } },
                      { { 48, 0.0, 12.0 }, { 52, 6.0, 11.0 } }, error)
        // No notes; used with --start-beat -4 --hold 48 (count-in, negative time).
        && writeMidi (dir.getChildFile ("count-in.mid"), { { 0.0, 100.0 } },
                      { { 50, 2.0, 4.0 } }, error)
        // Two loops held together; route them to different buses.
        && writeMidi (dir.getChildFile ("routing.mid"), { { 0.0, 120.0 } },
                      { { 48, 0.0, 6.0 }, { 50, 0.0, 6.0 } }, error)
        // Start-offset test: rendered from several start beats, the parts that
        // overlap must be identical. All notes start at beat >= 3, and the
        // tempo only changes after beat 8, so every start lands on whole
        // samples (120 bpm at 16 kHz = 8000 samples per beat).
        && writeMidi (dir.getChildFile ("offsets.mid"), { { 0.0, 120.0 }, { 8.0, 90.0 } },
                      { { 48, 3.0, 11.0 }, { 50, 4.5, 9.5 }, { 52, 9.0, 12.0 } }, error)
        // Bank tour: each of up to 32 loops (C2 upward) in turn, one per
        // beat, 3 beats long (so 3 overlap), through three tempo changes.
        // The same tour at a steady 120 bpm (for comparisons with v1, which
        // only follows the beat at a constant tempo).
        && writeMidi (dir.getChildFile ("tour-steady.mid"), { { 0.0, 120.0 } }, tourNotes(), error)
        && writeMidi (dir.getChildFile ("tour.mid"), { { 0.0, 120.0 }, { 10.0, 96.0 }, { 21.0, 140.0 }, { 30.0, 110.0 } },
                      tourNotes(), error);
}

} // namespace loopo2::render
