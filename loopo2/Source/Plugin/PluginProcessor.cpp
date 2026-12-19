#include "PluginProcessor.h"
#include "UI/PluginEditor.h"

#include <algorithm>

namespace loopo2
{

//==============================================================================
juce::AudioProcessorValueTreeState::ParameterLayout Loopo2Processor::createParameterLayout()
{
    juce::StringArray speedNames;
    for (auto* n : kSpeedNames)
        speedNames.add (n);

    juce::AudioProcessorValueTreeState::ParameterLayout layout;
    layout.add (std::make_unique<juce::AudioParameterChoice> (
        juce::ParameterID { kGlobalSpeedParamId, 1 }, "Global Speed", speedNames, kDefaultSpeedIndex));
    layout.add (std::make_unique<juce::AudioParameterBool> (
        juce::ParameterID { kLinearInterpolationParamId, 1 }, "Linear Interpolation", false,
        juce::AudioParameterBoolAttributes().withAutomatable (false)));
    return layout;
}

juce::AudioProcessor::BusesProperties Loopo2Processor::createBuses()
{
    // Main stereo out plus 15 more stereo outs, off unless the host enables
    // them (Logic: "Multi Output (16xStereo)").
    auto props = BusesProperties().withOutput ("Main", juce::AudioChannelSet::stereo(), true);
    for (int i = 2; i <= kNumOutputBuses; ++i)
        props = props.withOutput ("Out " + juce::String (i), juce::AudioChannelSet::stereo(), false);
    return props;
}

Loopo2Processor::Loopo2Processor()
    : AudioProcessor (createBuses()),
      parameters (*this, nullptr, "PARAMS", createParameterLayout())
{
    globalSpeedParam = parameters.getRawParameterValue (kGlobalSpeedParamId);
    linearInterpolationParam = parameters.getRawParameterValue (kLinearInterpolationParamId);
    std::lock_guard<std::mutex> lock (modelLock);
    publishTable();
}

Loopo2Processor::~Loopo2Processor()
{
    loader.removeAllJobs (true, 10000);
    delete pendingTable.exchange (nullptr);
    delete activeTable;
    activeTable = nullptr;
    collectGarbage();
}

//==============================================================================
bool Loopo2Processor::isBusesLayoutSupported (const BusesLayout& layouts) const
{
    if (layouts.inputBuses.size() > 0)
        for (const auto& in : layouts.inputBuses)
            if (! in.isDisabled())
                return false;

    if (layouts.outputBuses.isEmpty())
        return false;

    // Main is always stereo. (Accepting mono too made Logic offer Mono and
    // "Multi Output (NxMono)" variants, which Loopo2 has no use for.)
    if (layouts.outputBuses.getReference (0) != juce::AudioChannelSet::stereo())
        return false;

    for (int i = 1; i < layouts.outputBuses.size(); ++i)
    {
        const auto& bus = layouts.outputBuses.getReference (i);
        if (! bus.isDisabled() && bus != juce::AudioChannelSet::stereo())
            return false;
    }
    return true;
}

juce::String Loopo2Processor::describeOutputs (juce::uint32 mask)
{
    juce::StringArray names;
    for (int bus = 0; bus < kNumOutputBuses; ++bus)
        if ((mask >> bus) & 1u)
            names.add (outputBusName (bus));

    if (names.isEmpty())
        return "none";
    if (names.size() == kNumOutputBuses)
        return "all 16 (Main, 3-4 ... 31-32)";
    return names.joinIntoString (", ");
}

void Loopo2Processor::prepareToPlay (double sampleRate, int)
{
    engine.prepare (sampleRate);
    keyboardState.reset();
}

void Loopo2Processor::releaseResources()
{
    collectGarbage();
}

void Loopo2Processor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi)
{
    juce::ScopedNoDenormals noDenormals;
    const int numSamples = buffer.getNumSamples();

    for (int ch = 0; ch < buffer.getNumChannels(); ++ch)
        buffer.clear (ch, 0, numSamples);

    // Pick up a newly published table, if there's room to retire the old one.
    if (pendingTable.load (std::memory_order_acquire) != nullptr && retiredFifo.getFreeSpace() > 0)
    {
        if (auto* fresh = pendingTable.exchange (nullptr, std::memory_order_acq_rel))
        {
            if (activeTable != nullptr)
            {
                const auto scope = retiredFifo.write (1);
                if (scope.blockSize1 > 0) retiredTables[(size_t) scope.startIndex1] = activeTable;
                else                      retiredTables[(size_t) scope.startIndex2] = activeTable;
            }
            activeTable = fresh;
        }
    }

    // Notes clicked on the editor's keys.
    keyboardState.processNextMidiBuffer (midi, 0, numSamples, true);

    TransportInfo transport;
    if (auto* playHead = getPlayHead())
    {
        if (const auto pos = playHead->getPosition())
        {
            transport.isPlaying = pos->getIsPlaying();
            if (const auto ppq = pos->getPpqPosition())     transport.ppqPosition = *ppq;
            if (const auto t = pos->getTimeInSamples())     transport.timeInSamples = *t;
            if (const auto bpm = pos->getBpm())             transport.bpm = *bpm;
        }
    }

    LoopEngine::Outputs outputs;
    juce::uint32 mask = 0;
    for (int bus = 0; bus < juce::jmin (kNumOutputBuses, getBusCount (false)); ++bus)
    {
        const auto* b = getBus (false, bus);
        if (b == nullptr || ! b->isEnabled())
            continue;
        auto busBuffer = getBusBuffer (buffer, false, bus);
        if (busBuffer.getNumChannels() >= 1)
        {
            outputs.left[(size_t) bus] = busBuffer.getWritePointer (0);
            mask |= 1u << bus;
        }
        if (busBuffer.getNumChannels() >= 2)
            outputs.right[(size_t) bus] = busBuffer.getWritePointer (1);
    }
    activeOutputMask.store (mask, std::memory_order_relaxed);
    lastBlockChannels.store (buffer.getNumChannels(), std::memory_order_relaxed);

    const double globalSpeed = speedForIndex ((int) std::lround (globalSpeedParam->load()));
    engine.setLinearInterpolation (linearInterpolationParam->load() >= 0.5f);
    engine.process (activeTable, transport, globalSpeed, midi, outputs, numSamples);

    midi.clear();
}

