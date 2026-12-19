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

    const auto main = layouts.outputBuses.getReference (0);
    if (main != juce::AudioChannelSet::stereo() && main != juce::AudioChannelSet::mono())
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

void Loopo2Processor::setLoop (int note, LoopSamplePtr sample)
{
    if (! juce::isPositiveAndBelow (note, kNumNotes))
        return;
    {
        std::lock_guard<std::mutex> lock (modelLock);
        slots[(size_t) note].sample = std::move (sample);
        publishTable();
    }
    sendChangeMessage();
}

void Loopo2Processor::clearLoop (int note)
{
    setLoop (note, nullptr);
}

void Loopo2Processor::clearAllLoops()
{
    {
        std::lock_guard<std::mutex> lock (modelLock);
        for (auto& s : slots)
            s = {};
        publishTable();
    }
    sendChangeMessage();
}

void Loopo2Processor::setLoopOutput (int note, int bus)
{
    if (! juce::isPositiveAndBelow (note, kNumNotes))
        return;
    {
        std::lock_guard<std::mutex> lock (modelLock);
        slots[(size_t) note].outputBus = juce::jlimit (0, kNumOutputBuses - 1, bus);
        publishTable();
    }
    sendChangeMessage();
}

void Loopo2Processor::setLoopSpeed (int note, int speedIndex)
{
    if (! juce::isPositiveAndBelow (note, kNumNotes))
        return;
    {
        std::lock_guard<std::mutex> lock (modelLock);
        slots[(size_t) note].speedIndex = juce::jlimit (0, kNumSpeeds - 1, speedIndex);
        publishTable();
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

void Loopo2Processor::loadFilesAsync (int firstNote, const juce::Array<juce::File>& files)
{
    int note = firstNote;
    for (const auto& file : files)
    {
        if (! juce::isPositiveAndBelow (note, kNumNotes))
        {
            setStatus ("Ran out of notes; skipped " + file.getFileName() + " and later files");
            break;
        }

        loader.addJob ([this, note, file]
        {
            auto result = loadLoopFromFile (file);
            if (result.sample != nullptr)
            {
                setLoop (note, result.sample);
                setStatus ("Loaded " + file.getFileName() + " on "
                           + juce::MidiMessage::getMidiNoteName (note, true, true, 3));
            }
            else
            {
                setStatus (result.error);
            }
        });
        ++note;
    }
}

void Loopo2Processor::loadFolderAsync (int firstNote, const juce::File& folder)
{
    const auto files = getAudioFilesInFolder (folder);
    if (files.isEmpty())
    {
        setStatus ("No audio files in " + folder.getFileName());
        return;
    }
    loadFilesAsync (firstNote, files);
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

void Loopo2Processor::setStateInformation (const void* data, int sizeInBytes)
{
    const auto parsed = state::deserialize (data, (size_t) juce::jmax (0, sizeInBytes));
    if (! parsed.snapshot.has_value())
    {
        setStatus ("Couldn't load state: " + parsed.error);
        return;
    }

    const auto& snap = *parsed.snapshot;

    // Decode outside the lock; this is the slow part.
    std::array<LoopSlot, kNumNotes> newSlots {};
    juce::StringArray problems (parsed.warnings);
    for (const auto& e : snap.loops)
    {
        auto result = loadLoopFromFlac (e.flac, e.name, e.path);
        if (result.sample == nullptr)
        {
            problems.add (result.error);
            continue;
        }
        auto& slot = newSlots[(size_t) e.note];
        slot.sample = result.sample;
        slot.outputBus = juce::jlimit (0, kNumOutputBuses - 1, e.output);
        slot.speedIndex = juce::jlimit (0, kNumSpeeds - 1, e.speedIndex);
    }

    if (snap.params.isValid() && snap.params.hasType (parameters.state.getType()))
        parameters.replaceState (snap.params);

    {
        std::lock_guard<std::mutex> lock (modelLock);
        slots = newSlots;
        presetName = snap.presetName;
        publishTable();
    }

    if (! problems.isEmpty())
        setStatus (juce::String (problems.size()) + " problem(s) loading state: " + problems.joinIntoString ("; "));
    else
        setStatus ("Loaded " + juce::String ((int) snap.loops.size()) + " loops");

    sendChangeMessage();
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
    if (! state::deserialize (data.getData(), data.getSize()).snapshot.has_value())
    {
        setStatus (file.getFileName() + " is not a Loopo2 preset");
        return false;
    }
    setStateInformation (data.getData(), (int) data.getSize());
    if (getPresetName().isEmpty())
        setPresetName (file.getFileNameWithoutExtension());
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
