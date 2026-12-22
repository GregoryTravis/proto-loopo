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
    layout.add (std::make_unique<juce::AudioParameterInt> (
        juce::ParameterID { kEditCountParamId, 1 }, "Edit Count (internal)", 0, kEditCountWrap, 0,
        juce::AudioParameterIntAttributes().withAutomatable (false)));
    return layout;
}

juce::AudioProcessor::BusesProperties Loopo2Processor::createBuses()
{
    // Main stereo out plus 15 more stereo outs, off unless the host enables
    // them (Logic: "Multi Output (15xStereo)").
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
    editCountParam = parameters.getParameter (kEditCountParamId);
    parameters.getParameter (kGlobalSpeedParamId)->addListener (&gestureRecorder);
    parameters.getParameter (kLinearInterpolationParamId)->addListener (&gestureRecorder);
    diagnostics.setInstanceDescription (getName() + ", "
                                        + juce::AudioProcessor::getWrapperTypeDescription (wrapperType));
    diagnostics.addEvent ("created");
    // For tests and tools that host the plugin and can't press the editor's
    // Log button: start logging straight away, into this folder.
    if (const auto dir = juce::SystemStats::getEnvironmentVariable ("LOOPO2_DIAG_LOG_DIR", {}); dir.isNotEmpty())
    {
        diagnostics.setFolderForTesting (juce::File (dir));
        diagnostics.setLogging (true);
    }
    std::lock_guard<std::mutex> lock (modelLock);
    publishTable();
}