juce::AudioProcessorEditor* Loopo2Processor::createEditor()
{
    return new Loopo2Editor (*this);
}

//==============================================================================
void Loopo2Processor::publishTable()
{
    auto* table = new LoopTable();
    table->slots = slots;

    // A table that was published but never picked up is ours to delete: the
    // audio thread can only obtain tables through this exchange.
    delete pendingTable.exchange (table, std::memory_order_acq_rel);

    collectGarbage();
}

void Loopo2Processor::collectGarbage()
{
    std::lock_guard<std::mutex> lock (garbageLock);
    const auto scope = retiredFifo.read (retiredFifo.getNumReady());
    for (int i = 0; i < scope.blockSize1; ++i)
        delete std::exchange (retiredTables[(size_t) (scope.startIndex1 + i)], nullptr);
    for (int i = 0; i < scope.blockSize2; ++i)
        delete std::exchange (retiredTables[(size_t) (scope.startIndex2 + i)], nullptr);
}

LoopSlot Loopo2Processor::getSlot (int note) const
{
    std::lock_guard<std::mutex> lock (modelLock);
    return juce::isPositiveAndBelow (note, kNumNotes) ? slots[(size_t) note] : LoopSlot {};
}

SlotArray Loopo2Processor::getSlots() const
{
    std::lock_guard<std::mutex> lock (modelLock);
    return slots;
}

void Loopo2Processor::replaceSlots (const SlotArray& newSlots)
{
    {
        std::lock_guard<std::mutex> lock (modelLock);
        slots = newSlots;
        publishTable();
    }
    sendChangeMessage();
}

// One undo step: the whole slot array before and after. Slots are cheap to
// copy (the audio is shared), and whole snapshots make every edit, however
// complicated, trivially reversible.
//
// Memory: a step keeps alive any audio that only it refers to (e.g. a bank
// that was replaced). Its size in undo units is 1 + that audio in MB, and
// the UndoManager drops the oldest steps once the total passes its budget,
// which frees that audio.
class Loopo2Processor::SlotsAction : public juce::UndoableAction
{
public:
    SlotsAction (Loopo2Processor& p, SlotArray b, SlotArray a)
        : processor (p), before (std::move (b)), after (std::move (a)),
          units (1 + (int) (uniqueAudioBytes (before, after) / (1024 * 1024))) {}

