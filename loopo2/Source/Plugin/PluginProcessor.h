#pragma once

#include "Diagnostics.h"
#include "GuiKeys.h"
#include "Engine/LoopEngine.h"
#include "Engine/SlotEdits.h"
#include "Plugin/PluginState.h"

#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_audio_utils/juce_audio_utils.h>
#include <functional>
#include <limits>
#include <map>
#include <mutex>
#include <optional>

namespace loopo2
{

// Loopo2's AudioProcessor.
//
// Threads:
// - The audio thread only reads an immutable LoopTable snapshot and the
//   global speed parameter.
// - Everything else (GUI, host state calls, the loader thread) edits the
//   slot model under `modelLock` and then publishes a fresh LoopTable.
//   Publishing is lock-free for the audio thread; old tables are freed on
//   the publishing thread, never on the audio thread.
// - Every slot edit is one step in the plugin's own undo history (a
//   juce::UndoManager guarded by `undoLock`, so the loader thread can add
//   steps too). Steps keep the decoded audio, so redo never needs the file.
//   Logic's own undo doesn't see these edits.
class Loopo2Processor : public juce::AudioProcessor,
                        public juce::ChangeBroadcaster,
                        private juce::AsyncUpdater
{
public:
    static constexpr const char* kGlobalSpeedParamId = "globalSpeed";
    // Advanced: linear instead of cubic interpolation (v1 was linear). Saved
    // with the state; not automatable.
    static constexpr const char* kLinearInterpolationParamId = "linearInterpolation";
    // Hidden, not automatable: bumped after every user edit so the host sees
    // a parameter change and marks the project modified. Logic ignores the
    // "state changed" notice, so without this it didn't ask to save.
    static constexpr const char* kEditCountParamId = "editCount";
    static constexpr int kEditCountWrap = 1000;
    static constexpr const char* kPresetExtension = ".loopo2";
    static constexpr int kDefaultFirstNote = 48;   // where a folder starts (same as v1)

    Loopo2Processor();
    ~Loopo2Processor() override;

    //==========================================================================
    // AudioProcessor
   #ifdef JucePlugin_Name
    const juce::String getName() const override              { return JucePlugin_Name; }   // Loopo2 or Loopo2Dev
   #else
    const juce::String getName() const override              { return "Loopo2"; }
   #endif
    bool acceptsMidi() const override                         { return true; }
    bool producesMidi() const override                        { return false; }
    bool isMidiEffect() const override                        { return false; }
    double getTailLengthSeconds() const override              { return LoopEngine::kReleaseSeconds; }
    int getNumPrograms() override                             { return 1; }
    int getCurrentProgram() override                          { return 0; }
    void setCurrentProgram (int) override                     {}
    const juce::String getProgramName (int) override          { return getPresetName(); }
    void changeProgramName (int, const juce::String& n) override { setPresetName (n); }

    bool isBusesLayoutSupported (const BusesLayout&) const override;
    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override;
    void processBlock (juce::AudioBuffer<float>&, juce::MidiBuffer&) override;
    using AudioProcessor::processBlock;
    // Neither changes what Loopo2 does (the default behaviour is kept); they
    // are only counted for the diagnostic log.
    void processBlockBypassed (juce::AudioBuffer<float>&, juce::MidiBuffer&) override;
    void reset() override;

    bool hasEditor() const override                           { return true; }
    juce::AudioProcessorEditor* createEditor() override;

    void getStateInformation (juce::MemoryBlock& destData) override;
    void setStateInformation (const void* data, int sizeInBytes) override;
    void updateTrackProperties (const TrackProperties&) override;
    void processorLayoutsChanged() override;

    // Glitch diagnostics: per-block history, written to a file on request
    // (editor: Advanced > Log). See Diagnostics.h.
    DiagnosticLog& getDiagnostics() noexcept                  { return diagnostics; }

    //==========================================================================
    // Loop slots. Safe from any non-audio thread. Each call that changes
    // something is one undo step.
    LoopSlot getSlot (int note) const;
    SlotArray getSlots() const;
    void setLoop (int note, LoopSamplePtr sample);
    void clearLoop (int note);
    void setLoopOutput (int note, int bus);
    void setLoopSpeed (int note, int speedIndex);
    void clearAllLoops();
    // The editor's selection before and after an edit. Undo restores
    // `before`, redo restores `after` (see takeSelectionToRestore).
    struct SelectionHint
    {
        NoteSet before, after;
    };
    using OptionalHint = std::optional<SelectionHint>;

    void clearNotes (const NoteSet&, OptionalHint = {});
    void setOutputForNotes (const NoteSet&, int bus, OptionalHint = {});        // only notes with a loop
    void setSpeedForNotes (const NoteSet&, int speedIndex, OptionalHint = {});  // only notes with a loop
    void moveNotes (const NoteSet&, int delta, MoveMode, OptionalHint = {});
    void pasteNotesFrom (const SlotArray& source, const NoteSet&, int delta, OptionalHint = {});   // from another instance

    // Any edit of the slots as one undo step called `name`. Returns false
    // (and records nothing) if the edit changed nothing.
    bool editSlots (const juce::String& name, const std::function<void (SlotArray&)>& edit,
                    OptionalHint = {});

    // After an undo or redo of a step that carried a selection: the
    // selection to show now (once; the editor takes it).
    std::optional<NoteSet> takeSelectionToRestore();

    // The plugin's undo history. Call from the message thread.
    bool undo();
    bool redo();
    bool canUndo() const;
    bool canRedo() const;
    juce::String getUndoDescription() const;
    juce::String getRedoDescription() const;
    void clearUndoHistory();

    // Decodes on a background thread, then assigns. Folder: files sorted by
    // name (byte order, like `sort`), assigned to consecutive notes.
    void loadFileAsync (int note, const juce::File& file);
    // One undo step per call, added when the files have been decoded.
    void loadFilesAsync (int firstNote, const juce::Array<juce::File>& files,
                         const juce::String& undoName = {});
    void loadFolderAsync (int firstNote, const juce::File& folder);
    bool isLoading() const;
    void waitForLoads();   // blocks until queued loads finish (tests/CLI)

    // Presets: same bytes as the plugin state. Loading a preset is an undo
    // step (its loops); the host restoring state clears the history.
    bool savePreset (const juce::File& file);
    bool loadPreset (const juce::File& file);
    static juce::File getDefaultPresetFolder();
    juce::String getPresetName() const;
    void setPresetName (const juce::String& name);

    // A one-line message for the GUI (last load result / error).
    juce::String getStatus() const;

    // Audio files in a folder, in the order a folder load assigns them.
    static juce::Array<juce::File> getAudioFilesInFolder (const juce::File& folder);

    juce::AudioProcessorValueTreeState& getParameters() noexcept  { return parameters; }
    GuiKeys& getGuiKeys() noexcept                                { return guiKeys; }
    const LoopEngine& getEngine() const noexcept                  { return engine; }

    // What the host actually gives us, as seen by the audio thread (for the
    // Advanced panel's readout). Bit n of the mask = output bus n was enabled
    // with at least one channel in the last block. Both are 0 until the first
    // block.
    juce::uint32 getActiveOutputMask() const noexcept  { return activeOutputMask.load (std::memory_order_relaxed); }
    int getLastBlockChannels() const noexcept          { return lastBlockChannels.load (std::memory_order_relaxed); }

    // e.g. "Main, 3-4, 5-6" or "all 15 (Main, 3-4 ... 29-30)".
    static juce::String describeOutputs (juce::uint32 mask);

    // Diagnostics for the Advanced panel (glitch hunting). Load = time spent
    // in processBlock / the block's duration.
    struct AudioStats
    {
        double averageLoadPercent = 0.0;   // smoothed (JUCE's measurer)
        double peakLoadPercent = 0.0;      // since the last call
        double peakLoadEverPercent = 0.0;  // since the plugin was created
        int overBudgetBlocks = 0;          // blocks that took longer than their duration
        int lastBlockSize = 0;
        int positionJumps = 0;             // playing, and the host's position wasn't where the last block ended
        int stalePositions = 0;            // playing, and the host repeated the last block's position
        // The host's beat position checked against the sample count, while
        // playing. Jumps and repeated positions aren't included.
        double positionErrorSamples = 0.0;       // last block: ppq minus where the previous block ended
        double worstPositionErrorSamples = 0.0;  // largest (absolute) since the plugin was created
        int unevenBlocks = 0;                    // blocks off by more than kUnevenSamples
        // Loopo2 counts samples and snaps only when the host is more than a
        // few samples away (TransportTracker).
        double hostOffsetSamples = 0.0;          // host minus Loopo2, last counted block
        double worstHostOffsetSamples = 0.0;     // largest (absolute) since created
        int resyncs = 0;                         // snaps while already playing along
        // Where v1 would be in a 4-beat loop (from the host's sample time and
        // tempo), minus where the beat position is. Empty until known.
        std::optional<double> v1OffsetSamples;
    };
    AudioStats takeAudioStats();   // message thread; resets the peak
    // Logic rounds its beat position to 1/15360 beat (1.4 samples at 120
    // bpm), so smaller steps are normal there.
    static constexpr double kUnevenSamples = 2.0;

    // v1's loop position minus v2's, in samples, the short way round the loop.
    static double v1LoopOffsetSamples (juce::int64 timeInSamples, double ppq, double bpm, double sampleRate) noexcept;

private:
    static juce::AudioProcessorValueTreeState::ParameterLayout createParameterLayout();
    static BusesProperties createBuses();

    void publishTable();          // call with modelLock held
    // `fromUserEdit`: tell the host the state changed (so Logic asks to save).
    // False when the host itself is restoring state.
    void replaceSlots (const SlotArray&, bool fromUserEdit = true);
    void notifyHostStateChanged();

    // Global speed and linear interpolation: a GUI change (a gesture) becomes
    // a step in Loopo2's undo history. Host automation has no gestures, so
    // it isn't recorded. (Logic's own plug-in undo ignores these.)
    class ParameterAction;
    struct GestureRecorder : juce::AudioProcessorParameter::Listener
    {
        explicit GestureRecorder (Loopo2Processor& p) : owner (p) {}
        void parameterValueChanged (int, float) override {}
        void parameterGestureChanged (int parameterIndex, bool starting) override;
        Loopo2Processor& owner;
        std::map<int, float> valueAtGestureStart;   // message thread
    };
    GestureRecorder gestureRecorder { *this };
    std::atomic<bool> applyingParameterUndo { false };
    void setSelectionToRestore (const NoteSet&);
    std::optional<NoteSet> selectionToRestore;   // guarded by modelLock
    class SlotsAction;

    struct DecodedState
    {
        SlotArray slots {};
        juce::ValueTree params;
        juce::String presetName;
        juce::StringArray problems;
        int numLoops = 0;
    };
    std::optional<DecodedState> decodeState (const void* data, size_t size, juce::String& error) const;
    void applyDecodedParams (const DecodedState&);
    void reportDecoded (const DecodedState&);
    void collectGarbage();
    void setStatus (const juce::String&);

    juce::AudioProcessorValueTreeState parameters;
    std::atomic<float>* globalSpeedParam = nullptr;
    std::atomic<float>* linearInterpolationParam = nullptr;
    juce::RangedAudioParameter* editCountParam = nullptr;
    void bumpEditCount();
    void handleAsyncUpdate() override;
    std::atomic<juce::uint32> activeOutputMask { 0 };
    juce::AudioProcessLoadMeasurer loadMeasurer;
    std::atomic<float> peakLoad { 0.0f };        // reset by takeAudioStats
    std::atomic<float> peakLoadEver { 0.0f };    // never reset: still there when you look after a glitch
    std::atomic<int> lastBlockSize { 0 };
    std::atomic<int> positionJumps { 0 };
    std::atomic<int> stalePositions { 0 };
    std::atomic<float> lastPositionError { 0.0f }, worstPositionError { 0.0f };
    std::atomic<int> unevenBlocks { 0 };
    std::atomic<float> lastHostOffset { 0.0f }, worstHostOffset { 0.0f };
    std::atomic<int> resyncs { 0 };
    std::atomic<float> v1Offset { std::numeric_limits<float>::quiet_NaN() };
    std::atomic<int> hostResets { 0 }, bypassedBlocks { 0 };   // since the last processBlock
    DiagnosticLog diagnostics;
    double currentSampleRate = 44100.0;          // audio thread (set in prepareToPlay)
    bool wasPlaying = false;                     // audio thread
    double expectedPpq = 0.0;                    // audio thread
    std::atomic<int> lastBlockChannels { 0 };

    // Model (non-audio threads)
    mutable std::mutex modelLock;
    std::array<LoopSlot, kNumNotes> slots;
    juce::String presetName;
    juce::String status;

    // Lock-free handoff to the audio thread.
    std::atomic<LoopTable*> pendingTable { nullptr };
    LoopTable* activeTable = nullptr;                       // audio thread only
    static constexpr int kRetiredCapacity = 64;
    juce::AbstractFifo retiredFifo { kRetiredCapacity };    // audio -> others
    std::array<LoopTable*, kRetiredCapacity> retiredTables {};
    std::mutex garbageLock;                                 // one consumer at a time

    LoopEngine engine;
    GuiKeys guiKeys;                                        // notes played on the GUI keys
    juce::ThreadPool loader { 1 };

    mutable std::recursive_mutex undoLock;
public:
    // Undo memory budget: 1 unit per step + 1 per MB of audio only that step
    // holds. Past the budget the oldest steps go (but at least kMinUndoSteps
    // stay).
    static constexpr int kUndoBudgetUnits = 512;
    static constexpr int kMinUndoSteps = 10;
    int getNumUndoStepsForTesting() const;
private:
    juce::UndoManager undoManager { kUndoBudgetUnits, kMinUndoSteps };

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (Loopo2Processor)
};

} // namespace loopo2
