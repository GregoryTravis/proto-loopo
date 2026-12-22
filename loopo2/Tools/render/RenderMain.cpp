// loopo2-render: run MIDI through Loopo2 offline and write the audio to a WAV.
//
// Drives the processor the way a host would: block by block, with a fake
// playhead (tempo, beat position, playing/stopped) derived from the MIDI
// file's tempo map. That makes tempo changes, count-ins and negative times
// scriptable, which a GUI host can't do reproducibly.

#include "Plugin/PluginProcessor.h"
#include "UI/PluginEditor.h"
#include "render/Fixtures.h"
#include "render/HostedState.h"
#include "render/AuRegistration.h"
#include "render/AllocCounter.h"
#include "render/MidiTimeline.h"

#include <juce_audio_processors/juce_audio_processors.h>
#include <algorithm>
#include <iostream>

using namespace loopo2;

namespace
{

const char* const kUsage = R"(usage:
  loopo2-render [options] --out out.wav
  loopo2-render make-fixtures <dir>

What to play:
  --midi FILE            MIDI file (notes + tempo map). Without it: no notes, 120 bpm.
  --hold NOTE            note-on at the very start of the render (repeatable)
  --hold-all             note-on for every note that has a loop (worst case)
  --start-beat B         beat where the render starts (default -4: one 4/4 bar
                         before bar 1, so host time starts negative like a
                         Logic count-in). Notes before it are not played.
  --seconds S            render length (default: last MIDI event + tail)
  --tail S               extra time after the last event (default 1)
  --stopped              transport stopped (plugin free-runs) instead of playing
  --bpm X                tempo when there is no MIDI file

Plugin state:
  --state FILE           start from a saved state / .loopo2 preset
  --loop NOTE=FILE       put an audio file on a note (repeatable). NOTE: 48 or C2
                         (Logic naming, middle C = C3)
  --loop-dir DIR[@NOTE]  load a folder as a bank, sorted by name, from NOTE (default C2/48)
  --route NOTE=OUT       a note's output: Main, 3-4 ... 29-30, or 1..15 (1 = Main)
  --speed NOTE=X         per-loop speed: 1/4x 1/2x 1x 2x 4x
  --global-speed X       global speed: 1/4x 1/2x 1x 2x 4x
  --save-state FILE      write the resulting state (a .loopo2 preset)

Rendering:
  --ppq-grid N           report ppq rounded up to 1/N beat, like Logic (N = 15360)
  --out FILE             output WAV
  --buses N              stereo buses to write: 1 = main only, 15 = all (default 1)
  --sr RATE              sample rate (default 44100)
  --block N              block size (default 512)
  --bits N               16, 24 or 32 (float) (default 32)
  --plugin au|vst3|PATH  render through a real plugin binary instead of the
                         built-in processor. "au" / "vst3" = this build's
                         .component / .vst3 (Loopo2 or Loopo2Dev). An AU bundle is
                         registered in this process only ("fake install"),
                         so it needn't be installed.
  --verbose              print what the processor reports (buses, state size)
  --require-audio        fail (exit 3) if every output bus is silent
  --host-buses N         with --plugin: enable only the first N output buses
                         of the hosted plugin (default: all)
  --require-no-alloc     with --bench: fail (exit 4) if processBlock touched
                         the heap
  --bench                time every processBlock call and count heap
                         allocations/frees inside it; prints a summary
                         (--out is optional with this)

Comparing with Loopo v1 (SamplerPlugin):
  --v1-bank DIR          give a hosted v1 plugin (--plugin PATH) its state:
                         a bank folder, as v1 saves it. Ignores --loop etc.
  --no-normalize         load loops as they are (v1 didn't normalize)
  --interp linear|cubic  the plugin's Advanced > Linear interpolation
                         setting (saved in the state; default cubic). v1
                         was linear.
  --midi-at-block-start  deliver each MIDI event at the start of its block
  --midi-one-block-early ... and one block early. v1 applies MIDI after
                         rendering a block, so an event takes effect at the
                         next block; this makes v1 start notes where v2
                         (with --midi-at-block-start) does
  --snapshot-ui FILE     draw the plugin window (with this state) to a PNG;
                         --out is then optional
  --ui-size WxH          window size for --snapshot-ui (default 720x620)
  --ui-advanced          ... with the Advanced panel open
  --preset-name NAME     preset name stored in the state
  --save-aupreset FILE   write the hosted AU's state as an .aupreset (needs --plugin au);
                         --out is optional with this
  --aupreset FILE        start the hosted AU from an .aupreset (needs --plugin au)
  --ui-select NOTE       ... with NOTE selected (repeat to add more, like cmd-click)
  --ui-hold NOTE         ... with NOTE playing (repeatable)
)";

int fail (const juce::String& message)
{
    std::cerr << "loopo2-render: " << message << std::endl;
    return 1;
}

// "48", "C2", "c#3", "Eb-1" -> MIDI note (middle C = C3 = 60). -1 if invalid.
int parseNote (const juce::String& text)
{
    const auto s = text.trim();
    if (s.containsOnly ("0123456789"))
    {
        const int n = s.getIntValue();
        return juce::isPositiveAndBelow (n, 128) ? n : -1;
    }

    static const int semis[] = { 9, 11, 0, 2, 4, 5, 7 };   // A B C D E F G
    const auto letter = juce::CharacterFunctions::toUpperCase (s[0]);
    if (letter < 'A' || letter > 'G')
        return -1;
    int semitone = semis[letter - 'A'];
    int i = 1;
    if (s[i] == '#') { ++semitone; ++i; }
    else if (s[i] == 'b') { --semitone; ++i; }
    const auto octaveText = s.substring (i);
    if (octaveText.isEmpty() || ! octaveText.trimCharactersAtStart ("-").containsOnly ("0123456789"))
        return -1;
    const int note = (octaveText.getIntValue() + 2) * 12 + semitone;
    return juce::isPositiveAndBelow (note, 128) ? note : -1;
}

int parseSpeed (const juce::String& text)
{
    const auto s = text.trim().toLowerCase().trimCharactersAtEnd ("x");
    for (int i = 0; i < kNumSpeeds; ++i)
    {
        const auto name = juce::String (kSpeedNames[i]).toLowerCase().trimCharactersAtEnd ("x");
        if (s == name || (s.containsOnly ("0123456789.") && std::abs (s.getDoubleValue() - kSpeedValues[(size_t) i]) < 1e-9))
            return i;
    }
    return -1;
}

bool splitAssignment (const juce::String& arg, juce::String& left, juce::String& right)
{
    const int eq = arg.indexOfChar ('=');
    if (eq <= 0)
        return false;
    left = arg.substring (0, eq);
    right = arg.substring (eq + 1);
    return right.isNotEmpty();
}

struct FakePlayHead : public juce::AudioPlayHead
{
    PositionInfo info;
    juce::Optional<PositionInfo> getPosition() const override { return info; }
};

std::unique_ptr<juce::AudioPluginInstance> hostPlugin (const juce::String& path, double sr, int block, juce::String& error)
{
    if (path.endsWithIgnoreCase (".component"))
    {
        bool alsoInstalled = false;
        if (! render::registerAudioUnitInProcess (juce::File (path), error, alsoInstalled))
            return nullptr;
        if (alsoInstalled)
            std::cerr << "loopo2-render: warning: an AU with the same codes is installed; "
                         "the installed copy may be used instead of " << path << std::endl;
    }

    juce::AudioPluginFormatManager formats;
    formats.addDefaultFormats();

    juce::OwnedArray<juce::PluginDescription> types;
    for (auto* format : formats.getFormats())
        if (format->fileMightContainThisPluginType (path))
            format->findAllTypesForFile (types, path);

    if (types.isEmpty())
    {
        error = "No plugin found in " + path;
        return nullptr;
    }

    return formats.createPluginInstance (*types[0], sr, block, error);
}

bool writeWav (const juce::File& file, const juce::AudioBuffer<float>& audio, double sr, int bits, juce::String& error)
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
        wav.createWriterFor (stream.get(), sr, (unsigned int) audio.getNumChannels(), bits, {}, 0));
    if (writer == nullptr)
    {
        error = "Can't create a " + juce::String (bits) + "-bit WAV writer";
        return false;
    }
    stream.release();
    return writer->writeFromAudioSampleBuffer (audio, 0, audio.getNumSamples());
}

} // namespace