    bool perform() override        { processor.replaceSlots (after); return true; }
    bool undo() override           { processor.replaceSlots (before); return true; }
    int getSizeInUnits() override  { return units; }

    // Audio in one array and not the other: what this step holds on to that
    // the current state may not.
    static size_t uniqueAudioBytes (const SlotArray& x, const SlotArray& y)
    {
        auto bytesOf = [] (const LoopSample& s)
        {
            return (size_t) s.audio.getNumChannels() * (size_t) s.audio.getNumSamples() * sizeof (float)
                   + (size_t) s.flacData.getSize();
        };
        auto contains = [] (const SlotArray& arr, const LoopSample* s)
        {
            for (const auto& slot : arr)
                if (slot.sample.get() == s)
                    return true;
            return false;
        };

        size_t total = 0;
        std::vector<const LoopSample*> counted;
        for (const auto* arr : { &x, &y })
        {
            const auto& other = (arr == &x) ? y : x;
            for (const auto& slot : *arr)
            {
                const auto* s = slot.sample.get();
                if (s == nullptr || contains (other, s) || std::find (counted.begin(), counted.end(), s) != counted.end())
                    continue;
                counted.push_back (s);
                total += bytesOf (*s);
            }
        }
        return total;
    }

private:
    Loopo2Processor& processor;
    SlotArray before, after;
    const int units;
};

bool Loopo2Processor::editSlots (const juce::String& name, const std::function<void (SlotArray&)>& edit)
{
    std::lock_guard<std::recursive_mutex> lock (undoLock);
    const auto before = getSlots();
    auto after = before;
    edit (after);
    if (sameSlots (before, after))
        return false;

    undoManager.beginNewTransaction (name);
    undoManager.perform (new SlotsAction (*this, before, after));
    return true;
}

namespace
{
    juce::String noteName (int note)   { return juce::MidiMessage::getMidiNoteName (note, true, true, 3); }

    juce::String describeNotes (const NoteSet& notes)
    {
        if (notes.count() == 1)
            for (int n = 0; n < kNumNotes; ++n)
                if (notes.test ((size_t) n))
                    return noteName (n);
        return juce::String ((int) notes.count()) + " notes";
    }
}

void Loopo2Processor::setLoop (int note, LoopSamplePtr sample)
{
    if (! juce::isPositiveAndBelow (note, kNumNotes))
        return;
    const auto name = (sample != nullptr ? "Set loop on " : "Clear ") + noteName (note);
    editSlots (name, [&] (SlotArray& s) { s[(size_t) note].sample = std::move (sample); });
}

void Loopo2Processor::clearLoop (int note)
{
    setLoop (note, nullptr);
}

void Loopo2Processor::clearAllLoops()
{
    editSlots ("Clear all", [] (SlotArray& s) { for (auto& slot : s) slot = {}; });
}

void Loopo2Processor::clearNotes (const NoteSet& notes)
{
    editSlots ("Clear " + describeNotes (notes), [&] (SlotArray& s)
    {
        for (int n = 0; n < kNumNotes; ++n)
            if (notes.test ((size_t) n))
                s[(size_t) n].sample = nullptr;
    });
}

void Loopo2Processor::setLoopOutput (int note, int bus)
{
    if (! juce::isPositiveAndBelow (note, kNumNotes))
        return;
    bus = juce::jlimit (0, kNumOutputBuses - 1, bus);
    editSlots ("Output " + outputBusName (bus) + " for " + noteName (note),
               [&] (SlotArray& s) { s[(size_t) note].outputBus = bus; });
}

void Loopo2Processor::setLoopSpeed (int note, int speedIndex)
{
    if (! juce::isPositiveAndBelow (note, kNumNotes))
        return;
    speedIndex = juce::jlimit (0, kNumSpeeds - 1, speedIndex);
    editSlots (juce::String ("Speed ") + kSpeedNames[speedIndex] + " for " + noteName (note),
               [&] (SlotArray& s) { s[(size_t) note].speedIndex = speedIndex; });
}

