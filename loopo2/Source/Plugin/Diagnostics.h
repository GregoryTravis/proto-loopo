#pragma once

#include <juce_core/juce_core.h>

#include <atomic>
#include <cstdint>
#include <deque>
#include <map>
#include <memory>
#include <mutex>

namespace loopo2
{

// The glitch-hunting log. Set to false for real use (see
// performance-config.md): no history buffer (no memory for it, nothing
// recorded per audio block or per event), no log files, and the editor hides
// its "Log" switch. The Advanced readouts (load, position checks) stay.
// (LOOPO2_DIAGNOSTICS=0 on the compiler command line does the same, for a
// test build of the switched-off version.)
#ifndef LOOPO2_DIAGNOSTICS
 #define LOOPO2_DIAGNOSTICS 1
#endif
constexpr bool kDiagnosticsCompiledIn = LOOPO2_DIAGNOSTICS != 0;

// A per-instance diagnostic log, for chasing glitches that can't be
// reproduced on demand.
//
// - The audio thread records one small entry per block into a fixed ring
//   (no locks, no allocation), always, so the last minute or so is in memory.
// - Other threads add text events (prepare, state save/load, loop changes...)
//   under a mutex.
// - When logging is switched on (the editor's Advanced > Log button), a
//   background thread writes the history so far to a new timestamped file in
//   the log folder, then keeps appending until it's switched off. So pressing
//   Log right *after* a glitch still captures it.
//
// File format: '#' comment lines, then CSV. See writeHeader() for the columns.
class DiagnosticLog
{
public:
    // Ring size: 8192 blocks = ~47 s at 256-sample blocks, ~3 min at 1024.
    static constexpr int kCapacity = 8192;
    static constexpr std::int64_t kMaxFileBytes = 200 * 1024 * 1024;
    static constexpr int kKeepDays = 2;

    // Bits in Block::flags
    enum Flags : std::uint8_t
    {
        playing  = 1,
        hasPpq   = 2,
        stale    = 4,    // host repeated the last block's position (see TransportTracker)
        jump     = 8,    // playing, and the position wasn't where the last block ended
        freeRun  = 16,   // the engine did not take this block's position from the host
        hasHostTime = 32,
        counted  = 64,   // counted on from the last block; the host agreed (within a few samples)
    };

    // What the audio thread records for each block.
    struct Block
    {
        std::int64_t startTicks = 0;       // juce::Time::getHighResolutionTicks()
        float durationMicros = 0.0f;       // time spent in processBlock
        std::int32_t numSamples = 0;
        std::uint32_t thread = 0;          // which host thread called (folded id)
        double ppq = 0.0;
        std::int64_t timeInSamples = 0;
        float bpm = 0.0f;
        float peak = 0.0f;                 // largest output sample, all channels
        std::uint16_t midiEvents = 0;
        std::uint16_t notesSounding = 0;
        std::uint8_t flags = 0;
        // Added for the glitch hunt:
        std::uint8_t noteOns = 0, noteOffs = 0;   // in this block's MIDI (capped at 255)
        std::uint8_t resets = 0;                  // host reset() calls since the previous block
        std::uint8_t bypassedBlocks = 0;          // blocks the host ran bypassed since the previous block
        float hostOffsetSamples = 0.0f;           // host position minus the engine's, in samples
        bool hasPositionError = false;
        float positionErrorSamples = 0.0f;        // host ppq minus where the last block ended, in samples
        double engineBeat = 0.0;                  // the beat the engine actually started this block at
        std::int64_t hostTimeNs = 0;              // the render timestamp's host time
    };

    DiagnosticLog();
    ~DiagnosticLog();

    // Audio thread. Lock- and allocation-free.
    void recordBlock (const Block& block) noexcept;
    static std::uint32_t currentThreadTag() noexcept;

    // Any thread except the audio thread.
    void addEvent (const juce::String& text);
    void setSampleRate (double sr) noexcept       { sampleRate.store (sr, std::memory_order_relaxed); }
    void setTrackName (const juce::String& name);
    void setInstanceDescription (const juce::String& d);   // e.g. "Loopo2 1.0.0, AU"

    // Message thread. Every instance in this process (in Logic: every Loopo2
    // on every track; they all live in one helper process), so one click
    // captures the track that glitched even if its window isn't the open one.
    // Returns false if any file couldn't be created.
    static bool setLoggingForAll (bool shouldLog);
    static bool isAnyLogging();

    // Message thread.
    bool setLogging (bool shouldLog);              // false if the file couldn't be created
    bool isLogging() const noexcept               { return writer != nullptr; }
    juce::File getLogFile() const;

    // Where logs go; tests point it elsewhere.
    static juce::File getDefaultFolder()          { return juce::File ("/tmp/loopo2-logs"); }
    void setFolderForTesting (const juce::File& f) { folder = f; }
    void flushForTesting();                        // write everything pending now

private:
    struct Slot
    {
        std::atomic<std::uint64_t> seq { 0 };      // 1-based block number; 0 = being written / empty
        Block block;
    };

    class Writer;

    bool readSlot (std::uint64_t number, Block& out) const noexcept;
    void writePending (juce::OutputStream& out);
    void writeHeader (juce::OutputStream& out);
    juce::String formatBlock (const Block& b, const Block* previous);   // with writeLock held
    juce::String wallClock (std::int64_t ticks) const;
    static void deleteOldLogs (const juce::File& folder);

    std::unique_ptr<Slot[]> slots;
    std::atomic<std::uint64_t> blocksRecorded { 0 };
    std::atomic<double> sampleRate { 44100.0 };

    mutable std::mutex eventLock;                  // events, trackName, description
    struct Event { std::int64_t ticks; juce::String text; std::uint64_t number; };
    std::deque<Event> events;                      // last kMaxEvents
    static constexpr size_t kMaxEvents = 500;
    std::uint64_t eventsAdded = 0;
    juce::String trackName, description;

    // Writer state (writer thread, or the message thread while it's stopped).
    juce::File folder = getDefaultFolder();
    juce::File logFile;
    std::uint64_t nextBlockToWrite = 1, nextEventToWrite = 1;
    Block lastWritten {};
    bool haveLastWritten = false;
    std::int64_t bytesWritten = 0;
    std::int64_t wallMillisAtStart = 0, ticksAtStart = 0;
    std::unique_ptr<juce::FileOutputStream> stream;
    std::unique_ptr<Writer> writer;
    std::map<std::uint32_t, int> threadNumbers;    // host thread -> T1, T2... (with writeLock held)
    std::mutex writeLock;                          // the writer thread vs flushForTesting/stop

    JUCE_DECLARE_NON_COPYABLE (DiagnosticLog)
};

} // namespace loopo2
