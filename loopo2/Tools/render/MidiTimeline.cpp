#include "MidiTimeline.h"

#include <algorithm>

namespace loopo2::render
{

bool MidiTimeline::loadFromFile (const juce::File& midiFile, juce::String& error)
{
    juce::FileInputStream in (midiFile);
    if (! in.openedOk())
    {
        error = "Can't open " + midiFile.getFullPathName();
        return false;
    }

    juce::MidiFile mf;
    if (! mf.readFrom (in, true))
    {
        error = "Not a MIDI file: " + midiFile.getFullPathName();
        return false;
    }

    const int tpq = mf.getTimeFormat();
    if (tpq <= 0)
    {
        error = "SMPTE-timed MIDI files aren't supported (need ticks per quarter note)";
        return false;
    }

    std::vector<std::pair<double, double>> tempoChanges;
    events.clear();

    for (int t = 0; t < mf.getNumTracks(); ++t)
    {
        const auto* track = mf.getTrack (t);
        for (const auto* holder : *track)
        {
            const auto& m = holder->message;
            const double beat = m.getTimeStamp() / (double) tpq;

            if (m.isTempoMetaEvent())
            {
                const double secondsPerQuarter = m.getTempoSecondsPerQuarterNote();
                if (secondsPerQuarter > 0.0)
                    tempoChanges.emplace_back (beat, 60.0 / secondsPerQuarter);
            }
            else if (! m.isMetaEvent() && ! m.isSysEx())
            {
                events.push_back ({ beat, m });
            }
        }
    }

    std::stable_sort (tempoChanges.begin(), tempoChanges.end(),
                      [] (const auto& a, const auto& b) { return a.first < b.first; });
    setTempoMap (tempoChanges);

    std::stable_sort (events.begin(), events.end(),
                      [] (const Event& a, const Event& b) { return a.beat < b.beat; });
    return true;
}

void MidiTimeline::setTempoMap (std::vector<std::pair<double, double>> beatAndBpm)
{
    tempo.clear();
    for (const auto& [beat, bpm] : beatAndBpm)
    {
        if (bpm <= 0.0)
            continue;
        if (! tempo.empty() && beat <= tempo.back().startBeat)
            tempo.back().bpm = bpm;   // same position: last one wins
        else
            tempo.push_back ({ juce::jmax (0.0, beat), 0.0, bpm });
    }

    if (tempo.empty())
        tempo.push_back ({ 0.0, 0.0, 120.0 });
    // The first tempo applies from (and before) beat 0.
    tempo.front().startBeat = 0.0;
    rebuildSeconds();
}

void MidiTimeline::addEvent (double beat, const juce::MidiMessage& m)
{
    events.push_back ({ beat, m });
    std::stable_sort (events.begin(), events.end(),
                      [] (const Event& a, const Event& b) { return a.beat < b.beat; });
}

void MidiTimeline::rebuildSeconds()
{
    tempo.front().startSeconds = 0.0;
    for (size_t i = 1; i < tempo.size(); ++i)
    {
        const auto& prev = tempo[i - 1];
        tempo[i].startSeconds = prev.startSeconds + (tempo[i].startBeat - prev.startBeat) * 60.0 / prev.bpm;
    }
}

const MidiTimeline::TempoSegment& MidiTimeline::segmentForBeat (double beat) const
{
    size_t i = 0;
    while (i + 1 < tempo.size() && tempo[i + 1].startBeat <= beat)
        ++i;
    return tempo[i];
}

const MidiTimeline::TempoSegment& MidiTimeline::segmentForSeconds (double seconds) const
{
    size_t i = 0;
    while (i + 1 < tempo.size() && tempo[i + 1].startSeconds <= seconds)
        ++i;
    return tempo[i];
}

double MidiTimeline::secondsAtBeat (double beat) const
{
    const auto& s = segmentForBeat (beat);
    return s.startSeconds + (beat - s.startBeat) * 60.0 / s.bpm;
}

double MidiTimeline::beatAtSeconds (double seconds) const
{
    const auto& s = segmentForSeconds (seconds);
    return s.startBeat + (seconds - s.startSeconds) * s.bpm / 60.0;
}

double MidiTimeline::bpmAtBeat (double beat) const
{
    return segmentForBeat (beat).bpm;
}

double MidiTimeline::getLastEventBeat() const
{
    return events.empty() ? 0.0 : events.back().beat;
}

std::vector<double> MidiTimeline::getTempoChangeSeconds() const
{
    std::vector<double> out;
    for (size_t i = 1; i < tempo.size(); ++i)
        out.push_back (tempo[i].startSeconds);
    return out;
}

} // namespace loopo2::render