int main (int argc, char* argv[])
{
    juce::ScopedJuceInitialiser_GUI juceInit;

    juce::StringArray args;
    for (int i = 1; i < argc; ++i)
        args.add (juce::CharPointer_UTF8 (argv[i]));

    if (args.isEmpty() || args.contains ("--help") || args.contains ("-h"))
    {
        std::cout << kUsage;
        return args.isEmpty() ? 1 : 0;
    }

    if (args[0] == "make-fixtures")
    {
        if (args.size() < 2)
            return fail ("make-fixtures needs a directory");
        juce::String error;
        const auto dir = juce::File::getCurrentWorkingDirectory().getChildFile (args[1]);
        if (! render::writeFixtures (dir, error))
            return fail (error);
        std::cout << "Wrote fixtures to " << dir.getFullPathName() << std::endl;
        return 0;
    }

    // ---- options
    juce::File midiFile, stateFile, saveStateFile, outFile;
    juce::String pluginPath;
    std::vector<int> holdNotes;
    std::vector<std::pair<int, juce::File>> loopFiles;
    std::vector<std::pair<int, juce::File>> loopDirs;
    std::vector<std::pair<int, int>> routes, speeds;
    int globalSpeedIndex = -1;
    double startBeat = -4.0, seconds = -1.0, tail = 1.0, sampleRate = 44100.0, noMidiBpm = 120.0, ppqGrid = 0.0;
    int block = 512, buses = 1, bits = 32;
    bool stopped = false;
    bool verbose = false, requireAudio = false, bench = false, holdAll = false;
    int hostBuses = 0;
    bool requireNoAlloc = false;
    bool normalize = true, midiAtBlockStart = false, midiOneBlockEarly = false;
    int linearInterp = -1;   // -1: leave the state's setting
    juce::File v1Bank;
    juce::File snapshotFile;
    juce::File saveAuPresetFile, auPresetFile;
    juce::String presetName;
    int uiWidth = 720, uiHeight = 620;
    bool uiAdvanced = false;
    juce::StringArray uiSelect, uiHold;

    const auto cwd = juce::File::getCurrentWorkingDirectory();
    for (int i = 0; i < args.size(); ++i)
    {
        const auto& a = args[i];
        auto next = [&] () -> juce::String
        {
            if (i + 1 >= args.size())
                return {};
            return args[++i];
        };

        juce::String left, right;

        if (a == "--midi")              midiFile = cwd.getChildFile (next());
        else if (a == "--state")        stateFile = cwd.getChildFile (next());
        else if (a == "--save-state")   saveStateFile = cwd.getChildFile (next());
        else if (a == "--out")          outFile = cwd.getChildFile (next());
        else if (a == "--plugin")
        {
            const auto p = next();
            if (p == "au")         pluginPath = LOOPO2_BUILT_AU;
            else if (p == "vst3")  pluginPath = LOOPO2_BUILT_VST3;
            else                   pluginPath = cwd.getChildFile (p).getFullPathName();
        }
        else if (a == "--start-beat")   startBeat = next().getDoubleValue();
        else if (a == "--seconds")      seconds = next().getDoubleValue();
        else if (a == "--tail")         tail = next().getDoubleValue();
        else if (a == "--sr")           sampleRate = next().getDoubleValue();
        else if (a == "--block")        block = next().getIntValue();
        else if (a == "--buses")        buses = next().getIntValue();
        else if (a == "--bits")         bits = next().getIntValue();
        else if (a == "--bpm")          noMidiBpm = next().getDoubleValue();
        else if (a == "--ppq-grid")     ppqGrid = next().getDoubleValue();
        else if (a == "--stopped")      stopped = true;
        else if (a == "--verbose")      verbose = true;
        else if (a == "--require-audio") requireAudio = true;
        else if (a == "--bench")         bench = true;
        else if (a == "--hold-all")      holdAll = true;
        else if (a == "--host-buses")    hostBuses = next().getIntValue();
        else if (a == "--require-no-alloc") requireNoAlloc = true;
        else if (a == "--no-normalize") normalize = false;
        else if (a == "--interp")
        {
            const auto v = next();
            if (v == "linear") linearInterp = 1;
            else if (v == "cubic") linearInterp = 0;
            else return fail ("--interp wants linear or cubic");
        }
        else if (a == "--midi-at-block-start") midiAtBlockStart = true;
        else if (a == "--midi-one-block-early") midiOneBlockEarly = true;
        else if (a == "--v1-bank")      v1Bank = cwd.getChildFile (next());
        else if (a == "--snapshot-ui")  snapshotFile = cwd.getChildFile (next());
        else if (a == "--save-aupreset") saveAuPresetFile = cwd.getChildFile (next());
        else if (a == "--aupreset")     auPresetFile = cwd.getChildFile (next());
        else if (a == "--preset-name")  presetName = next();
        else if (a == "--ui-advanced")  uiAdvanced = true;
        else if (a == "--ui-select")    uiSelect.add (next());
        else if (a == "--ui-hold")      uiHold.add (next());
        else if (a == "--ui-size")
        {
            const auto size = next();
            uiWidth = size.upToFirstOccurrenceOf ("x", false, true).getIntValue();
            uiHeight = size.fromFirstOccurrenceOf ("x", false, true).getIntValue();
            if (uiWidth < 100 || uiHeight < 100) return fail ("bad --ui-size, e.g. 720x620");
        }
        else if (a == "--hold")
        {
            const int n = parseNote (next());
            if (n < 0) return fail ("bad --hold note");
            holdNotes.push_back (n);
        }
        else if (a == "--loop")
        {
            if (! splitAssignment (next(), left, right)) return fail ("--loop wants NOTE=FILE");
            const int n = parseNote (left);
            if (n < 0) return fail ("bad note in --loop: " + left);
            loopFiles.emplace_back (n, cwd.getChildFile (right));
        }
        else if (a == "--loop-dir")
        {
            auto spec = next();
            int n = Loopo2Processor::kDefaultFirstNote;
            if (spec.containsChar ('@'))
            {
                n = parseNote (spec.fromLastOccurrenceOf ("@", false, false));
                spec = spec.upToLastOccurrenceOf ("@", false, false);
                if (n < 0) return fail ("bad note in --loop-dir");
            }
            loopDirs.emplace_back (n, cwd.getChildFile (spec));
        }
        else if (a == "--route")
        {
            if (! splitAssignment (next(), left, right)) return fail ("--route wants NOTE=OUT");
            const int n = parseNote (left), bus = parseOutputBus (right);
            if (n < 0 || bus < 0) return fail ("bad --route " + left + "=" + right);
            routes.emplace_back (n, bus);
        }
        else if (a == "--speed")
        {
            if (! splitAssignment (next(), left, right)) return fail ("--speed wants NOTE=SPEED");
            const int n = parseNote (left), s = parseSpeed (right);
            if (n < 0 || s < 0) return fail ("bad --speed " + left + "=" + right);
            speeds.emplace_back (n, s);
        }
        else if (a == "--global-speed")
        {
            globalSpeedIndex = parseSpeed (next());
            if (globalSpeedIndex < 0) return fail ("bad --global-speed");
        }
        else
            return fail ("unknown option " + a + " (try --help)");
    }

    if (outFile == juce::File() && snapshotFile == juce::File() && saveAuPresetFile == juce::File() && ! bench)
        return fail ("--out is required");
    if (! (sampleRate >= 8000.0 && sampleRate <= 384000.0)) return fail ("bad --sr");
    if (block < 1 || block > 65536) return fail ("bad --block");
    if (buses < 1 || buses > kNumOutputBuses) return fail ("--buses must be 1..15");
    if (bits != 16 && bits != 24 && bits != 32) return fail ("--bits must be 16, 24 or 32");

    // ---- build the plugin state with the built-in processor
    Loopo2Processor builder;

    if (stateFile != juce::File())
    {
        juce::MemoryBlock data;
        if (! stateFile.loadFileAsData (data))
            return fail ("can't read " + stateFile.getFullPathName());
        if (! state::deserialize (data.getData(), data.getSize()).snapshot.has_value())
            return fail (stateFile.getFileName() + " is not a Loopo2 state/preset");
        builder.setStateInformation (data.getData(), (int) data.getSize());
    }

    for (const auto& [firstNote, dir] : loopDirs)
    {
        int n = firstNote;
        for (const auto& f : Loopo2Processor::getAudioFilesInFolder (dir))
        {
            if (n >= kNumNotes) break;
            loopFiles.emplace_back (n++, f);
        }
    }

    for (const auto& [note, file] : loopFiles)
    {
        auto result = loadLoopFromFile (file, normalize);
        if (result.sample == nullptr)
            return fail (result.error);
        builder.setLoop (note, result.sample);
    }
    for (const auto& [note, bus] : routes)   builder.setLoopOutput (note, bus);
    for (const auto& [note, s] : speeds)     builder.setLoopSpeed (note, s);
    if (linearInterp >= 0)
        builder.getParameters().getParameter (Loopo2Processor::kLinearInterpolationParamId)
            ->setValueNotifyingHost (linearInterp == 1 ? 1.0f : 0.0f);
    if (globalSpeedIndex >= 0)
    {
        auto* p = builder.getParameters().getParameter (Loopo2Processor::kGlobalSpeedParamId);
        p->setValueNotifyingHost (p->convertTo0to1 ((float) globalSpeedIndex));
    }

    if (presetName.isNotEmpty())
        builder.setPresetName (presetName);

    juce::MemoryBlock stateBlob;
    builder.getStateInformation (stateBlob);

    if (v1Bank != juce::File())
    {
        // v1's state: its parameter tree, as JUCE's copyXmlToBinary.
        if (pluginPath.isEmpty())
            return fail ("--v1-bank needs --plugin (the v1 component)");
        juce::XmlElement xml ("PLUGIN_PARAMS2");
        xml.setAttribute ("loopBankPathParam", v1Bank.getFullPathName());
        stateBlob.reset();
        juce::AudioProcessor::copyXmlToBinary (xml, stateBlob);
    }

    if (saveStateFile != juce::File())
        if (! saveStateFile.replaceWithData (stateBlob.getData(), stateBlob.getSize()))
            return fail ("can't write " + saveStateFile.getFullPathName());

    if (snapshotFile != juce::File())
    {
        if (! uiHold.isEmpty())
        {
            // Play the notes for one block so the editor shows them sounding.
            builder.prepareToPlay (sampleRate, block);
            juce::AudioBuffer<float> scratch (builder.getTotalNumOutputChannels(), block);
            juce::MidiBuffer notes;
            for (auto& h : uiHold)
            {
                const int n = parseNote (h);
                if (n < 0) return fail ("bad --ui-hold " + h);
                notes.addEvent (juce::MidiMessage::noteOn (1, n, (juce::uint8) 100), 0);
            }
            builder.processBlock (scratch, notes);
        }
        std::unique_ptr<juce::AudioProcessorEditor> editor (builder.createEditor());
        if (auto* loopoEditor = dynamic_cast<Loopo2Editor*> (editor.get()))
            loopoEditor->timerTickForTesting();
        editor->setSize (uiWidth, uiHeight);
        if (auto* loopoEditor = dynamic_cast<Loopo2Editor*> (editor.get()))
            for (int i = 0; i < uiSelect.size(); ++i)
            {
                const int n = parseNote (uiSelect[i]);
                if (n < 0) return fail ("bad --ui-select " + uiSelect[i]);
                loopoEditor->clickRowForTesting (n, i == 0 ? juce::ModifierKeys()
                                                           : juce::ModifierKeys (juce::ModifierKeys::commandModifier));
            }
        if (uiAdvanced)
            for (auto* child : editor->getChildren())
                if (auto* button = dynamic_cast<juce::TextButton*> (child); button != nullptr && button->getButtonText() == "Advanced")
                {
                    button->setToggleState (true, juce::dontSendNotification);
                    if (button->onClick) button->onClick();
                }
        const auto image = editor->createComponentSnapshot (editor->getLocalBounds(), true, 1.0f);
        snapshotFile.deleteFile();
        juce::FileOutputStream png (snapshotFile);
        juce::PNGImageFormat format;
        if (! png.openedOk() || ! format.writeImageToStream (image, png))
            return fail ("can't write " + snapshotFile.getFullPathName());
        editor.reset();
        std::cout << "Wrote " << snapshotFile.getFullPathName() << std::endl;
        if (outFile == juce::File())
            return 0;
    }

    // ---- the processor to render with
    std::unique_ptr<juce::AudioPluginInstance> hosted;
    juce::AudioProcessor* proc = &builder;
    std::int64_t footprintBeforeHost = -1;
    if (pluginPath.isNotEmpty())
    {
        if (bench)
            footprintBeforeHost = render::processFootprintBytes();
        juce::String error;
        hosted = hostPlugin (pluginPath, sampleRate, block, error);
        if (hosted == nullptr)
            return fail (error);
        if (hostBuses > 0)
        {
            auto layout = hosted->getBusesLayout();
            for (int i = hostBuses; i < layout.outputBuses.size(); ++i)
                layout.outputBuses.getReference (i) = juce::AudioChannelSet::disabled();
            if (! hosted->setBusesLayout (layout))
                return fail ("the hosted plugin refused " + juce::String (hostBuses) + " output buses");
            hosted->prepareToPlay (sampleRate, block);
        }
        // The host's setStateInformation wants its wrapper format, not our bytes.
        const auto format = hosted->getPluginDescription().pluginFormatName;
        juce::MemoryBlock wrapped;
        if (format == "VST3")
            wrapped = render::wrapStateForVst3Host (stateBlob);
        else if (format == "AudioUnit")
        {
            juce::MemoryBlock current;
            hosted->getStateInformation (current);
            wrapped = render::wrapStateForAuHost (current, stateBlob);
        }
        if (auPresetFile != juce::File())
        {
            if (format != "AudioUnit")
                return fail ("--aupreset needs --plugin au");
            wrapped.reset();
            if (! auPresetFile.loadFileAsData (wrapped))   // an .aupreset is exactly the AU host format
                return fail ("can't read " + auPresetFile.getFullPathName());
        }
        if (wrapped.isEmpty())
            return fail ("don't know how to pass state to a hosted " + format + " plugin");
        const auto ls0 = juce::Time::getHighResolutionTicks();
        hosted->setStateInformation (wrapped.getData(), (int) wrapped.getSize());
        const auto ls1 = juce::Time::getHighResolutionTicks();
        proc = hosted.get();
        if (bench)
        {
            const auto fpBefore = render::processFootprintBytes();
            juce::MemoryBlock saved;
            const auto gs0 = juce::Time::getHighResolutionTicks();
            hosted->getStateInformation (saved);
            const auto gs1 = juce::Time::getHighResolutionTicks();
            const auto fpAfter = render::processFootprintBytes();
            std::cout << "bench: through the " << format << " wrapper: restoring state took "
                      << juce::String (1000.0 * juce::Time::highResolutionTicksToSeconds (ls1 - ls0), 1)
                      << " ms; saving took " << juce::String (1000.0 * juce::Time::highResolutionTicksToSeconds (gs1 - gs0), 1)
                      << " ms, made " << juce::String ((double) saved.getSize() / 1048576.0, 1)
                      << " MB, footprint +" << juce::String ((double) (fpAfter - fpBefore) / 1048576.0, 1) << " MB" << std::endl;
        }
        if (bench)
        {
            wrapped.reset();
            stateBlob.reset();
        }

        if (saveAuPresetFile != juce::File())
        {
            if (format != "AudioUnit")
                return fail ("--save-aupreset needs --plugin au");
            juce::MemoryBlock current;
            hosted->getStateInformation (current);   // the AU's own SaveState
            const auto name = presetName.isNotEmpty() ? presetName : saveAuPresetFile.getFileNameWithoutExtension();
            const auto preset = render::makeAuPreset (current, name);
            if (preset.isEmpty() || ! saveAuPresetFile.replaceWithData (preset.getData(), preset.getSize()))
                return fail ("can't write " + saveAuPresetFile.getFullPathName());
            std::cout << "Wrote " << saveAuPresetFile.getFullPathName() << std::endl;
            if (outFile == juce::File())
                return 0;
        }
    }
    else if (saveAuPresetFile != juce::File() || auPresetFile != juce::File())
        return fail ("--save-aupreset / --aupreset need --plugin au");

    proc->enableAllBuses();
    proc->setRateAndBufferSizeDetails (sampleRate, block);
    proc->prepareToPlay (sampleRate, block);

    FakePlayHead playHead;
    proc->setPlayHead (&playHead);

    if (verbose)
    {
        juce::MemoryBlock check;
        proc->getStateInformation (check);
        std::cout << "processor: " << proc->getName() << ", " << proc->getBusCount (false) << " output buses, "
                  << proc->getTotalNumOutputChannels() << " output channels, accepts MIDI: "
                  << (proc->acceptsMidi() ? "yes" : "no") << "\n"
                  << "state: " << stateBlob.getSize() << " bytes; processor now reports " << check.getSize()
                  << " bytes" << (hosted != nullptr ? " (in the host wrapper's format)" : "") << std::endl;
    }

    // ---- timeline
    render::MidiTimeline timeline;
    if (midiFile != juce::File())
    {
        juce::String error;
        if (! timeline.loadFromFile (midiFile, error))
            return fail (error);
    }
    else
    {
        timeline.setTempoMap ({ { 0.0, noMidiBpm } });
    }

    const double startSeconds = timeline.secondsAtBeat (startBeat);
    if (seconds < 0.0)
        seconds = juce::jmax (0.0, timeline.secondsAtBeat (timeline.getLastEventBeat()) - startSeconds) + tail;
    const auto totalSamples = (int) std::ceil (seconds * sampleRate);

    struct TimedEvent { int sample; juce::MidiMessage message; };
    std::vector<TimedEvent> timed;
    if (holdAll)
        for (int note = 0; note < kNumNotes; ++note)
            if (builder.getSlot (note).sample != nullptr)
                holdNotes.push_back (note);
    for (int note : holdNotes)
        timed.push_back ({ 0, juce::MidiMessage::noteOn (1, note, (juce::uint8) 100) });
    for (const auto& e : timeline.getEvents())
    {
        const auto s = (juce::int64) std::llround ((timeline.secondsAtBeat (e.beat) - startSeconds) * sampleRate);
        if (s >= 0 && s < totalSamples)
            timed.push_back ({ (int) s, e.message });
    }
    std::stable_sort (timed.begin(), timed.end(), [] (const auto& a, const auto& b) { return a.sample < b.sample; });

    // Blocks: `block` samples, split where the tempo changes, so each block
    // has one tempo and the result doesn't depend on where the block grid
    // falls. (Hosts report one tempo per block; this is the sample-accurate
    // case.)
    std::vector<int> tempoChangeSamples;
    for (auto secs : timeline.getTempoChangeSeconds())
    {
        const auto s = (juce::int64) std::llround ((secs - startSeconds) * sampleRate);
        if (s > 0 && s < totalSamples)
            tempoChangeSamples.push_back ((int) s);
    }
    std::vector<int> blockStarts;
    for (int pos = 0, len = 0; pos < totalSamples; pos += len)
    {
        len = juce::jmin (block, totalSamples - pos);
        for (int change : tempoChangeSamples)
            if (change > pos && change < pos + len)
                len = change - pos;
        blockStarts.push_back (pos);
    }

    if (midiAtBlockStart || midiOneBlockEarly)
    {
        for (auto& e : timed)
        {
            auto b = (int) (std::upper_bound (blockStarts.begin(), blockStarts.end(), e.sample) - blockStarts.begin()) - 1;
            if (midiOneBlockEarly)
                b = juce::jmax (0, b - 1);
            e.sample = blockStarts[(size_t) juce::jmax (0, b)];
        }
    }

    // ---- render
    std::vector<double> benchLoad;
    std::int64_t benchAllocs = 0, benchFrees = 0;
    int firstAllocBlock = -1;
    if (bench)
    {
        benchLoad.reserve (blockStarts.size());
        // Self-check: the counter must see a deliberate allocation.
        render::allocCounterBegin();
        static void* volatile escape = nullptr;   // keeps the compiler from eliding the pair
        escape = std::malloc (1000);
        std::free (escape);
        render::allocCounterEnd();
        render::allocCounterResetFirstStack();
        std::cout << "bench: allocation counter self-check saw " << render::allocCounterAllocations()
                  << " allocations, " << render::allocCounterFrees() << " frees (expect 1 and 1)" << std::endl;
    }

    const int procChannels = proc->getTotalNumOutputChannels();
    const int outChannels = juce::jmin (buses * 2, procChannels);
    juce::AudioBuffer<float> output (outChannels, totalSamples);
    output.clear();
    juce::AudioBuffer<float> work (juce::jmax (1, procChannels), block);
    juce::MidiBuffer midi;
    size_t nextEvent = 0;

    for (size_t bi = 0; bi < blockStarts.size(); ++bi)
    {
        const int pos = blockStarts[bi];
        const int len = (bi + 1 < blockStarts.size() ? blockStarts[bi + 1] : totalSamples) - pos;
        juce::AudioBuffer<float> view (work.getArrayOfWritePointers(), work.getNumChannels(), len);
        view.clear();

        const double t = startSeconds + pos / sampleRate;
        const double beat = timeline.beatAtSeconds (t);
        juce::AudioPlayHead::PositionInfo info;
        info.setIsPlaying (! stopped);
        // Logic 10.7.7 reports ppq rounded up to 1/15360 beat (seen in its logs).
        info.setPpqPosition (ppqGrid > 0.0 ? std::ceil (beat * ppqGrid - 1.0e-9) / ppqGrid : beat);
        info.setTimeInSamples ((juce::int64) std::llround (t * sampleRate));
        info.setTimeInSeconds (t);
        // Tempo from the middle of the block: blocks are split at tempo
        // changes, and at the exact start, rounding can land on the previous
        // segment (e.g. beat 29.9999999 instead of 30).
        info.setBpm (timeline.bpmAtBeat (timeline.beatAtSeconds (t + 0.5 * len / sampleRate)));
        info.setTimeSignature (juce::AudioPlayHead::TimeSignature { 4, 4 });
        if (stopped)
        {
            // A stopped host keeps reporting where the playhead sits.
            info.setPpqPosition (startBeat);
            info.setTimeInSamples ((juce::int64) std::llround (startSeconds * sampleRate));
        }
        playHead.info = info;

        midi.clear();
        while (nextEvent < timed.size() && timed[nextEvent].sample < pos + len)
        {
            midi.addEvent (timed[nextEvent].message, timed[nextEvent].sample - pos);
            ++nextEvent;
        }

        if (bench)
        {
            render::allocCounterBegin();
            const auto t0 = juce::Time::getHighResolutionTicks();
            proc->processBlock (view, midi);
            const auto t1 = juce::Time::getHighResolutionTicks();
            render::allocCounterEnd();
            benchLoad.push_back (juce::Time::highResolutionTicksToSeconds (t1 - t0) * sampleRate / (double) len);
            benchAllocs += render::allocCounterAllocations();
            benchFrees += render::allocCounterFrees();
            if (render::allocCounterAllocations() + render::allocCounterFrees() > 0 && firstAllocBlock < 0)
                firstAllocBlock = (int) bi;
        }
        else
        {
            proc->processBlock (view, midi);
        }

        for (int ch = 0; ch < outChannels; ++ch)
            output.copyFrom (ch, pos, view, ch, 0, len);
    }

    if (bench)
    {
        auto sorted = benchLoad;
        std::sort (sorted.begin(), sorted.end());
        auto pct = [&] (double q) { return sorted.empty() ? 0.0 : 100.0 * sorted[(size_t) std::min ((double) sorted.size() - 1, q * (double) sorted.size())]; };
        double sum = 0.0;
        for (auto v : benchLoad) sum += v;
        int over = 0;
        for (auto v : benchLoad) over += v > 1.0 ? 1 : 0;
        std::cout << "bench: " << benchLoad.size() << " blocks of " << block << " @ " << sampleRate << " Hz, "
                  << holdNotes.size() << " notes held, " << proc->getTotalNumOutputChannels() << " channels"
                  << (pluginPath.isNotEmpty() ? " (hosted " + pluginPath + ")" : juce::String()) << "\n"
                  << "  load per block (% of the block's duration): mean "
                  << juce::String (benchLoad.empty() ? 0.0 : 100.0 * sum / (double) benchLoad.size(), 3)
                  << ", p50 " << juce::String (pct (0.5), 3) << ", p99 " << juce::String (pct (0.99), 3)
                  << ", p99.9 " << juce::String (pct (0.999), 3) << ", max " << juce::String (pct (1.0), 3)
                  << "; blocks over 100%: " << over << "\n"
                  << "  heap inside processBlock: " << benchAllocs << " allocations, " << benchFrees << " frees"
                  << (firstAllocBlock >= 0 ? " (first in block " + juce::String (firstAllocBlock) + ")" : juce::String())
                  << (render::allocCounterAvailable() ? juce::String() : juce::String (" (not measurable here)"))
                  << std::endl;
        {
            juce::MemoryBlock st;
            const auto g0 = juce::Time::getHighResolutionTicks();
            builder.getStateInformation (st);
            const auto g1 = juce::Time::getHighResolutionTicks();
            Loopo2Processor restored;
            restored.setStateInformation (st.getData(), (int) st.getSize());
            const auto g2 = juce::Time::getHighResolutionTicks();
            std::cout << "  state: " << juce::String ((double) st.getSize() / 1048576.0, 1) << " MB; getStateInformation "
                      << juce::String (1000.0 * juce::Time::highResolutionTicksToSeconds (g1 - g0), 1) << " ms, setStateInformation "
                      << juce::String (1000.0 * juce::Time::highResolutionTicksToSeconds (g2 - g1), 1) << " ms (message thread in Logic)"
                      << std::endl;
        }
        {
            // What a save would cost without the stored FLAC: encode every loop
            // again (same settings as the plugin), or write it uncompressed.
            double flacMs = 0.0, wav24Ms = 0.0, rawMs = 0.0;
            std::int64_t flacOut = 0, wav24Out = 0, rawOut = 0;
            for (int note = 0; note < kNumNotes; ++note)
            {
                auto s = builder.getSlot (note).sample;
                if (s == nullptr)
                    continue;
                const int chans = juce::jmin (2, s->audio.getNumChannels());
                auto encodeWith = [&] (juce::AudioFormat& fmt, int bitDepth, double& ms, std::int64_t& outBytes)
                {
                    juce::MemoryBlock out;
                    const auto t0 = juce::Time::getHighResolutionTicks();
                    {
                        auto* stream = new juce::MemoryOutputStream (out, false);
                        std::unique_ptr<juce::AudioFormatWriter> w (fmt.createWriterFor (stream, s->sourceSampleRate, (unsigned int) chans, bitDepth, {}, 0));
                        if (w == nullptr) { delete stream; return; }
                        w->writeFromAudioSampleBuffer (s->audio, 0, s->audio.getNumSamples());
                    }
                    ms += 1000.0 * juce::Time::highResolutionTicksToSeconds (juce::Time::getHighResolutionTicks() - t0);
                    outBytes += (std::int64_t) out.getSize();
                };
                juce::FlacAudioFormat flacFmt;
                juce::WavAudioFormat wavFmt;
                encodeWith (flacFmt, 24, flacMs, flacOut);
                encodeWith (wavFmt, 24, wav24Ms, wav24Out);
                const auto t0 = juce::Time::getHighResolutionTicks();
                juce::MemoryBlock raw ((size_t) chans * (size_t) s->audio.getNumSamples() * sizeof (float));
                for (int ch = 0; ch < chans; ++ch)
                    std::memcpy ((float*) raw.getData() + (size_t) ch * (size_t) s->audio.getNumSamples(),
                                 s->audio.getReadPointer (ch), (size_t) s->audio.getNumSamples() * sizeof (float));
                rawMs += 1000.0 * juce::Time::highResolutionTicksToSeconds (juce::Time::getHighResolutionTicks() - t0);
                rawOut += (std::int64_t) raw.getSize();
            }
            auto mb = [] (std::int64_t b) { return juce::String ((double) b / 1048576.0, 1) + " MB"; };
            std::cout << "  save without stored FLAC: re-encode FLAC-24 " << juce::String (flacMs, 0) << " ms -> " << mb (flacOut)
                      << "; WAV-24 " << juce::String (wav24Ms, 0) << " ms -> " << mb (wav24Out)
                      << "; raw float " << juce::String (rawMs, 0) << " ms -> " << mb (rawOut) << std::endl;
        }
        std::int64_t audioBytes = 0, flacBytes = 0;
        for (int note = 0; note < kNumNotes; ++note)
            if (auto s = builder.getSlot (note).sample)
            {
                audioBytes += (std::int64_t) s->audio.getNumChannels() * s->audio.getNumSamples() * (std::int64_t) sizeof (float);
                flacBytes += (std::int64_t) s->flacData.getSize();
            }
        if (footprintBeforeHost >= 0)
            std::cout << "  memory: the hosted plugin added "
                      << juce::String ((double) (render::processFootprintBytes() - footprintBeforeHost) / 1048576.0, 1)
                      << " MB to the process footprint (measured after rendering)" << std::endl;
        std::cout << "  memory: loops hold " << juce::String ((double) audioBytes / 1048576.0, 1) << " MB of float audio + "
                  << juce::String ((double) flacBytes / 1048576.0, 1) << " MB of FLAC; process footprint "
                  << juce::String ((double) render::processFootprintBytes() / 1048576.0, 1) << " MB" << std::endl;
        if (benchAllocs > 0)
            std::cout << "  first allocation's call stack:\n" << render::allocCounterFirstStack() << std::endl;
        if (requireNoAlloc && benchAllocs + benchFrees > 0)
        {
            std::cerr << "loopo2-render: processBlock used the heap (--require-no-alloc)" << std::endl;
            return 4;
        }
        if (outFile == juce::File())
            return 0;
    }

    proc->releaseResources();
    proc->setPlayHead (nullptr);

    juce::String error;
    if (! writeWav (outFile, output, sampleRate, bits, error))
        return fail (error);

    std::cout << "Wrote " << outFile.getFullPathName() << ": " << totalSamples << " samples, "
              << outChannels << " channels";
    for (int bus = 0; bus * 2 < outChannels; ++bus)
    {
        float peak = 0.0f;
        for (int ch = bus * 2; ch < juce::jmin (outChannels, bus * 2 + 2); ++ch)
            peak = juce::jmax (peak, output.getMagnitude (ch, 0, totalSamples));
        std::cout << (bus == 0 ? " | peak" : "") << " bus" << (bus + 1) << "="
                  << juce::String (juce::Decibels::gainToDecibels (peak, -120.0f), 1) << "dB";
    }
    std::cout << std::endl;

    const auto status = builder.getStatus();
    if (status.isNotEmpty())
        std::cout << "state: " << status << std::endl;

    if (requireAudio)
    {
        for (int ch = 0; ch < outChannels; ++ch)
            if (output.getMagnitude (ch, 0, totalSamples) > 0.0f)
                return 0;
        std::cerr << "loopo2-render: output is silent (--require-audio)" << std::endl;
        return 3;
    }
    return 0;
}
