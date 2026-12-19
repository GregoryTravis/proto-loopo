#pragma once

#include <juce_audio_basics/juce_audio_basics.h>
#include <vector>

namespace loopo2::render
{

// A MIDI file turned into what a host would provide: note events on a
// timeline, and a tempo map to answer "what beat / tempo is it at time t?".
//
// Times are in seconds relative to beat 0 (the project start). Times before
// beat 0 are negative and use the first tempo, so a render can start at a
// negative beat (count-in / pre-roll).
class MidiTimeline
{
public:
    struct Event
    {
        double beat;
        juce::MidiMessage message;
    };

    bool loadFromFile (const juce::File& midiFile, juce::String& error);
    // For tests/fixtures: tempo map + events directly.
    void setTempoMap (std::vector<std::pair<double, double>> beatAndBpm);   // sorted by beat
    void addEvent (double beat, const juce::MidiMessage& m);

    double secondsAtBeat (double beat) const;
    double beatAtSeconds (double seconds) const;
    double bpmAtBeat (double beat) const;
    double getLastEventBeat() const;
    const std::vector<Event>& getEvents() const noexcept { return events; }
    // Times (seconds) where the tempo changes, after the first segment.
    std::vector<double> getTempoChangeSeconds() const;

private:
    struct TempoSegment
    {
        double startBeat;
        double startSeconds;
        double bpm;
    };

    void rebuildSeconds();
    const TempoSegment& segmentForBeat (double beat) const;
    const TempoSegment& segmentForSeconds (double seconds) const;

    std::vector<TempoSegment> tempo { { 0.0, 0.0, 120.0 } };
    std::vector<Event> events;
};

} // namespace loopo2::render