Loopo2Processor::~Loopo2Processor()
{
    parameters.getParameter (kGlobalSpeedParamId)->removeListener (&gestureRecorder);
    parameters.getParameter (kLinearInterpolationParamId)->removeListener (&gestureRecorder);
    cancelPendingUpdate();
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

    // Every output is mono or stereo (a mono bus gets the loops mixed to
    // mono); main can't be off. Logic offers its Mono and NxMono variants
    // whatever we accept, and with stereo-only outputs a Mono track was silent.
    auto monoOrStereo = [] (const juce::AudioChannelSet& set)
    {
        return set == juce::AudioChannelSet::mono() || set == juce::AudioChannelSet::stereo();
    };
    if (! monoOrStereo (layouts.outputBuses.getReference (0)))
        return false;

    for (int i = 1; i < layouts.outputBuses.size(); ++i)
    {
        const auto& bus = layouts.outputBuses.getReference (i);
        if (! bus.isDisabled() && ! monoOrStereo (bus))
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
        return "all " + juce::String (kNumOutputBuses) + " (Main, 3-4 ... " + outputBusName (kNumOutputBuses - 1) + ")";
    return names.joinIntoString (", ");
}

void Loopo2Processor::prepareToPlay (double sampleRate, int samplesPerBlock)
{
    engine.prepare (sampleRate);
    guiKeys.reset();
    currentSampleRate = sampleRate > 0.0 ? sampleRate : 44100.0;
    loadMeasurer.reset (currentSampleRate, juce::jmax (1, samplesPerBlock));
    wasPlaying = false;
    diagnostics.setSampleRate (currentSampleRate);
    diagnostics.addEvent ("prepareToPlay: " + juce::String (sampleRate, 0) + " Hz, max block "
                          + juce::String (samplesPerBlock) + ", " + juce::String (getTotalNumOutputChannels())
                          + " output channels" + (isNonRealtime() ? ", offline" : ""));
}

void Loopo2Processor::updateTrackProperties (const TrackProperties& properties)
{
    diagnostics.setTrackName (properties.name.value_or (juce::String()));
}

void Loopo2Processor::processorLayoutsChanged()
{
    diagnostics.addEvent ("bus layout: " + juce::String (getTotalNumOutputChannels()) + " output channels; "
                          + describeOutputs ([this]
                            {
                                juce::uint32 m = 0;
                                for (int bus = 0; bus < juce::jmin (kNumOutputBuses, getBusCount (false)); ++bus)
                                    if (auto* b = getBus (false, bus); b != nullptr && b->isEnabled())
                                        m |= 1u << bus;
                                return m;
                            }()));
}

Loopo2Processor::AudioStats Loopo2Processor::takeAudioStats()
{
    AudioStats s;
    s.averageLoadPercent = loadMeasurer.getLoadAsPercentage();
    s.peakLoadPercent = 100.0 * (double) peakLoad.exchange (0.0f, std::memory_order_relaxed);
    s.peakLoadEverPercent = 100.0 * (double) peakLoadEver.load (std::memory_order_relaxed);
    s.overBudgetBlocks = loadMeasurer.getXRunCount();
    s.lastBlockSize = lastBlockSize.load (std::memory_order_relaxed);
    s.positionJumps = positionJumps.load (std::memory_order_relaxed);
    s.stalePositions = stalePositions.load (std::memory_order_relaxed);
    s.positionErrorSamples = (double) lastPositionError.load (std::memory_order_relaxed);
    s.worstPositionErrorSamples = (double) worstPositionError.load (std::memory_order_relaxed);
    s.unevenBlocks = unevenBlocks.load (std::memory_order_relaxed);
    s.hostOffsetSamples = (double) lastHostOffset.load (std::memory_order_relaxed);
    s.worstHostOffsetSamples = (double) worstHostOffset.load (std::memory_order_relaxed);
    s.resyncs = resyncs.load (std::memory_order_relaxed);
    if (const auto v1 = v1Offset.load (std::memory_order_relaxed); ! std::isnan (v1))
        s.v1OffsetSamples = (double) v1;
    return s;
}

double Loopo2Processor::v1LoopOffsetSamples (juce::int64 timeInSamples, double ppq, double bpm, double sampleRate) noexcept
{
    // As v1 does it, including its whole-sample loop length.
    const double exactLoop = 4.0 * 60.0 / bpm * sampleRate;
    if (! std::isfinite (exactLoop) || exactLoop < 1.0 || exactLoop > 1.0e12)
        return 0.0;
    const auto v1Loop = (juce::int64) exactLoop;
    const double v1Phase = (double) (timeInSamples % v1Loop) / (double) v1Loop;
    const double difference = v1Phase - ppq / 4.0;
    return (difference - std::round (difference)) * exactLoop;
}

void Loopo2Processor::releaseResources()
{
    diagnostics.addEvent ("releaseResources");
    collectGarbage();
}

void Loopo2Processor::reset()
{
    // The AU wrapper calls this for AudioUnitReset. May be the audio thread,
    // so only count it; the next block's log line carries the count.
    hostResets.fetch_add (1, std::memory_order_relaxed);
}

void Loopo2Processor::processBlockBypassed (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi)
{
    bypassedBlocks.fetch_add (1, std::memory_order_relaxed);
    AudioProcessor::processBlockBypassed (buffer, midi);
}

void Loopo2Processor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi)
{
    juce::ScopedNoDenormals noDenormals;
    const int numSamples = buffer.getNumSamples();
    const auto startTicks = juce::Time::getHighResolutionTicks();
    juce::AudioProcessLoadMeasurer::ScopedTimer loadTimer (loadMeasurer, numSamples);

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
    guiKeys.addEventsTo (midi);
    const int midiEvents = midi.getNumEvents();
    int noteOns = 0, noteOffs = 0;
    for (const auto metadata : midi)
    {
        const auto m = metadata.getMessage();
        noteOns += m.isNoteOn() ? 1 : 0;
        noteOffs += m.isNoteOff() ? 1 : 0;
    }
    const int staleBefore = engine.getTransport().getStalePositionCount();
    bool jumped = false;
    bool hasPositionError = false;
    float positionErrorSamples = 0.0f;
    std::optional<juce::uint64> hostTimeNs;

    TransportInfo transport;
    if (auto* playHead = getPlayHead())
    {
        if (const auto pos = playHead->getPosition())
        {
            transport.isPlaying = pos->getIsPlaying();
            if (const auto ppq = pos->getPpqPosition())     transport.ppqPosition = *ppq;
            if (const auto t = pos->getTimeInSamples())     transport.timeInSamples = *t;
            if (const auto bpm = pos->getBpm())             transport.bpm = *bpm;
            if (const auto ht = pos->getHostTimeNs())       hostTimeNs = *ht;
        }
    }

    // Diagnostics: is the host's position where the last block ended? A big
    // difference is a jump (normal for cycle and locates); a small one every
    // block would be heard as distortion.
    if (transport.isPlaying && transport.ppqPosition.has_value())
    {
        const double bpmNow = transport.bpm.value_or (120.0);
        const double beatsPerSample = bpmNow / 60.0 / currentSampleRate;
        if (wasPlaying)
        {
            const double errorBeats = *transport.ppqPosition - expectedPpq;
            jumped = std::abs (errorBeats) > 0.01;
            hasPositionError = true;
            positionErrorSamples = (float) juce::jlimit (-1.0e9, 1.0e9, beatsPerSample > 0.0 ? errorBeats / beatsPerSample : 0.0);
        }
        expectedPpq = *transport.ppqPosition + (double) numSamples * beatsPerSample;
        wasPlaying = true;
    }
    else
    {
        wasPlaying = false;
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
    stalePositions.store (engine.getTransport().getStalePositionCount(), std::memory_order_relaxed);
    const bool wasStale = engine.getTransport().getStalePositionCount() != staleBefore;
    if (wasStale)
        jumped = false;     // a repeated position isn't a jump; it's counted as "stuck playhead"
    if (jumped)
        positionJumps.fetch_add (1, std::memory_order_relaxed);

    const float hostOffsetSamples = (float) juce::jlimit (-1.0e9, 1.0e9, engine.getTransport().getHostOffsetBeats()
                                                                       / engine.getTransport().getBeatsPerSample());
    if (engine.getTransport().countedWithHost())
    {
        lastHostOffset.store (hostOffsetSamples, std::memory_order_relaxed);
        if (std::abs (hostOffsetSamples) > worstHostOffset.load (std::memory_order_relaxed))
            worstHostOffset.store (std::abs (hostOffsetSamples), std::memory_order_relaxed);
    }
    resyncs.store (engine.getTransport().getResyncCount(), std::memory_order_relaxed);

    if (hasPositionError && ! jumped && ! wasStale)
    {
        const float size = std::abs (positionErrorSamples);
        lastPositionError.store (positionErrorSamples, std::memory_order_relaxed);
        if (size > worstPositionError.load (std::memory_order_relaxed))   // only the audio thread writes these
            worstPositionError.store (size, std::memory_order_relaxed);
        if (size > (float) kUnevenSamples)
            unevenBlocks.fetch_add (1, std::memory_order_relaxed);
    }
    if (transport.isPlaying && transport.ppqPosition.has_value() && transport.timeInSamples.has_value() && transport.bpm.has_value())
        v1Offset.store ((float) v1LoopOffsetSamples (*transport.timeInSamples, *transport.ppqPosition, *transport.bpm, currentSampleRate),
                        std::memory_order_relaxed);

    midi.clear();

    lastBlockSize.store (numSamples, std::memory_order_relaxed);
    double seconds = 0.0;
    if (numSamples > 0)
    {
        seconds = juce::Time::highResolutionTicksToSeconds (juce::Time::getHighResolutionTicks() - startTicks);
        const auto load = (float) (seconds * currentSampleRate / (double) numSamples);
        auto prev = peakLoad.load (std::memory_order_relaxed);
        while (load > prev && ! peakLoad.compare_exchange_weak (prev, load, std::memory_order_relaxed)) {}
        if (load > peakLoadEver.load (std::memory_order_relaxed))   // only the audio thread writes it
            peakLoadEver.store (load, std::memory_order_relaxed);
    }

    if constexpr (kDiagnosticsCompiledIn)
    {
        DiagnosticLog::Block rec;
        rec.startTicks = startTicks;
        rec.durationMicros = (float) (seconds * 1.0e6);
        rec.numSamples = numSamples;
        rec.thread = DiagnosticLog::currentThreadTag();
        rec.ppq = transport.ppqPosition.value_or (0.0);
        rec.timeInSamples = transport.timeInSamples.value_or (0);
        rec.bpm = (float) transport.bpm.value_or (0.0);
        float peak = 0.0f;
        for (int ch = 0; ch < buffer.getNumChannels(); ++ch)
            peak = juce::jmax (peak, buffer.getMagnitude (ch, 0, numSamples));
        rec.peak = peak;
        rec.midiEvents = (std::uint16_t) juce::jlimit (0, 65535, midiEvents);
        rec.notesSounding = (std::uint16_t) engine.getNumSounding();
        rec.flags = (std::uint8_t) ((transport.isPlaying ? DiagnosticLog::playing : 0)
                                    | (transport.ppqPosition.has_value() ? DiagnosticLog::hasPpq : 0)
                                    | (wasStale ? DiagnosticLog::stale : 0)
                                    | (jumped ? DiagnosticLog::jump : 0)
                                    | (engine.getTransport().usedHostPosition() ? 0 : DiagnosticLog::freeRun)
                                    | (engine.getTransport().countedWithHost() ? DiagnosticLog::counted : 0)
                                    | (hostTimeNs.has_value() ? DiagnosticLog::hasHostTime : 0));
        rec.noteOns = (std::uint8_t) juce::jmin (255, noteOns);
        rec.noteOffs = (std::uint8_t) juce::jmin (255, noteOffs);
        rec.resets = (std::uint8_t) juce::jmin (255, hostResets.exchange (0, std::memory_order_relaxed));
        rec.bypassedBlocks = (std::uint8_t) juce::jmin (255, bypassedBlocks.exchange (0, std::memory_order_relaxed));
        rec.hasPositionError = hasPositionError;
        rec.positionErrorSamples = positionErrorSamples;
        rec.engineBeat = engine.getTransport().getBlockStartBeat();
        rec.hostOffsetSamples = hostOffsetSamples;
        rec.hostTimeNs = (std::int64_t) hostTimeNs.value_or (0);
        diagnostics.recordBlock (rec);
    }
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
    int numLoops = 0;
    for (const auto& s : slots)
        numLoops += s.sample != nullptr ? 1 : 0;
    diagnostics.addEvent ("loops changed: " + juce::String (numLoops) + " loops");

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

void Loopo2Processor::replaceSlots (const SlotArray& newSlots, bool fromUserEdit)
{
    {
        std::lock_guard<std::mutex> lock (modelLock);
        slots = newSlots;
        publishTable();
    }
    sendChangeMessage();
    if (fromUserEdit)
        notifyHostStateChanged();
}

void Loopo2Processor::notifyHostStateChanged()
{
    // Loops aren't parameters, so without this the host doesn't know the
    // project changed (Logic didn't ask to save after a remap). JUCE's AU
    // wrapper turns it into a ClassInfo change notification (async if not
    // on the message thread); VST3 into setDirty.
    updateHostDisplay (ChangeDetails().withNonParameterStateChanged (true));

    // Logic ignores that notice, so also change a hidden parameter, which it
    // does notice. Hosts get parameter changes from the message thread.
    if (juce::MessageManager::existsAndIsCurrentThread())
        bumpEditCount();
    else
        triggerAsyncUpdate();
}

void Loopo2Processor::handleAsyncUpdate()
{
    bumpEditCount();
}

void Loopo2Processor::bumpEditCount()
{
    const int next = ((int) std::lround (editCountParam->convertFrom0to1 (editCountParam->getValue())) + 1) % (kEditCountWrap + 1);
    editCountParam->beginChangeGesture();
    editCountParam->setValueNotifyingHost (editCountParam->convertTo0to1 ((float) next));
    editCountParam->endChangeGesture();
}

//==============================================================================
class Loopo2Processor::ParameterAction : public juce::UndoableAction
{
public:
    ParameterAction (Loopo2Processor& p, juce::AudioProcessorParameter& param, float from, float to)
        : processor (p), parameter (param), before (from), after (to) {}

    bool perform() override        { apply (after); return true; }
    bool undo() override           { apply (before); return true; }
    int getSizeInUnits() override  { return 1; }

private:
    void apply (float value)
    {
        if (juce::exactlyEqual (parameter.getValue(), value))
            return;
        processor.applyingParameterUndo = true;
        parameter.beginChangeGesture();
        parameter.setValueNotifyingHost (value);
        parameter.endChangeGesture();
        processor.applyingParameterUndo = false;
    }

    Loopo2Processor& processor;
    juce::AudioProcessorParameter& parameter;
    float before, after;
};

void Loopo2Processor::GestureRecorder::parameterGestureChanged (int parameterIndex, bool starting)
{
    if (owner.applyingParameterUndo)
        return;
    auto* param = owner.getParameters().getParameter (
        juce::String (parameterIndex == owner.getParameters().getParameter (kGlobalSpeedParamId)->getParameterIndex()
                          ? kGlobalSpeedParamId : kLinearInterpolationParamId));
    if (param == nullptr)
        return;

    if (starting)
    {
        valueAtGestureStart[parameterIndex] = param->getValue();
        return;
    }

    const auto it = valueAtGestureStart.find (parameterIndex);
    if (it == valueAtGestureStart.end())
        return;
    const float from = it->second, to = param->getValue();
    valueAtGestureStart.erase (it);
    if (juce::exactlyEqual (from, to))
        return;

    std::lock_guard<std::recursive_mutex> lock (owner.undoLock);
    owner.undoManager.beginNewTransaction (param->getName (64) + " " + param->getCurrentValueAsText());
    owner.undoManager.perform (new ParameterAction (owner, *param, from, to));   // already applied: no-op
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
    SlotsAction (Loopo2Processor& p, SlotArray b, SlotArray a, OptionalHint h)
        : processor (p), before (std::move (b)), after (std::move (a)), hint (std::move (h)),
          units (1 + (int) (uniqueAudioBytes (before, after) / (1024 * 1024))) {}

    bool perform() override
    {
        if (hint.has_value()) processor.setSelectionToRestore (hint->after);
        processor.replaceSlots (after);
        return true;
    }

    bool undo() override
    {
        if (hint.has_value()) processor.setSelectionToRestore (hint->before);
        processor.replaceSlots (before);
        return true;
    }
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
    OptionalHint hint;
    const int units;
};

void Loopo2Processor::setSelectionToRestore (const NoteSet& notes)
{
    std::lock_guard<std::mutex> lock (modelLock);
    selectionToRestore = notes;
}

std::optional<NoteSet> Loopo2Processor::takeSelectionToRestore()
{
    std::lock_guard<std::mutex> lock (modelLock);
    return std::exchange (selectionToRestore, std::nullopt);
}

bool Loopo2Processor::editSlots (const juce::String& name, const std::function<void (SlotArray&)>& edit,
                                 OptionalHint hint)
{
    std::lock_guard<std::recursive_mutex> lock (undoLock);
    const auto before = getSlots();
    auto after = before;
    edit (after);
    if (sameSlots (before, after))
        return false;

    undoManager.beginNewTransaction (name);
    undoManager.perform (new SlotsAction (*this, before, after, std::move (hint)));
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

void Loopo2Processor::clearNotes (const NoteSet& notes, OptionalHint hint)
{
    editSlots ("Clear " + describeNotes (notes), [&] (SlotArray& s)
    {
        for (int n = 0; n < kNumNotes; ++n)
            if (notes.test ((size_t) n))
                s[(size_t) n].sample = nullptr;
    }, std::move (hint));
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

void Loopo2Processor::setOutputForNotes (const NoteSet& notes, int bus, OptionalHint hint)
{
    bus = juce::jlimit (0, kNumOutputBuses - 1, bus);
    editSlots ("Output " + outputBusName (bus) + " for " + describeNotes (notes), [&] (SlotArray& s)
    {
        for (int n = 0; n < kNumNotes; ++n)
            if (notes.test ((size_t) n) && s[(size_t) n].sample != nullptr)
                s[(size_t) n].outputBus = bus;
    }, std::move (hint));
}

void Loopo2Processor::setSpeedForNotes (const NoteSet& notes, int speedIndex, OptionalHint hint)
{
    speedIndex = juce::jlimit (0, kNumSpeeds - 1, speedIndex);
    editSlots (juce::String ("Speed ") + kSpeedNames[speedIndex] + " for " + describeNotes (notes), [&] (SlotArray& s)
    {
        for (int n = 0; n < kNumNotes; ++n)
            if (notes.test ((size_t) n) && s[(size_t) n].sample != nullptr)
                s[(size_t) n].speedIndex = speedIndex;
    }, std::move (hint));
}

void Loopo2Processor::moveNotes (const NoteSet& notes, int delta, MoveMode mode, OptionalHint hint)
{
    const auto verb = mode == MoveMode::copy ? "Copy " : mode == MoveMode::permute
                          ? (notes.count() == 1 ? "Swap " : "Shift ") : "Move ";
    editSlots (verb + describeNotes (notes), [&] (SlotArray& s) { s = applyMove (s, notes, delta, mode); },
               std::move (hint));
}

void Loopo2Processor::pasteNotesFrom (const SlotArray& source, const NoteSet& notes, int delta, OptionalHint hint)
{
    editSlots ("Copy " + describeNotes (notes) + " from another Loopo2",
               [&] (SlotArray& s) { s = pasteSlots (s, source, notes, delta); }, std::move (hint));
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
    const auto t0 = juce::Time::getHighResolutionTicks();
    state::Snapshot snap;
    snap.params = parameters.copyState();
    // The edit counter is only a signal to the host; don't save it, so a
    // state saves to the same bytes however many edits came before.
    for (auto child : snap.params)
        if (child.getProperty ("id").toString() == kEditCountParamId)
            child.setProperty ("value", 0, nullptr);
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
    diagnostics.addEvent ("getStateInformation (host saving): " + juce::String ((double) destData.getSize() / 1048576.0, 1)
                          + " MB, " + juce::String (1000.0 * juce::Time::highResolutionTicksToSeconds (juce::Time::getHighResolutionTicks() - t0), 1)
                          + " ms");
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
    if (! (decoded.params.isValid() && decoded.params.hasType (parameters.state.getType())))
        return;

    // The edit counter keeps its current value: restoring it would tell the
    // host a parameter changed, and a project could look modified just by
    // opening it.
    auto params = decoded.params.createCopy();
    const auto current = editCountParam->convertFrom0to1 (editCountParam->getValue());
    for (auto child : params)
        if (child.getProperty ("id").toString() == kEditCountParamId)
            child.setProperty ("value", current, nullptr);
    parameters.replaceState (params);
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
    const auto t0 = juce::Time::getHighResolutionTicks();
    const juce::ScopeGuard logIt { [&]
    {
        diagnostics.addEvent ("setStateInformation (host restoring): " + juce::String ((double) sizeInBytes / 1048576.0, 1)
                              + " MB, " + juce::String (1000.0 * juce::Time::highResolutionTicksToSeconds (juce::Time::getHighResolutionTicks() - t0), 1)
                              + " ms; " + getStatus());
    } };
    juce::String error;
    const auto decoded = decodeState (data, (size_t) juce::jmax (0, sizeInBytes), error);
    if (! decoded.has_value())
    {
        setStatus ("Couldn't load state: " + error);
        return;
    }

    // The host is restoring a whole state (project load, Logic's settings
    // menu): it starts a fresh undo history.
    // (The parameters stay outside undoLock: JUCE calls parameter listeners
    // with its own lock held, and ours take undoLock.)
    applyDecodedParams (*decoded);
    {
        // One step: an edit or undo on another thread (a file finishing
        // loading, say) lands before or after both, never in between, where
        // it would change the new loops and then lose its undo step.
        std::lock_guard<std::recursive_mutex> undoGuard (undoLock);
        {
            std::lock_guard<std::mutex> lock (modelLock);
            presetName = decoded->presetName;
        }
        replaceSlots (decoded->slots, false);
        clearUndoHistory();
    }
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
    notifyHostStateChanged();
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