void Loopo2Processor::setOutputForNotes (const NoteSet& notes, int bus)
{
    bus = juce::jlimit (0, kNumOutputBuses - 1, bus);
    editSlots ("Output " + outputBusName (bus) + " for " + describeNotes (notes), [&] (SlotArray& s)
    {
        for (int n = 0; n < kNumNotes; ++n)
            if (notes.test ((size_t) n) && s[(size_t) n].sample != nullptr)
                s[(size_t) n].outputBus = bus;
    });
}

void Loopo2Processor::setSpeedForNotes (const NoteSet& notes, int speedIndex)
{
    speedIndex = juce::jlimit (0, kNumSpeeds - 1, speedIndex);
    editSlots (juce::String ("Speed ") + kSpeedNames[speedIndex] + " for " + describeNotes (notes), [&] (SlotArray& s)
    {
        for (int n = 0; n < kNumNotes; ++n)
            if (notes.test ((size_t) n) && s[(size_t) n].sample != nullptr)
                s[(size_t) n].speedIndex = speedIndex;
    });
}

void Loopo2Processor::moveNotes (const NoteSet& notes, int delta, MoveMode mode)
{
    const auto verb = mode == MoveMode::copy ? "Copy " : mode == MoveMode::permute
                          ? (notes.count() == 1 ? "Swap " : "Shift ") : "Move ";
    editSlots (verb + describeNotes (notes), [&] (SlotArray& s) { s = applyMove (s, notes, delta, mode); });
}

void Loopo2Processor::pasteNotesFrom (const SlotArray& source, const NoteSet& notes, int delta)
{
    editSlots ("Copy " + describeNotes (notes) + " from another Loopo2",
               [&] (SlotArray& s) { s = pasteSlots (s, source, notes, delta); });
}

bool Loopo2Processor::undo()
{
    std::lock_guard<std::recursive_mutex> lock (undoLock);
    return undoManager.undo();
}

bool Loopo2Processor::redo()
{
    std::lock_guard<std::recursive_mutex> lock (undoLock);
    return undoManager.redo();
}

bool Loopo2Processor::canUndo() const
{
    std::lock_guard<std::recursive_mutex> lock (undoLock);
    return undoManager.canUndo();
}

bool Loopo2Processor::canRedo() const
{
    std::lock_guard<std::recursive_mutex> lock (undoLock);
    return undoManager.canRedo();
}

juce::String Loopo2Processor::getUndoDescription() const
{
    std::lock_guard<std::recursive_mutex> lock (undoLock);
    return undoManager.getUndoDescription();
}

juce::String Loopo2Processor::getRedoDescription() const
{
    std::lock_guard<std::recursive_mutex> lock (undoLock);
    return undoManager.getRedoDescription();
}

int Loopo2Processor::getNumUndoStepsForTesting() const
{
    std::lock_guard<std::recursive_mutex> lock (undoLock);
    return undoManager.getUndoDescriptions().size();
}

void Loopo2Processor::clearUndoHistory()
{
    {
        std::lock_guard<std::recursive_mutex> lock (undoLock);
        undoManager.clearUndoHistory();
    }
    sendChangeMessage();
}

//==============================================================================
juce::Array<juce::File> Loopo2Processor::getAudioFilesInFolder (const juce::File& folder)
{
    juce::Array<juce::File> files;
    for (const auto& entry : juce::RangedDirectoryIterator (folder, false, "*", juce::File::findFiles))
    {
        const auto f = entry.getFile();
        if (! f.getFileName().startsWithChar ('.') && isSupportedAudioFile (f))
            files.add (f);
    }

    // Byte-wise name order, like unix `sort` in the C locale (what the bank
    // tools in util/ use).
    std::sort (files.begin(), files.end(), [] (const juce::File& a, const juce::File& b)
    {
        return std::strcmp (a.getFileName().toRawUTF8(), b.getFileName().toRawUTF8()) < 0;
    });
    return files;
}

void Loopo2Processor::loadFileAsync (int note, const juce::File& file)
{
    loadFilesAsync (note, { file });
}

