#include "render/MidiTimeline.h"

using namespace loopo2::render;

namespace
{

class TimelineTests : public juce::UnitTest
{
public:
    TimelineTests() : juce::UnitTest ("Timeline", "Loopo2") {}

    void runTest() override
    {
        beginTest ("tempo map: beats <-> seconds");
        {
            MidiTimeline t;
            t.setTempoMap ({ { 0.0, 120.0 }, { 4.0, 60.0 } });
            expectWithinAbsoluteError (t.secondsAtBeat (4.0), 2.0, 1e-12);
            expectWithinAbsoluteError (t.secondsAtBeat (6.0), 4.0, 1e-12);
            expectWithinAbsoluteError (t.beatAtSeconds (3.0), 5.0, 1e-12);
            expectWithinAbsoluteError (t.bpmAtBeat (3.9), 120.0, 1e-12);
            expectWithinAbsoluteError (t.bpmAtBeat (4.0), 60.0, 1e-12);
            // Before beat 0 uses the first tempo.
            expectWithinAbsoluteError (t.secondsAtBeat (-2.0), -1.0, 1e-12);
            expectWithinAbsoluteError (t.beatAtSeconds (-1.0), -2.0, 1e-12);
        }

        beginTest ("MIDI file: notes and tempo changes");
        {
            constexpr int tpq = 480;
            juce::MidiMessageSequence seq;
            auto tempo1 = juce::MidiMessage::tempoMetaEvent (500000);   // 120
            tempo1.setTimeStamp (0);
            auto tempo2 = juce::MidiMessage::tempoMetaEvent (1000000);  // 60
            tempo2.setTimeStamp (4 * tpq);
            auto on = juce::MidiMessage::noteOn (1, 60, (juce::uint8) 90);
            on.setTimeStamp (2 * tpq);
            auto off = juce::MidiMessage::noteOff (1, 60);
            off.setTimeStamp (6 * tpq);
            for (auto& m : { tempo1, tempo2, on, off })
                seq.addEvent (m);

            juce::MidiFile mf;
            mf.setTicksPerQuarterNote (tpq);
            mf.addTrack (seq);
            juce::TemporaryFile temp (".mid");
            {
                juce::FileOutputStream out (temp.getFile());
                mf.writeTo (out);
            }

            MidiTimeline t;
            juce::String error;
            expect (t.loadFromFile (temp.getFile(), error), error);
            expectEquals ((int) t.getEvents().size(), 2);
            expectWithinAbsoluteError (t.getEvents()[0].beat, 2.0, 1e-12);
            expect (t.getEvents()[0].message.isNoteOn());
            expectWithinAbsoluteError (t.getLastEventBeat(), 6.0, 1e-12);
            expectWithinAbsoluteError (t.secondsAtBeat (6.0), 4.0, 1e-9);
        }
    }
};

static TimelineTests timelineTests;

} // namespace
