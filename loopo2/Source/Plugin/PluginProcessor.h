#pragma once

#include "Engine/LoopEngine.h"
#include "Plugin/PluginState.h"

#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_audio_utils/juce_audio_utils.h>
#include <mutex>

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
class Loopo2Processor : public juce::AudioProcessor,
                        public juce::ChangeBroadcaster
{
public:
    static constexpr const char* kGlobalSpeedParamId = "globalSpeed";
    // Advanced: linear instead of cubic interpolation (v1 was linear). Saved
    // with the state; not automatable.
    static constexpr const char* kLinearInterpolationParamId = "linearInterpolation";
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

    bool hasEditor() const override                           { return true; }
    juce::AudioProcessorEditor* createEditor() override;

    void getStateInformation (juce::MemoryBlock& destData) override;
    void setStateInformation (const void* data, int sizeInBytes) override;

    //==========================================================================
    // Loop slots. Safe from any non-audio thread.
    LoopSlot getSlot (int note) const;
    void setLoop (int note, LoopSamplePtr sample);
    void clearLoop (int note);
    void setLoopOutput (int note, int bus);
    void setLoopSpeed (int note, int speedIndex);
    void clearAllLoops();

    // Decodes on a background thread, then assigns. Folder: files sorted by
    // name (byte order, like `sort`), assigned to consecutive notes.
    void loadFileAsync (int note, const juce::File& file);
    void loadFilesAsync (int firstNote, const juce::Array<juce::File>& files);
    void loadFolderAsync (int firstNote, const juce::File& folder);
    bool isLoading() const;
    void waitForLoads();   // blocks until queued loads finish (tests/CLI)

    // Presets: same bytes as the plugin state.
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
    juce::MidiKeyboardState& getKeyboardState() noexcept          { return keyboardState; }
    const LoopEngine& getEngine() const noexcept                  { return engine; }

    // What the host actually gives us, as seen by the audio thread (for the
    // Advanced panel's readout). Bit n of the mask = output bus n was enabled
    // with at least one channel in the last block. Both are 0 until the first
    // block.
    juce::uint32 getActiveOutputMask() const noexcept  { return activeOutputMask.load (std::memory_order_relaxed); }
    int getLastBlockChannels() const noexcept          { return lastBlockChannels.load (std::memory_order_relaxed); }

    // e.g. "Main, 3-4, 5-6" or "all 16 (Main, 3-4 ... 31-32)".
    static juce::String describeOutputs (juce::uint32 mask);

private:
    static juce::AudioProcessorValueTreeState::ParameterLayout createParameterLayout();
    static BusesProperties createBuses();

    void publishTable();          // call with modelLock held
    void collectGarbage();
    void setStatus (const juce::String&);

    juce::AudioProcessorValueTreeState parameters;
    std::atomic<float>* globalSpeedParam = nullptr;
    std::atomic<float>* linearInterpolationParam = nullptr;
    std::atomic<juce::uint32> activeOutputMask { 0 };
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
    juce::MidiKeyboardState keyboardState;                  // notes played on the GUI keys
    juce::ThreadPool loader { 1 };

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (Loopo2Processor)
};

} // namespace loopo2
