#include "Diagnostics.h"

#include <algorithm>
#include <cmath>
#include <vector>

namespace loopo2
{

//==============================================================================
class DiagnosticLog::Writer : public juce::Thread
{
public:
    explicit Writer (DiagnosticLog& o) : juce::Thread ("Loopo2 log writer"), owner (o) {}

    void run() override
    {
        while (! threadShouldExit())
        {
            wait (250);
            std::lock_guard<std::mutex> lock (owner.writeLock);
            if (owner.stream != nullptr)
                owner.writePending (*owner.stream);
        }
    }

private:
    DiagnosticLog& owner;
};

//==============================================================================
namespace
{
    // Every DiagnosticLog alive in this process, for setLoggingForAll.
    std::mutex& registryLock()                    { static std::mutex m; return m; }
    std::vector<DiagnosticLog*>& registry()       { static std::vector<DiagnosticLog*> r; return r; }
}

DiagnosticLog::DiagnosticLog()
{
    if constexpr (! kDiagnosticsCompiledIn)
        return;
    slots = std::make_unique<Slot[]> ((size_t) kCapacity);
    std::lock_guard<std::mutex> lock (registryLock());
    registry().push_back (this);
}

DiagnosticLog::~DiagnosticLog()
{
    {
        std::lock_guard<std::mutex> lock (registryLock());
        auto& r = registry();
        r.erase (std::remove (r.begin(), r.end(), this), r.end());
    }
    setLogging (false);
}

bool DiagnosticLog::setLoggingForAll (bool shouldLog)
{
    if constexpr (! kDiagnosticsCompiledIn)
        return ! shouldLog;
    // Instances are created and destroyed on the message thread, which is
    // also the only caller, so the list can't change under us.
    std::vector<DiagnosticLog*> all;
    {
        std::lock_guard<std::mutex> lock (registryLock());
        all = registry();
    }
    bool ok = true;
    for (auto* log : all)
        ok = log->setLogging (shouldLog) && ok;
    return ok;
}

bool DiagnosticLog::isAnyLogging()
{
    std::lock_guard<std::mutex> lock (registryLock());
    for (auto* log : registry())
        if (log->isLogging())
            return true;
    return false;
}

std::uint32_t DiagnosticLog::currentThreadTag() noexcept
{
    const auto id = (std::uint64_t) (std::uintptr_t) juce::Thread::getCurrentThreadId();
    return (std::uint32_t) (id ^ (id >> 32));
}

void DiagnosticLog::recordBlock (const Block& block) noexcept
{
    if constexpr (! kDiagnosticsCompiledIn)
        return;
    // Single producer (the host calls one instance's processBlock from one
    // thread at a time). Seqlock-style: mark the slot invalid, write it, then
    // publish its number; the reader checks the number before and after copying.
    const auto number = blocksRecorded.load (std::memory_order_relaxed) + 1;
    auto& slot = slots[(size_t) ((number - 1) % (std::uint64_t) kCapacity)];
    slot.seq.store (0, std::memory_order_relaxed);
    std::atomic_thread_fence (std::memory_order_release);
    slot.block = block;
    slot.seq.store (number, std::memory_order_release);
    blocksRecorded.store (number, std::memory_order_release);
}

bool DiagnosticLog::readSlot (std::uint64_t number, Block& out) const noexcept
{
    if (slots == nullptr)
        return false;
    const auto& slot = slots[(size_t) ((number - 1) % (std::uint64_t) kCapacity)];
    if (slot.seq.load (std::memory_order_acquire) != number)
        return false;
    out = slot.block;
    std::atomic_thread_fence (std::memory_order_acquire);
    return slot.seq.load (std::memory_order_relaxed) == number;   // not overwritten meanwhile
}

void DiagnosticLog::addEvent (const juce::String& text)
{
    if constexpr (! kDiagnosticsCompiledIn)
        return;
    std::lock_guard<std::mutex> lock (eventLock);
    events.push_back ({ juce::Time::getHighResolutionTicks(), text, ++eventsAdded });
    while (events.size() > kMaxEvents)
        events.pop_front();
}

void DiagnosticLog::setTrackName (const juce::String& name)
{
    if constexpr (! kDiagnosticsCompiledIn)
        return;
    {
        std::lock_guard<std::mutex> lock (eventLock);
        if (trackName == name)
            return;
        trackName = name;
    }
    addEvent ("track name: " + (name.isEmpty() ? juce::String ("(none)") : name));
}

void DiagnosticLog::setInstanceDescription (const juce::String& d)
{
    if constexpr (! kDiagnosticsCompiledIn)
        return;
    std::lock_guard<std::mutex> lock (eventLock);
    description = d;
}

juce::File DiagnosticLog::getLogFile() const
{
    return logFile;
}

//==============================================================================
bool DiagnosticLog::setLogging (bool shouldLog)
{
    if constexpr (! kDiagnosticsCompiledIn)
        return ! shouldLog;
    if (shouldLog == isLogging())
        return true;

    if (! shouldLog)
    {
        writer->signalThreadShouldExit();
        writer->notify();
        writer->stopThread (2000);
        writer.reset();
        std::lock_guard<std::mutex> lock (writeLock);
        if (stream != nullptr)
        {
            writePending (*stream);
            stream->writeText ("# logging stopped " + juce::Time::getCurrentTime().toString (true, true, true, true) + "\n",
                               false, false, nullptr);
            stream->flush();
            stream.reset();
        }
        return true;
    }

    if constexpr (! kDiagnosticsCompiledIn)
        return false;

    folder.createDirectory();
    deleteOldLogs (folder);

    const auto now = juce::Time::getCurrentTime();
    logFile = folder.getChildFile ("loopo2-" + now.formatted ("%Y%m%d-%H%M%S") + "-"
                                   + juce::String::toHexString (juce::Random::getSystemRandom().nextInt (0x10000)).paddedLeft ('0', 4)
                                   + ".csv");
    auto s = std::make_unique<juce::FileOutputStream> (logFile);
    if (! s->openedOk())
        return false;

    {
        std::lock_guard<std::mutex> lock (writeLock);
        stream = std::move (s);
        bytesWritten = 0;
        wallMillisAtStart = now.toMilliseconds();
        ticksAtStart = juce::Time::getHighResolutionTicks();
        haveLastWritten = false;
        threadNumbers.clear();

        // Start with the history still in memory.
        const auto recorded = blocksRecorded.load (std::memory_order_acquire);
        nextBlockToWrite = recorded >= (std::uint64_t) kCapacity ? recorded - (std::uint64_t) kCapacity + 2 : 1;
        {
            std::lock_guard<std::mutex> eventsLock (eventLock);
            nextEventToWrite = events.empty() ? eventsAdded + 1 : events.front().number;
        }
        writeHeader (*stream);
        writePending (*stream);
    }

    writer = std::make_unique<Writer> (*this);
    writer->startThread (juce::Thread::Priority::background);
    return true;
}

void DiagnosticLog::flushForTesting()
{
    std::lock_guard<std::mutex> lock (writeLock);
    if (stream != nullptr)
        writePending (*stream);
}

void DiagnosticLog::deleteOldLogs (const juce::File& dir)
{
    const auto cutoff = juce::Time::getCurrentTime() - juce::RelativeTime::days (kKeepDays);
    for (const auto& f : dir.findChildFiles (juce::File::findFiles, false, "loopo2-*.csv"))
        if (f.getLastModificationTime() < cutoff)
            f.deleteFile();
}

//==============================================================================
juce::String DiagnosticLog::wallClock (std::int64_t ticks) const
{
    const double ms = juce::Time::highResolutionTicksToSeconds (ticks - ticksAtStart) * 1000.0;
    const auto t = juce::Time (wallMillisAtStart + (std::int64_t) std::llround (ms));
    return t.formatted ("%H:%M:%S.") + juce::String (t.getMilliseconds()).paddedLeft ('0', 3);
}

void DiagnosticLog::writeHeader (juce::OutputStream& out)
{
    juce::String trackNow, descriptionNow;
    {
        std::lock_guard<std::mutex> lock (eventLock);
        trackNow = trackName;
        descriptionNow = description;
    }
    juce::String h;
    h << "# Loopo2 diagnostic log, started " << juce::Time::getCurrentTime().toString (true, true, true, true) << "\n"
      << "# instance: " << descriptionNow << "\n"
      << "# track: " << (trackNow.isEmpty() ? juce::String ("(unknown)") : trackNow) << "\n"
      << "# sample rate: " << juce::String (sampleRate.load(), 0) << "\n"
      << "# Starts with the history still in memory (up to " << kCapacity << " blocks).\n"
      << "# B lines, one per processBlock: time (local, ms), gap_ms (since the previous block's start),\n"
      << "#   dur_us (time inside processBlock), load_pct (dur / block duration), samples, playing,\n"
      << "#   ppq (host beat position), sample_time (host timeline sample), bpm, midi (events this block),\n"
      << "#   notes (sounding), peak (largest output sample),\n"
      << "#   pos_err_smp: host ppq minus where the previous block ended, in samples (playing blocks only;\n"
      << "#     0 = perfectly continuous; a steady non-zero value every block = position jitter = distortion),\n"
      << "#   src: H = snapped to the host's position, C = counted on from the last block (the host agreed\n"
      << "#     to within a few samples), F = free-run / carried on,\n"
      << "#   host_off_smp: host position minus where Loopo2 started the block, in samples,\n"
      << "#   engine_beat: the beat Loopo2 actually started the block at,\n"
      << "#   host_dt_ms: host render timestamp minus the previous block's (empty if the host gives none);\n"
      << "#     normally equals the previous block's length,\n"
      << "#   note_on, note_off: counts in this block's MIDI,\n"
      << "#   thread (T1, T2... in order seen), flags:\n"
      << "#   SLOW load over 100%, GAP gap over 3x the previous block's duration and 20 ms,\n"
      << "#   STALE host said playing but repeated its position (Loopo2 carried on),\n"
      << "#   JUMP position not where the last block ended (by more than 0.01 beat; cycle and locate do this),\n"
      << "#   DRIFT a smaller position error (over 2 samples; Logic's own rounding is up to 1.4 at 120 bpm), HOSTSKIP host_dt over 1.5x the previous block,\n"
      << "#   THREAD a different host thread than the previous block, SIZE block size changed,\n"
      << "#   RESET the host called reset since the previous block, BYPASS it ran us bypassed in between,\n"
      << "#   PLAY / STOP the playing flag changed.\n"
      << "# E lines: time, event text.\n"
      << "kind,time,gap_ms,dur_us,load_pct,samples,playing,ppq,sample_time,bpm,midi,notes,peak,"
         "pos_err_smp,src,host_off_smp,engine_beat,host_dt_ms,note_on,note_off,thread,flags\n";
    out.writeText (h, false, false, nullptr);
    bytesWritten += h.getNumBytesAsUTF8();
}

juce::String DiagnosticLog::formatBlock (const Block& b, const Block* previous)
{
    auto threadIt = threadNumbers.find (b.thread);
    if (threadIt == threadNumbers.end())
        threadIt = threadNumbers.emplace (b.thread, (int) threadNumbers.size() + 1).first;

    const double sr = sampleRate.load (std::memory_order_relaxed);
    const double blockSeconds = sr > 0.0 && b.numSamples > 0 ? (double) b.numSamples / sr : 0.0;
    const double loadPct = blockSeconds > 0.0 ? 100.0 * (double) b.durationMicros * 1.0e-6 / blockSeconds : 0.0;

    juce::String gap, flags, hostDt;
    if (previous != nullptr)
    {
        const double gapMs = juce::Time::highResolutionTicksToSeconds (b.startTicks - previous->startTicks) * 1000.0;
        gap = juce::String (gapMs, 2);
        const double prevMs = sr > 0.0 ? 1000.0 * (double) previous->numSamples / sr : 0.0;
        if (gapMs > 3.0 * prevMs && gapMs > 20.0)  flags << "GAP ";
        if (previous->thread != b.thread)           flags << "THREAD ";
        if (previous->numSamples != b.numSamples)   flags << "SIZE ";
        if ((previous->flags & Flags::playing) != (b.flags & Flags::playing))
            flags << ((b.flags & Flags::playing) ? "PLAY " : "STOP ");
        if ((b.flags & Flags::hasHostTime) && (previous->flags & Flags::hasHostTime))
        {
            const double dtMs = (double) (b.hostTimeNs - previous->hostTimeNs) * 1.0e-6;
            hostDt = juce::String (dtMs, 3);
            if (dtMs > 1.5 * prevMs + 1.0)          flags << "HOSTSKIP ";
        }
    }
    if (loadPct > 100.0)                    flags << "SLOW ";
    if (b.flags & Flags::stale)             flags << "STALE ";
    if (b.flags & Flags::jump)              flags << "JUMP ";
    else if (b.hasPositionError && ! (b.flags & Flags::stale) && std::abs (b.positionErrorSamples) > 2.0f)
                                            flags << "DRIFT ";
    if (b.resets > 0)                       flags << "RESET ";
    if (b.bypassedBlocks > 0)               flags << "BYPASS ";

    juce::String line;
    line << "B," << wallClock (b.startTicks) << ',' << gap << ',' << juce::String (b.durationMicros, 1) << ','
         << juce::String (loadPct, 2) << ',' << b.numSamples << ',' << ((b.flags & Flags::playing) ? 1 : 0) << ','
         << ((b.flags & Flags::hasPpq) ? juce::String (b.ppq, 9) : juce::String()) << ',' << b.timeInSamples << ','
         << juce::String (b.bpm, 2) << ',' << (int) b.midiEvents << ',' << (int) b.notesSounding << ','
         << juce::String (b.peak, 3) << ','
         << (b.hasPositionError ? juce::String (b.positionErrorSamples, 3) : juce::String()) << ','
         << ((b.flags & Flags::counted) ? 'C' : (b.flags & Flags::freeRun) ? 'F' : 'H') << ','
         << juce::String (b.hostOffsetSamples, 3) << ',' << juce::String (b.engineBeat, 9) << ',' << hostDt << ','
         << (int) b.noteOns << ',' << (int) b.noteOffs
         << ",T" << threadIt->second << ',' << flags.trimEnd() << '\n';
    return line;
}

void DiagnosticLog::writePending (juce::OutputStream& out)
{
    if (bytesWritten > kMaxFileBytes)
        return;

    // Pending events (copied under the lock), then blocks, merged by time.
    std::vector<Event> newEvents;
    {
        std::lock_guard<std::mutex> lock (eventLock);
        for (const auto& e : events)
            if (e.number >= nextEventToWrite)
                newEvents.push_back (e);
        nextEventToWrite = eventsAdded + 1;
    }

    const auto recorded = blocksRecorded.load (std::memory_order_acquire);
    juce::String text;
    if (recorded >= nextBlockToWrite + (std::uint64_t) kCapacity)
    {
        const auto skipTo = recorded - (std::uint64_t) kCapacity + 2;
        text << "# skipped " << (juce::int64) (skipTo - nextBlockToWrite) << " blocks (writer fell behind)\n";
        nextBlockToWrite = skipTo;
    }

    size_t eventIndex = 0;
    for (; nextBlockToWrite <= recorded; ++nextBlockToWrite)
    {
        Block b;
        if (! readSlot (nextBlockToWrite, b))
        {
            text << "# block " << (juce::int64) nextBlockToWrite << " was overwritten before it could be written\n";
            haveLastWritten = false;
            continue;
        }
        while (eventIndex < newEvents.size() && newEvents[eventIndex].ticks <= b.startTicks)
        {
            text << "E," << wallClock (newEvents[eventIndex].ticks) << ',' << newEvents[eventIndex].text << '\n';
            ++eventIndex;
        }
        text << formatBlock (b, haveLastWritten ? &lastWritten : nullptr);
        lastWritten = b;
        haveLastWritten = true;
    }
    for (; eventIndex < newEvents.size(); ++eventIndex)
        text << "E," << wallClock (newEvents[eventIndex].ticks) << ',' << newEvents[eventIndex].text << '\n';

    if (text.isEmpty())
        return;

    out.writeText (text, false, false, nullptr);
    bytesWritten += text.getNumBytesAsUTF8();
    if (bytesWritten > kMaxFileBytes)
        out.writeText ("# size limit reached (" + juce::String (kMaxFileBytes / (1024 * 1024)) + " MB); no more lines\n",
                       false, false, nullptr);
    out.flush();
}

} // namespace loopo2