void Loopo2Processor::loadFilesAsync (int firstNote, const juce::Array<juce::File>& files,
                                      const juce::String& undoName)
{
    if (files.isEmpty())
        return;

    const auto name = undoName.isNotEmpty() ? undoName
                    : files.size() == 1     ? "Load " + files[0].getFileName() + " on " + noteName (firstNote)
                                            : "Load " + juce::String (files.size()) + " files";

    // One job for the whole batch, so it becomes one undo step.
    loader.addJob ([this, firstNote, files, name]
    {
        std::vector<std::pair<int, LoopSamplePtr>> loaded;
        juce::StringArray errors;
        juce::String skipped;

        int note = firstNote;
        for (const auto& file : files)
        {
            if (! juce::isPositiveAndBelow (note, kNumNotes))
            {
                skipped = "ran out of notes at " + file.getFileName();
                break;
            }
            if (files.size() > 1)
                setStatus ("Loading " + juce::String (note - firstNote + 1) + "/" + juce::String (files.size())
                           + ": " + file.getFileName());
            auto result = loadLoopFromFile (file);
            if (result.sample != nullptr)
                loaded.emplace_back (note, result.sample);
            else
                errors.add (result.error);
            ++note;
        }

        editSlots (name, [&] (SlotArray& s)
        {
            for (auto& [n, sample] : loaded)
                s[(size_t) n].sample = sample;
        });

        juce::String message;
        if (loaded.size() == 1 && files.size() == 1)
            message = "Loaded " + files[0].getFileName() + " on " + noteName (firstNote);
        else
            message = "Loaded " + juce::String ((int) loaded.size()) + " of " + juce::String (files.size()) + " files";
        if (skipped.isNotEmpty())
            message << "; " << skipped;
        if (! errors.isEmpty())
            message << (loaded.empty() && files.size() == 1 ? juce::String() : juce::String ("; ")) << errors.joinIntoString ("; ");
        if (loaded.empty() && files.size() == 1 && ! errors.isEmpty())
            message = errors[0];
        setStatus (message);
    });
}

void Loopo2Processor::loadFolderAsync (int firstNote, const juce::File& folder)
{
    const auto files = getAudioFilesInFolder (folder);
    if (files.isEmpty())
    {
        setStatus ("No audio files in " + folder.getFileName());
        return;
    }
    loadFilesAsync (firstNote, files, "Load folder " + folder.getFileName());
}

bool Loopo2Processor::isLoading() const
{
    return const_cast<juce::ThreadPool&> (loader).getNumJobs() > 0;
}

void Loopo2Processor::waitForLoads()
{
    while (isLoading())
        juce::Thread::sleep (2);
}

//==============================================================================
void Loopo2Processor::getStateInformation (juce::MemoryBlock& destData)
{
    state::Snapshot snap;
    snap.params = parameters.copyState();
    {
        std::lock_guard<std::mutex> lock (modelLock);
        snap.presetName = presetName;
        for (int note = 0; note < kNumNotes; ++note)
        {
            const auto& slot = slots[(size_t) note];
            if (slot.sample == nullptr)
                continue;
            state::LoopEntry e;
            e.note = note;
            e.output = slot.outputBus;
            e.speedIndex = slot.speedIndex;
            e.name = slot.sample->name;
            e.path = slot.sample->originalPath;
            e.flac = slot.sample->flacData;
            snap.loops.push_back (std::move (e));
        }
    }
    destData = state::serialize (snap);
}

std::optional<Loopo2Processor::DecodedState> Loopo2Processor::decodeState (const void* data, size_t size,
                                                                          juce::String& error) const
{
    const auto parsed = state::deserialize (data, size);
    if (! parsed.snapshot.has_value())
    {
        error = parsed.error;
        return std::nullopt;
    }

    const auto& snap = *parsed.snapshot;
    DecodedState decoded;
    decoded.params = snap.params;
    decoded.presetName = snap.presetName;
    decoded.problems = parsed.warnings;
    decoded.numLoops = (int) snap.loops.size();

    for (const auto& e : snap.loops)
    {
        auto result = loadLoopFromFlac (e.flac, e.name, e.path);
        if (result.sample == nullptr)
        {
            decoded.problems.add (result.error);
            continue;
        }
        auto& slot = decoded.slots[(size_t) e.note];
        slot.sample = result.sample;
        slot.outputBus = juce::jlimit (0, kNumOutputBuses - 1, e.output);
        slot.speedIndex = juce::jlimit (0, kNumSpeeds - 1, e.speedIndex);
    }
    return decoded;
}

