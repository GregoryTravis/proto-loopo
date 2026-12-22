#include "Engine/LoopSample.h"
#include "Plugin/Diagnostics.h"
#include "Plugin/PluginProcessor.h"

using namespace loopo2;

namespace
{

juce::StringArray linesStarting (const juce::File& f, const juce::String& prefix)
{
    juce::StringArray lines, out;
    lines.addLines (f.loadFileAsString());
    for (auto& l : lines)
        if (l.startsWith (prefix))
            out.add (l);
    return out;
}

DiagnosticLog::Block blockAt (std::int64_t ticks, int numSamples = 441, float micros = 50.0f)
{
    DiagnosticLog::Block b;
    b.startTicks = ticks;
    b.numSamples = numSamples;
    b.durationMicros = micros;
    b.thread = 7;
    b.flags = DiagnosticLog::playing | DiagnosticLog::hasPpq;
    b.bpm = 120.0f;
    return b;
}

class DiagnosticsTests : public juce::UnitTest
{
public:
    DiagnosticsTests() : juce::UnitTest ("Diagnostics", "Loopo2") {}

    void runTest() override
    {
        if constexpr (! kDiagnosticsCompiledIn)
        {
            beginTest ("diagnostics switched off: nothing to log, and nothing breaks");
            Loopo2Processor p;
            p.prepareToPlay (44100.0, 256);
            juce::AudioBuffer<float> buffer (p.getTotalNumOutputChannels(), 256);
            juce::MidiBuffer midi;
            p.processBlock (buffer, midi);
            expect (! p.getDiagnostics().setLogging (true), "can't switch logging on");
            expect (! DiagnosticLog::setLoggingForAll (true));
            expect (! DiagnosticLog::isAnyLogging());
            std::unique_ptr<juce::AudioProcessorEditor> ed (p.createEditor());
            ed.reset();
            return;
        }

        const auto dir = juce::File::getSpecialLocation (juce::File::tempDirectory)
                             .getChildFile ("loopo2-diag-tests-" + juce::String (juce::Random::getSystemRandom().nextInt()));
        const auto ticksPerMs = juce::Time::getHighResolutionTicksPerSecond() / 1000;
        const auto base = juce::Time::getHighResolutionTicks();

        beginTest ("turning logging on writes the history first, then keeps appending");
        {
            DiagnosticLog log;
            log.setFolderForTesting (dir);
            log.setSampleRate (44100.0);
            log.setTrackName ("Drums 1");
            for (int i = 0; i < 100; ++i)
                log.recordBlock (blockAt (base + i * 10 * ticksPerMs));
            log.addEvent ("hello");
            expect (! log.isLogging());

            expect (log.setLogging (true));
            expect (log.isLogging());
            const auto file = log.getLogFile();
            expect (file.existsAsFile());
            expect (file.getFileName().startsWith ("loopo2-") && file.getFileName().endsWith (".csv"));
            log.flushForTesting();
            expectEquals (linesStarting (file, "B,").size(), 100, "the history");
            expect (file.loadFileAsString().contains ("# track: Drums 1"));
            expect (linesStarting (file, "E,").joinIntoString ("\n").contains ("hello"));

            for (int i = 100; i < 105; ++i)
                log.recordBlock (blockAt (base + i * 10 * ticksPerMs));
            log.flushForTesting();
            expectEquals (linesStarting (file, "B,").size(), 105, "then what comes after");

            expect (log.setLogging (false));
            expect (! log.isLogging());
            expect (file.loadFileAsString().contains ("# logging stopped"));
        }

        beginTest ("the ring keeps the most recent blocks");
        {
            DiagnosticLog log;
            log.setFolderForTesting (dir);
            for (int i = 0; i < DiagnosticLog::kCapacity + 500; ++i)
                log.recordBlock (blockAt (base + i * ticksPerMs));
            expect (log.setLogging (true));
            log.flushForTesting();
            const auto n = linesStarting (log.getLogFile(), "B,").size();
            expect (n >= DiagnosticLog::kCapacity - 2 && n <= DiagnosticLog::kCapacity, juce::String (n));
            log.setLogging (false);
        }

        beginTest ("flags: SLOW, GAP, THREAD, STALE, JUMP");
        {
            DiagnosticLog log;
            log.setFolderForTesting (dir);
            log.setSampleRate (44100.0);
            log.recordBlock (blockAt (base));                                   // 10 ms block
            log.recordBlock (blockAt (base + 10 * ticksPerMs, 441, 20000.0f));  // 20 ms inside a 10 ms block
            log.recordBlock (blockAt (base + 200 * ticksPerMs));                // 190 ms later
            auto other = blockAt (base + 210 * ticksPerMs);
            other.thread = 9;
            other.flags |= DiagnosticLog::stale | DiagnosticLog::jump;
            log.recordBlock (other);
            expect (log.setLogging (true));
            log.flushForTesting();
            const auto b = linesStarting (log.getLogFile(), "B,");
            expectEquals (b.size(), 4);
            expect (b[1].endsWith ("SLOW"), b[1]);
            expect (b[2].endsWith ("GAP"), b[2]);
            expect (b[3].contains ("THREAD") && b[3].contains ("STALE") && b[3].contains ("JUMP"), b[3]);
            expect (b[3].contains (",T2,"), "threads numbered in order seen");
            log.setLogging (false);
        }

        beginTest ("old logs are deleted when logging starts");
        {
            dir.createDirectory();
            auto old = dir.getChildFile ("loopo2-old.csv");
            old.replaceWithText ("x");
            old.setLastModificationTime (juce::Time::getCurrentTime() - juce::RelativeTime::days (3));
            auto recent = dir.getChildFile ("loopo2-recent.csv");
            recent.replaceWithText ("y");
            DiagnosticLog log;
            log.setFolderForTesting (dir);
            expect (log.setLogging (true));
            expect (! old.exists(), "older than 2 days: deleted");
            expect (recent.exists(), "recent: kept");
            log.setLogging (false);
        }

        beginTest ("the processor records every block and logs its events");
        {
            Loopo2Processor p;
            p.getDiagnostics().setFolderForTesting (dir);
            p.prepareToPlay (44100.0, 256);
            p.setLoop (48, makeLoopFromAudio ([]
            {
                juce::AudioBuffer<float> a (2, 1000);
                for (int ch = 0; ch < 2; ++ch)
                    juce::FloatVectorOperations::fill (a.getWritePointer (ch), 0.5f, 1000);
                return a;
            }(), 44100.0, "dc").sample);
            juce::AudioBuffer<float> buffer (p.getTotalNumOutputChannels(), 256);
            juce::MidiBuffer midi;
            midi.addEvent (juce::MidiMessage::noteOn (1, 48, (juce::uint8) 100), 0);
            for (int i = 0; i < 20; ++i)
            {
                p.processBlock (buffer, midi);
                midi.clear();
            }
            expect (p.getDiagnostics().setLogging (true));
            p.getDiagnostics().flushForTesting();
            const auto file = p.getDiagnostics().getLogFile();
            const auto blocks = linesStarting (file, "B,");
            expectEquals (blocks.size(), 20);
            expect (blocks[0].contains (",1,1,"), "first block: 1 MIDI event, 1 note sounding: " + blocks[0]);
            const auto events = linesStarting (file, "E,").joinIntoString ("\n");
            expect (events.contains ("prepareToPlay: 44100 Hz, max block 256"), events);
            expect (events.contains ("loops changed: 1 loops"), events);
            // The last block's peak: the loop at 0.5, past its 1 ms attack.
            expect (blocks[19].contains (",0.500,"), blocks[19]);
            p.getDiagnostics().setLogging (false);
        }

        beginTest ("small position errors are visible: pos_err_smp and DRIFT");
        {
            // A host whose position is one sample off every block: audible as
            // distortion, and far below the JUMP threshold.
            Loopo2Processor p;
            p.getDiagnostics().setFolderForTesting (dir);
            p.prepareToPlay (44100.0, 256);
            struct Head : juce::AudioPlayHead
            {
                juce::Optional<PositionInfo> getPosition() const override
                {
                    PositionInfo i;
                    i.setIsPlaying (true);
                    i.setBpm (120.0);
                    i.setPpqPosition (ppq);
                    i.setTimeInSamples ((juce::int64) samples);
                    i.setHostTimeNs (hostNs);
                    return i;
                }
                double ppq = 0.0, samples = 0.0;
                juce::uint64 hostNs = 1000000;
            } head;
            p.setPlayHead (&head);
            juce::AudioBuffer<float> buffer (p.getTotalNumOutputChannels(), 256);
            juce::MidiBuffer midi;
            const double beatsPerSample = 120.0 / 60.0 / 44100.0;
            for (int i = 0; i < 6; ++i)
            {
                const double error = i == 3 ? 3.0 : 0.0;            // block 3: three samples late
                head.samples = i * 256.0;
                head.ppq = (head.samples + error) * beatsPerSample;
                head.hostNs = (juce::uint64) (1000000 + (i + (i == 5 ? 4 : 0)) * 256.0 / 44100.0 * 1.0e9);   // block 5: host time skips
                if (i == 4) { p.reset(); p.processBlockBypassed (buffer, midi); }
                midi.clear();
                if (i == 2) midi.addEvent (juce::MidiMessage::noteOff (1, 48), 0);
                p.processBlock (buffer, midi);
            }
            p.setPlayHead (nullptr);
            expect (p.getDiagnostics().setLogging (true));
            p.getDiagnostics().flushForTesting();
            const auto file = p.getDiagnostics().getLogFile();
            const auto b = linesStarting (file, "B,");
            expectEquals (b.size(), 6);
            const auto header = linesStarting (file, "kind,");
            expectEquals (header.size(), 1);
            const auto columns = juce::StringArray::fromTokens (header[0], ",", "");
            auto field = [&] (int line, const char* name)
            {
                return juce::StringArray::fromTokens (b[line], ",", "")[columns.indexOf (name)];
            };
            expectEquals (field (1, "pos_err_smp"), juce::String ("0.000"));
            expect (! field (1, "flags").contains ("DRIFT"), b[1]);
            expectEquals (field (3, "pos_err_smp"), juce::String ("3.000"));
            expect (field (3, "flags").contains ("DRIFT") && ! field (3, "flags").contains ("JUMP"), b[3]);
            expectEquals (field (4, "pos_err_smp"), juce::String ("-3.000"), "and back");
            expect (field (4, "flags").contains ("RESET") && field (4, "flags").contains ("BYPASS"), b[4]);
            expect (field (5, "flags").contains ("HOSTSKIP"), b[5]);
            expect (! field (4, "flags").contains ("HOSTSKIP"), b[4]);
            expectEquals (field (2, "note_off"), juce::String ("1"));
            expectEquals (field (0, "src"), juce::String ("H"), "starts by snapping to the host");
            expectEquals (field (1, "src"), juce::String ("C"), "then counts samples");
            // Within the tolerance: Loopo2 carries on counting and the log
            // shows how far the host was.
            expectEquals (field (3, "src"), juce::String ("C"));
            expectWithinAbsoluteError (field (3, "engine_beat").getDoubleValue(), 768.0 * beatsPerSample, 1e-8);
            expectEquals (field (3, "host_off_smp"), juce::String ("3.000"));
            // ppq is written precisely enough to see one sample (0.0000454 beat).
            expectWithinAbsoluteError (field (3, "ppq").getDoubleValue(), 771.0 * beatsPerSample, 1e-8);
            p.getDiagnostics().setLogging (false);
        }

        beginTest ("one switch logs every instance");
        {
            Loopo2Processor a, b;
            a.getDiagnostics().setFolderForTesting (dir);
            b.getDiagnostics().setFolderForTesting (dir);
            expect (! DiagnosticLog::isAnyLogging());
            expect (DiagnosticLog::setLoggingForAll (true));
            expect (a.getDiagnostics().isLogging() && b.getDiagnostics().isLogging());
            expect (a.getDiagnostics().getLogFile() != b.getDiagnostics().getLogFile());
            expect (DiagnosticLog::isAnyLogging());
            expect (DiagnosticLog::setLoggingForAll (false));
            expect (! a.getDiagnostics().isLogging() && ! b.getDiagnostics().isLogging());
        }

        dir.deleteRecursively();
    }
};

static DiagnosticsTests diagnosticsTests;

} // namespace