void Loopo2Processor::applyDecodedParams (const DecodedState& decoded)
{
    if (decoded.params.isValid() && decoded.params.hasType (parameters.state.getType()))
        parameters.replaceState (decoded.params);
}

void Loopo2Processor::reportDecoded (const DecodedState& decoded)
{
    if (! decoded.problems.isEmpty())
        setStatus (juce::String (decoded.problems.size()) + " problem(s) loading state: "
                   + decoded.problems.joinIntoString ("; "));
    else
        setStatus ("Loaded " + juce::String (decoded.numLoops) + " loops");
}

void Loopo2Processor::setStateInformation (const void* data, int sizeInBytes)
{
    juce::String error;
    const auto decoded = decodeState (data, (size_t) juce::jmax (0, sizeInBytes), error);
    if (! decoded.has_value())
    {
        setStatus ("Couldn't load state: " + error);
        return;
    }

    // The host is restoring a whole state (project load, Logic's settings
    // menu): it starts a fresh undo history.
    applyDecodedParams (*decoded);
    {
        std::lock_guard<std::mutex> lock (modelLock);
        presetName = decoded->presetName;
    }
    replaceSlots (decoded->slots);
    clearUndoHistory();
    reportDecoded (*decoded);
}

//==============================================================================
juce::File Loopo2Processor::getDefaultPresetFolder()
{
    return juce::File::getSpecialLocation (juce::File::userMusicDirectory)
        .getChildFile ("MRT").getChildFile ("Loopo2").getChildFile ("Presets");
}

bool Loopo2Processor::savePreset (const juce::File& file)
{
    setPresetName (file.getFileNameWithoutExtension());
    juce::MemoryBlock data;
    getStateInformation (data);
    if (! file.getParentDirectory().createDirectory() || ! file.replaceWithData (data.getData(), data.getSize()))
    {
        setStatus ("Couldn't write " + file.getFullPathName());
        return false;
    }
    setStatus ("Saved preset " + file.getFileName());
    return true;
}

bool Loopo2Processor::loadPreset (const juce::File& file)
{
    juce::MemoryBlock data;
    if (! file.loadFileAsData (data))
    {
        setStatus ("Couldn't read " + file.getFullPathName());
        return false;
    }
    juce::String error;
    const auto decoded = decodeState (data.getData(), data.getSize(), error);
    if (! decoded.has_value())
    {
        setStatus (file.getFileName() + " is not a Loopo2 preset");
        return false;
    }

    // The loops are an undo step; the settings (speed, interpolation) and
    // the name just change.
    applyDecodedParams (*decoded);
    editSlots ("Load preset " + file.getFileNameWithoutExtension(),
               [&] (SlotArray& s) { s = decoded->slots; });
    setPresetName (decoded->presetName.isNotEmpty() ? decoded->presetName : file.getFileNameWithoutExtension());
    reportDecoded (*decoded);
    return true;
}

juce::String Loopo2Processor::getPresetName() const
{
    std::lock_guard<std::mutex> lock (modelLock);
    return presetName;
}

void Loopo2Processor::setPresetName (const juce::String& name)
{
    {
        std::lock_guard<std::mutex> lock (modelLock);
        if (presetName == name)
            return;
        presetName = name;
    }
    sendChangeMessage();
}

juce::String Loopo2Processor::getStatus() const
{
    std::lock_guard<std::mutex> lock (modelLock);
    return status;
}

void Loopo2Processor::setStatus (const juce::String& s)
{
    {
        std::lock_guard<std::mutex> lock (modelLock);
        status = s;
    }
    sendChangeMessage();
}

} // namespace loopo2

//==============================================================================
// Only the plugin wrapper needs this; console tools construct the processor
// directly.
#if JucePlugin_Build_AU || JucePlugin_Build_VST3 || JucePlugin_Build_Standalone
juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter()
{
    return new loopo2::Loopo2Processor();
}
#endif
