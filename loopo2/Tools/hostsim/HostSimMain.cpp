// loopo2-hostsim: drives a Loopo AU through the raw AudioUnit API, the way a
// DAW does, and checks the audio that comes back.
//
// loopo2-render uses JUCE's AU host, which always renders every bus once per
// block with a tidy, monotonic position. A real host (Logic) is free to pull
// each output bus with its own AudioUnitRender call, change the block size,
// repeat or jump the position, report "playing" while it isn't, call Reset or
// re-initialise mid-note, and talk to the plugin from other threads. This tool
// does those things on purpose and reports what the plugin's output did.
//
//   loopo2-hostsim [--plugin dev|installed|v1] [--oop] [--scenario NAME] [--list]
//                  [--log-dir DIR] [--wav DIR]
//
//   dev        this build's own .component (Loopo2Dev, or Loopo2 in a
//              --release build), registered in this process
//              only (nothing is installed)
//   installed  the installed Loopo2 (aumu Lop2 Mrtl), opened read-only
//   v1         the installed Loopo v1 (aumu Pp2g Manu), for comparison
//   --oop      load it out of process (AUHostingService), as Logic does on
//              Apple Silicon. Installed plugins only.
//
// Measurements instead of scenarios (installed plugins; none is a ctest):
//   --timing            how long AudioUnitRender takes, 1 bus and all buses
//   --paced             the same at a real-time pace (one block per 5.8 ms)
//   --stall-test [--realtime]
//                       loads the plugin out of process, freezes the helper
//                       process this tool started for 0.46 s and reports what
//                       the host's render calls got meanwhile. Refuses to run
//                       if a helper already exists (another host is running).
//   --neighbour-test    one instance plays at a real-time pace while a second
//                       is created, restored, saved and destroyed repeatedly;
//                       reports the playing instance's slowest render calls.
//                       HOSTSIM_NEIGHBOUR=create: only create and destroy.
//
// The probe loop is a sine with a whole number of cycles per loop, so a held
// note under a steady transport is one unbroken sinusoid. Any break in it
// (a jump in the read position, a repeated or dropped block) shows up as a
// failure of the recurrence x[n+1] = 2cos(w)x[n] - x[n-1].
//
// Exit status: 0 if every scenario matched its expectation, 1 otherwise.

#include "Engine/LoopSample.h"
#include "Plugin/PluginState.h"
#include "render/AuRegistration.h"

#include <juce_audio_processors/juce_audio_processors.h>

#include <AudioToolbox/AudioToolbox.h>
#include <CoreFoundation/CoreFoundation.h>
#include <dispatch/dispatch.h>
#include <mach/mach_time.h>
#include <signal.h>
#include <mach/thread_policy.h>
#include <mach/thread_act.h>
#include <pthread.h>

#include <atomic>
#include <cmath>
#include <functional>
#include <iostream>
#include <thread>
#include <vector>

namespace
{

constexpr double kSampleRate = 44100.0;
constexpr double kBpm = 120.0;                 // 1 beat = 22050 samples; the 4-beat loop = 88200 samples
constexpr int kLoopSamples = 88200;            // so the loop plays 1:1, no resampling error
constexpr int kProbeNote = 48;                 // C2: where a folder load (and v1) puts the first loop
constexpr int kProbeNote2 = 50;
constexpr double kBeatsPerSample = kBpm / 60.0 / kSampleRate;

double omegaFor (int cyclesPerLoop)   { return juce::MathConstants<double>::twoPi * cyclesPerLoop / kLoopSamples; }
constexpr int kCycles1 = 441;                  // 220.5 Hz
constexpr int kCycles2 = 882;                  // 441 Hz

juce::AudioBuffer<float> makeSine (int cycles, float amplitude)
{
    juce::AudioBuffer<float> b (1, kLoopSamples);
    for (int i = 0; i < kLoopSamples; ++i)
        b.setSample (0, i, amplitude * (float) std::sin (omegaFor (cycles) * i));
    return b;
}

//==============================================================================
// What the host tells the plugin for one block, and what it asks of it.
struct BlockSpec
{
    int frames = 512;
    bool playing = true;
    double ppq = 0.0;                 // reported beat position
    double bpm = kBpm;
    double timelineSamples = 0.0;     // reported "current sample in timeline"
    double sampleTime = 0.0;          // AudioTimeStamp.mSampleTime of the render call
    std::vector<int> busOrder { 0 };  // AudioUnitRender is called once per entry
    std::vector<int> busFrames;       // optional: frames per entry (default: `frames`)
    struct Midi { int status, d1, d2, offset; };
    std::vector<Midi> midi;
    bool resetBefore = false;         // AudioUnitReset before this block
    bool reinitBefore = false;        // Uninitialize + Initialize before this block
    bool expectError = false;         // this block's render is expected to fail
};

struct Host
{
    AudioUnit au = nullptr;
    int numBuses = 0;
    UInt32 maxFrames = 1024;
    BlockSpec current;                // what the callbacks report
    std::atomic<int> callbackCalls { 0 };

    static OSStatus beatAndTempo (void* ref, Float64* beat, Float64* tempo)
    {
        auto& h = *static_cast<Host*> (ref);
        h.callbackCalls.fetch_add (1, std::memory_order_relaxed);
        if (beat != nullptr)  *beat = h.current.ppq;
        if (tempo != nullptr) *tempo = h.current.bpm;
        return noErr;
    }

    static OSStatus musicalTime (void*, UInt32* deltaToNextBeat, Float32* num, UInt32* den, Float64* downBeat)
    {
        if (deltaToNextBeat != nullptr) *deltaToNextBeat = 0;
        if (num != nullptr) *num = 4.0f;
        if (den != nullptr) *den = 4;
        if (downBeat != nullptr) *downBeat = 0.0;
        return noErr;
    }

    static OSStatus transportState (void* ref, Boolean* playing, Boolean* changed, Float64* sampleInTimeline,
                                    Boolean* cycling, Float64* cycleStart, Float64* cycleEnd)
    {
        auto& h = *static_cast<Host*> (ref);
        if (playing != nullptr) *playing = h.current.playing;
        if (changed != nullptr) *changed = false;
        if (sampleInTimeline != nullptr) *sampleInTimeline = h.current.timelineSamples;
        if (cycling != nullptr) *cycling = false;
        if (cycleStart != nullptr) *cycleStart = 0.0;
        if (cycleEnd != nullptr) *cycleEnd = 0.0;
        return noErr;
    }

    static OSStatus transportState2 (void* ref, Boolean* playing, Boolean* recording, Boolean* changed,
                                     Float64* sampleInTimeline, Boolean* cycling, Float64* cycleStart, Float64* cycleEnd)
    {
        if (recording != nullptr) *recording = false;
        return transportState (ref, playing, changed, sampleInTimeline, cycling, cycleStart, cycleEnd);
    }

    bool open (const AudioComponentDescription& desc, bool outOfProcess, juce::String& error)
    {
        AudioComponent comp = AudioComponentFindNext (nullptr, &desc);
        if (comp == nullptr) { error = "component not found"; return false; }

        if (outOfProcess)
        {
            auto sem = dispatch_semaphore_create (0);
            __block AudioComponentInstance instance = nullptr;
            __block OSStatus status = noErr;
            AudioComponentInstantiate (comp, kAudioComponentInstantiation_LoadOutOfProcess,
                                       ^(AudioComponentInstance i, OSStatus s) { instance = i; status = s; dispatch_semaphore_signal (sem); });
            if (dispatch_semaphore_wait (sem, dispatch_time (DISPATCH_TIME_NOW, 20LL * NSEC_PER_SEC)) != 0)
            { error = "out-of-process instantiation timed out"; return false; }
            if (status != noErr || instance == nullptr)
            { error = "out-of-process instantiation failed: " + juce::String ((int) status); return false; }
            au = instance;
        }
        else if (auto s = AudioComponentInstanceNew (comp, &au); s != noErr)
        {
            error = "AudioComponentInstanceNew failed: " + juce::String ((int) s);
            return false;
        }

        HostCallbackInfo info {};
        info.hostUserData = this;
        info.beatAndTempoProc = beatAndTempo;
        info.musicalTimeLocationProc = musicalTime;
        info.transportStateProc = transportState;
        info.transportStateProc2 = transportState2;
        AudioUnitSetProperty (au, kAudioUnitProperty_HostCallbacks, kAudioUnitScope_Global, 0, &info, sizeof (info));

        UInt32 count = 0, size = sizeof (count);
        AudioUnitGetProperty (au, kAudioUnitProperty_ElementCount, kAudioUnitScope_Output, 0, &count, &size);
        numBuses = (int) count;

        for (int bus = 0; bus < numBuses; ++bus)
        {
            AudioStreamBasicDescription f {};
            size = sizeof (f);
            if (AudioUnitGetProperty (au, kAudioUnitProperty_StreamFormat, kAudioUnitScope_Output, (UInt32) bus, &f, &size) == noErr)
            {
                f.mSampleRate = kSampleRate;
                AudioUnitSetProperty (au, kAudioUnitProperty_StreamFormat, kAudioUnitScope_Output, (UInt32) bus, &f, sizeof (f));
            }
        }

        AudioUnitSetProperty (au, kAudioUnitProperty_MaximumFramesPerSlice, kAudioUnitScope_Global, 0, &maxFrames, sizeof (maxFrames));

        if (auto s = AudioUnitInitialize (au); s != noErr)
        {
            error = "AudioUnitInitialize failed: " + juce::String ((int) s);
            return false;
        }
        return true;
    }

    void close()
    {
        if (au != nullptr)
        {
            AudioUnitUninitialize (au);
            AudioComponentInstanceDispose (au);
            au = nullptr;
        }
    }

    // Puts `pluginState` into the AU's ClassInfo under JUCE's key and restores it.
    bool setPluginState (const juce::MemoryBlock& pluginState)
    {
        CFPropertyListRef classInfo = nullptr;
        UInt32 size = sizeof (classInfo);
        if (AudioUnitGetProperty (au, kAudioUnitProperty_ClassInfo, kAudioUnitScope_Global, 0, &classInfo, &size) != noErr
            || classInfo == nullptr)
            return false;
        auto dict = CFDictionaryCreateMutableCopy (kCFAllocatorDefault, 0, (CFDictionaryRef) classInfo);
        CFRelease (classInfo);
        auto data = CFDataCreate (kCFAllocatorDefault, (const UInt8*) pluginState.getData(), (CFIndex) pluginState.getSize());
        CFDictionarySetValue (dict, CFSTR ("jucePluginState"), data);
        CFRelease (data);
        CFPropertyListRef toSet = dict;
        const auto status = AudioUnitSetProperty (au, kAudioUnitProperty_ClassInfo, kAudioUnitScope_Global, 0, &toSet, sizeof (toSet));
        CFRelease (dict);
        return status == noErr;
    }

    // Returns the size of the saved ClassInfo (the host "saving the project").
    size_t saveState()
    {
        CFPropertyListRef classInfo = nullptr;
        UInt32 size = sizeof (classInfo);
        if (AudioUnitGetProperty (au, kAudioUnitProperty_ClassInfo, kAudioUnitScope_Global, 0, &classInfo, &size) != noErr
            || classInfo == nullptr)
            return 0;
        size_t bytes = 0;
        if (auto d = CFPropertyListCreateData (kCFAllocatorDefault, classInfo, kCFPropertyListBinaryFormat_v1_0, 0, nullptr))
        {
            bytes = (size_t) CFDataGetLength (d);
            CFRelease (d);
        }
        CFRelease (classInfo);
        return bytes;
    }

    // One AudioUnitRender call for one bus into the caller's stereo buffers.
    OSStatus renderBus (int bus, int frames, double sampleTime, float* left, float* right)
    {
        struct { AudioBufferList list; AudioBuffer second; } abl;
        abl.list.mNumberBuffers = 2;
        abl.list.mBuffers[0] = { 1, (UInt32) (frames * (int) sizeof (float)), left };
        abl.list.mBuffers[1] = { 1, (UInt32) (frames * (int) sizeof (float)), right };
        AudioTimeStamp ts {};
        ts.mSampleTime = sampleTime;
        ts.mHostTime = mach_absolute_time();
        ts.mFlags = kAudioTimeStampSampleTimeValid | kAudioTimeStampHostTimeValid;
        AudioUnitRenderActionFlags flags = 0;
        const auto status = AudioUnitRender (au, &flags, &ts, (UInt32) bus, (UInt32) frames, &abl.list);
        // The AU may hand back its own buffers instead of filling ours.
        if (status == noErr)
        {
            if (abl.list.mBuffers[0].mData != left && abl.list.mBuffers[0].mData != nullptr)
                std::memcpy (left, abl.list.mBuffers[0].mData, (size_t) frames * sizeof (float));
            if (abl.list.mBuffers[1].mData != right && abl.list.mBuffers[1].mData != nullptr)
                std::memcpy (right, abl.list.mBuffers[1].mData, (size_t) frames * sizeof (float));
        }
        return status;
    }

    void midi (int status, int d1, int d2, int offset)
    {
        MusicDeviceMIDIEvent (au, (UInt32) status, (UInt32) d1, (UInt32) d2, (UInt32) offset);
    }
};

//==============================================================================
// Collects one bus's left channel and judges it.
struct Recording
{
    std::vector<float> samples;
    std::vector<int> blockStarts;     // sample index where each rendered block starts
    std::vector<std::pair<int, int>> checkRanges;   // [from, to) where the output should be one unbroken sinusoid
    int renderErrors = 0;
    int unexpectedErrors = 0;

    // Number of places inside the check ranges where the sinusoid recurrence
    // breaks. Consecutive bad samples count once.
    int discontinuities (double omega, std::vector<int>* where = nullptr) const
    {
        const double k = 2.0 * std::cos (omega);
        int count = 0, lastBad = -1000;
        for (const auto& [from, to] : checkRanges)
            for (int n = juce::jmax (1, from + 1); n + 1 < juce::jmin (to, (int) samples.size()); ++n)
            {
                const double r = (double) samples[(size_t) n + 1] - k * (double) samples[(size_t) n] + (double) samples[(size_t) n - 1];
                if (std::abs (r) > 2.0e-4)
                {
                    if (n - lastBad > 8)
                    {
                        ++count;
                        if (where != nullptr) where->push_back (n);
                    }
                    lastBad = n;
                }
            }
        return count;
    }

    // Blocks that are an exact copy of the block before them (and not silent).
    int repeatedBlocks() const
    {
        int count = 0;
        for (size_t b = 1; b < blockStarts.size(); ++b)
        {
            const int start = blockStarts[b], prev = blockStarts[b - 1];
            const int len = (b + 1 < blockStarts.size() ? blockStarts[b + 1] : (int) samples.size()) - start;
            if (len <= 0 || start - prev != len)
                continue;
            bool same = true, silent = true;
            for (int i = 0; i < len && same; ++i)
            {
                same = juce::exactlyEqual (samples[(size_t) (start + i)], samples[(size_t) (prev + i)]);
                silent = silent && std::abs (samples[(size_t) (start + i)]) < 1.0e-7f;
            }
            if (same && ! silent)
                ++count;
        }
        return count;
    }

    float peak (int from, int to) const
    {
        float p = 0.0f;
        for (int i = juce::jmax (0, from); i < juce::jmin (to, (int) samples.size()); ++i)
            p = juce::jmax (p, std::abs (samples[(size_t) i]));
        return p;
    }
};

//==============================================================================
struct Options
{
    juce::String plugin = "dev";
    bool outOfProcess = false;
    juce::File logDir, wavDir;
    bool verbose = false;
};

struct Outcome
{
    juce::String name, what, expectation, measured;
    bool asExpected = true;
    juce::String logFlags;            // what the plugin's diagnostic log said (dev plugin only)
};

struct Context
{
    Options options;
    AudioComponentDescription desc {};
    juce::MemoryBlock state;          // plugin state with the probe loops (Loopo2), or v1's
    bool isV1 = false;
    std::vector<Outcome> outcomes;
};

juce::MemoryBlock makeLoopo2State()
{
    loopo2::state::Snapshot snap;
    snap.presetName = "hostsim";
    int index = 0;
    for (const auto& [note, cycles] : { std::pair<int, int> { kProbeNote, kCycles1 }, std::pair<int, int> { kProbeNote2, kCycles2 } })
    {
        const auto loop = loopo2::makeLoopFromAudio (makeSine (cycles, 0.5f), kSampleRate, "probe" + juce::String (cycles));
        loopo2::state::LoopEntry e;
        e.note = note;
        e.output = index == 0 ? 0 : 3;     // the second probe goes to output 4 (7-8)
        e.name = loop.sample->name;
        e.flac = loop.sample->flacData;
        snap.loops.push_back (std::move (e));
        ++index;
    }
    return loopo2::state::serialize (snap);
}

// The truthful block: where an honest host would say we are after
// `trueSamples` samples of playing from `startBeat`.
BlockSpec honest (double trueSamples, int frames, double startBeat = 8.0)
{
    BlockSpec b;
    b.frames = frames;
    b.ppq = startBeat + trueSamples * kBeatsPerSample;
    b.timelineSamples = b.ppq / kBeatsPerSample;
    b.sampleTime = 1.0e6 + trueSamples;
    return b;
}

using Script = std::function<void (int blockIndex, double trueSamples, BlockSpec&)>;

struct RunResult
{
    Recording main, bus4;
    int blocks = 0;
    juce::String logFlags;
    bool ok = true;
    juce::String error;
};

juce::String readLogFlags (const juce::File& dir)
{
    // Summarise the flags column of the newest CSV the plugin wrote.
    juce::File newest;
    for (const auto& f : dir.findChildFiles (juce::File::findFiles, false, "loopo2-*.csv"))
        if (newest == juce::File() || f.getLastModificationTime() > newest.getLastModificationTime())
            newest = f;
    if (newest == juce::File())
        return "(no log)";
    std::map<juce::String, int> counts;
    int events = 0;
    juce::StringArray lines;
    newest.readLines (lines);
    for (const auto& line : lines)
    {
        if (line.startsWith ("E,")) { ++events; continue; }
        if (! line.startsWith ("B,")) continue;
        const auto flags = line.fromLastOccurrenceOf (",", false, false);
        for (const auto& f : juce::StringArray::fromTokens (flags, " ", ""))
            if (f.isNotEmpty())
                ++counts[f];
    }
    juce::StringArray parts;
    for (const auto& [flag, n] : counts)
        parts.add (flag + "x" + juce::String (n));
    return parts.isEmpty() ? juce::String ("no flags") : parts.joinIntoString (" ");
}

// Runs `numBlocks` blocks. `script` may change each block's spec. The probe
// note is held from `noteOnBlock` to `noteOffBlock` unless the script sends
// its own MIDI (then pass -1 for both).
RunResult run (Context& ctx, int numBlocks, int defaultFrames, const Script& script,
               int noteOnBlock = 2, int noteOffBlock = -1, bool alsoNote2 = false)
{
    RunResult result;
    Host host;
    juce::File logDir;
    if (ctx.options.logDir != juce::File() && ctx.options.plugin == "dev")
    {
        logDir = ctx.options.logDir.getChildFile ("run-" + juce::String (juce::Random::getSystemRandom().nextInt (1000000)));
        logDir.createDirectory();
        setenv ("LOOPO2_DIAG_LOG_DIR", logDir.getFullPathName().toRawUTF8(), 1);
    }

    if (! host.open (ctx.desc, ctx.options.outOfProcess, result.error) || ! host.setPluginState (ctx.state))
    {
        result.ok = false;
        if (result.error.isEmpty()) result.error = "couldn't set state";
        host.close();
        return result;
    }

    std::vector<float> left ((size_t) 8192), right ((size_t) 8192);
    double trueSamples = 0.0;
    int checkFrom = -1;

    for (int block = 0; block < numBlocks; ++block)
    {
        BlockSpec spec = honest (trueSamples, defaultFrames);
        if (block == noteOnBlock)
        {
            spec.midi.push_back ({ 0x90, kProbeNote, 100, 0 });
            if (alsoNote2) spec.midi.push_back ({ 0x90, kProbeNote2, 100, 0 });
        }
        if (block == noteOffBlock)
        {
            spec.midi.push_back ({ 0x80, kProbeNote, 0, 0 });
            if (alsoNote2) spec.midi.push_back ({ 0x80, kProbeNote2, 0, 0 });
        }
        if (script)
            script (block, trueSamples, spec);

        if (spec.reinitBefore) { AudioUnitUninitialize (host.au); AudioUnitInitialize (host.au); }
        if (spec.resetBefore)  AudioUnitReset (host.au, kAudioUnitScope_Global, 0);

        host.current = spec;
        for (const auto& m : spec.midi)
            host.midi (m.status, m.d1, m.d2, m.offset);

        for (size_t i = 0; i < spec.busOrder.size(); ++i)
        {
            const int bus = spec.busOrder[i];
            const int frames = i < spec.busFrames.size() ? spec.busFrames[i] : spec.frames;
            // Fill with a marker first: if the AU doesn't write, we see it.
            std::fill (left.begin(), left.end(), 0.123f);
            std::fill (right.begin(), right.end(), 0.123f);
            const auto status = host.renderBus (bus, frames, spec.sampleTime, left.data(), right.data());
            auto* rec = bus == 0 ? &result.main : bus == 3 ? &result.bus4 : nullptr;
            if (status != noErr)
            {
                if (rec != nullptr) { ++rec->renderErrors; if (! spec.expectError) ++rec->unexpectedErrors; }
                if (ctx.options.verbose)
                    std::cout << "    block " << block << " bus " << bus << ": render error " << (int) status << "\n";
            }
            if (rec != nullptr)
            {
                rec->blockStarts.push_back ((int) rec->samples.size());
                rec->samples.insert (rec->samples.end(), left.begin(), left.begin() + frames);
            }
        }

        // The attack is a 1 ms ramp (a ramp isn't a pure sinusoid): start
        // checking 100 samples after the note-on, stop at the note-off.
        // (v1 starts a note at the next block boundary, so skip a block more.)
        if (block == noteOnBlock)   checkFrom = (int) result.main.samples.size() - spec.frames + 100 + (ctx.isV1 ? 2 * spec.frames : 0);
        if (block == noteOffBlock && checkFrom >= 0)
        {
            result.main.checkRanges.push_back ({ checkFrom, (int) result.main.samples.size() - spec.frames });
            result.bus4.checkRanges.push_back ({ checkFrom, (int) result.bus4.samples.size() - spec.frames });
            checkFrom = -1;
        }
        trueSamples += spec.frames;
        ++result.blocks;
    }
    if (checkFrom >= 0)
    {
        result.main.checkRanges.push_back ({ checkFrom, (int) result.main.samples.size() });
        result.bus4.checkRanges.push_back ({ checkFrom, (int) result.bus4.samples.size() });
    }

    host.close();
    if (logDir != juce::File())
    {
        unsetenv ("LOOPO2_DIAG_LOG_DIR");
        result.logFlags = readLogFlags (logDir);
    }
    return result;
}

void writeWav (const Context& ctx, const juce::String& name, const Recording& rec)
{
    if (ctx.options.wavDir == juce::File() || rec.samples.empty())
        return;
    ctx.options.wavDir.createDirectory();
    const auto file = ctx.options.wavDir.getChildFile (name + ".wav");
    file.deleteFile();
    juce::WavAudioFormat wav;
    if (auto out = file.createOutputStream())
        if (std::unique_ptr<juce::AudioFormatWriter> writer { wav.createWriterFor (out.release(), kSampleRate, 1, 24, {}, 0) })
        {
            const float* channels[] = { rec.samples.data() };
            writer->writeFromFloatArrays (channels, 1, (int) rec.samples.size());
        }
}

// Records an outcome. `expectD` / `expectR`: expected discontinuities and
// repeated blocks; -1 = "at least one" (a known weakness being demonstrated).
void report (Context& ctx, const juce::String& name, const juce::String& what, const RunResult& r,
             int expectD, int expectR, const juce::String& extra = {}, bool extraOk = true)
{
    Outcome o;
    o.name = name;
    o.what = what;
    if (! r.ok)
    {
        o.measured = "could not run: " + r.error;
        o.asExpected = false;
        ctx.outcomes.push_back (o);
        return;
    }
    const int d = r.main.discontinuities (omegaFor (kCycles1));
    const int rep = r.main.repeatedBlocks();
    auto want = [] (int e) { return e < 0 ? juce::String (">=1") : juce::String (e); };
    o.expectation = "breaks " + want (expectD) + ", repeated blocks " + want (expectR);
    o.measured = "breaks " + juce::String (d) + ", repeated blocks " + juce::String (rep)
                 + ", render errors " + juce::String (r.main.renderErrors)
                 + (extra.isNotEmpty() ? "; " + extra : juce::String());
    o.asExpected = (expectD < 0 ? d >= 1 : d == expectD) && (expectR < 0 ? rep >= 1 : rep == expectR)
                   && r.main.unexpectedErrors == 0 && extraOk;
    o.logFlags = r.logFlags;
    ctx.outcomes.push_back (o);
    writeWav (ctx, name, r.main);
}

//==============================================================================
// Scenarios. `fixed` = true when run against a build with this tree's fixes
// (the dev plugin); the installed 0.2.0 and v1 are judged against what they
// are known to do.
struct Scenario
{
    const char* name;
    const char* what;
    std::function<void (Context&, const Scenario&)> fn;
};

std::vector<int> allBuses (int n)
{
    std::vector<int> v;
    for (int i = 0; i < n; ++i) v.push_back (i);
    return v;
}

int busCountFor (Context& ctx)
{
    Host h;
    juce::String e;
    int n = 1;
    if (h.open (ctx.desc, ctx.options.outOfProcess, e))
        n = h.numBuses;
    h.close();
    return n;
}

std::vector<Scenario> makeScenarios()
{
    std::vector<Scenario> s;

    s.push_back ({ "steady", "honest host, 512-sample blocks, main bus only", [] (Context& ctx, const Scenario& sc)
    {
        report (ctx, sc.name, sc.what, run (ctx, 200, 512, nullptr), 0, 0);
    } });

    s.push_back ({ "all-buses", "honest host, every output bus pulled each block (same timestamp), two notes on two buses",
                   [] (Context& ctx, const Scenario& sc)
    {
        const int n = busCountFor (ctx);
        auto r = run (ctx, 200, 512, [n] (int, double, BlockSpec& b) { b.busOrder = allBuses (n); }, 2, -1, true);
        const int d4 = n > 3 ? r.bus4.discontinuities (omegaFor (kCycles2)) : 0;
        const float p4 = n > 3 ? r.bus4.peak (20000, 60000) : 0.5f;
        report (ctx, sc.name, sc.what, r, 0, 0,
                "output 7-8: breaks " + juce::String (d4) + ", peak " + juce::String (p4, 3),
                d4 == 0 && (n <= 3 || std::abs (p4 - 0.5f) < 0.01f));
    } });

    s.push_back ({ "buses-reverse-order", "every bus pulled each block, highest bus first", [] (Context& ctx, const Scenario& sc)
    {
        const int n = busCountFor (ctx);
        auto r = run (ctx, 200, 512, [n] (int, double, BlockSpec& b)
        {
            b.busOrder = allBuses (n);
            std::reverse (b.busOrder.begin(), b.busOrder.end());
        }, 2, -1, true);
        report (ctx, sc.name, sc.what, r, 0, 0);
    } });

    s.push_back ({ "block-size-flip", "block size alternates 256 / 1024 every 20 blocks (Logic: live track vs others)",
                   [] (Context& ctx, const Scenario& sc)
    {
        report (ctx, sc.name, sc.what, run (ctx, 300, 256, [] (int block, double, BlockSpec& b)
        {
            b.frames = (block / 20) % 2 == 0 ? 256 : 1024;
        }), 0, 0);
    } });

    s.push_back ({ "odd-block-sizes", "block size changes every block (1..1024)", [] (Context& ctx, const Scenario& sc)
    {
        juce::Random rng (7);
        report (ctx, sc.name, sc.what, run (ctx, 400, 256, [&rng] (int, double, BlockSpec& b)
        {
            b.frames = 1 + rng.nextInt (1024);
        }), 0, 0);
    } });

    s.push_back ({ "same-sample-time", "host repeats the render timestamp (mSampleTime) for 20 blocks while the position moves on",
                   [] (Context& ctx, const Scenario& sc)
    {
        // The AU SDK renders once per timestamp and serves later calls from
        // its cache. With several output buses the cache is the AU's own
        // buffer, so the caller gets the previous block again.
        const bool multiBus = busCountFor (ctx) > 1;
        auto r = run (ctx, 200, 512, [] (int block, double, BlockSpec& b)
        {
            if (block >= 100 && block < 120)
                b.sampleTime = 1.0e6 + 100 * 512;   // stuck timestamp
        });
        report (ctx, sc.name, sc.what, r, -1, multiBus ? -1 : 0);
    } });

    s.push_back ({ "frozen-position-playing", "host says playing, but ppq AND timeline sample stay the same for 40 blocks",
                   [] (Context& ctx, const Scenario& sc)
    {
        auto r = run (ctx, 200, 512, [] (int block, double, BlockSpec& b)
        {
            if (block >= 100 && block < 140)
            {
                const auto frozen = honest (100 * 512.0, 512);
                b.ppq = frozen.ppq;
                b.timelineSamples = frozen.timelineSamples;
            }
        });
        // Right behaviour: carry on through the freeze (no repeats, no break
        // going in), then one jump back to the host when it moves again...
        // except that here the host resumes exactly where we carried on to.
        const bool carriesOn = ctx.options.plugin == "dev" || ctx.isV1;
        report (ctx, sc.name, sc.what, r, carriesOn ? 0 : -1, carriesOn ? 0 : -1);
    } });

    s.push_back ({ "frozen-ppq-moving-time", "host says playing, ppq frozen for 40 blocks, timeline sample still moving",
                   [] (Context& ctx, const Scenario& sc)
    {
        auto r = run (ctx, 200, 512, [] (int block, double, BlockSpec& b)
        {
            if (block >= 100 && block < 140)
                b.ppq = honest (100 * 512.0, 512).ppq;
        });
        report (ctx, sc.name, sc.what, r, 0, 0);
    } });

    s.push_back ({ "playing-flag-flaps", "isPlaying alternates every 3 blocks; the reported position keeps advancing",
                   [] (Context& ctx, const Scenario& sc)
    {
        auto r = run (ctx, 200, 512, [] (int block, double, BlockSpec& b)
        {
            b.playing = (block / 3) % 2 == 0;
        });
        report (ctx, sc.name, sc.what, r, 0, 0);
    } });

    s.push_back ({ "stop-with-parked-playhead", "transport stops for 30 blocks (playhead parked where it stopped), then plays on from there",
                   [] (Context& ctx, const Scenario& sc)
    {
        // While stopped Loopo2 free-runs, so by the time play resumes it has
        // moved on 30 blocks and the host hasn't: one jump back, by design.
        auto r = run (ctx, 200, 512, [] (int block, double, BlockSpec& b)
        {
            const double stopAt = 100 * 512.0;
            if (block >= 100 && block < 130)
            {
                b.playing = false;
                const auto parked = honest (stopAt, 512);
                b.ppq = parked.ppq;
                b.timelineSamples = parked.timelineSamples;
            }
            else if (block >= 130)
            {
                const auto resumed = honest (stopAt + (block - 130) * 512.0, 512);
                b.ppq = resumed.ppq;
                b.timelineSamples = resumed.timelineSamples;
            }
        });
        report (ctx, sc.name, sc.what, r, 1, 0);
    } });

    s.push_back ({ "ppq-jitter-1-sample", "reported ppq is off by a random +-1 sample each block", [] (Context& ctx, const Scenario& sc)
    {
        juce::Random rng (3);
        auto r = run (ctx, 200, 512, [&rng] (int block, double, BlockSpec& b)
        {
            if (block >= 50)
                b.ppq += (rng.nextDouble() * 2.0 - 1.0) * kBeatsPerSample;
        });
        // v1 reads the timeline sample, which this scenario leaves exact; v2
        // counts samples and ignores errors this small.
        report (ctx, sc.name, sc.what, r, 0, 0);
    } });

    s.push_back ({ "ppq-rounded-up-15360", "reported ppq is rounded up to 1/15360 beat (what Logic 10.7.7 does)", [] (Context& ctx, const Scenario& sc)
    {
        auto r = run (ctx, 200, 512, [] (int block, double, BlockSpec& b)
        {
            if (block >= 50)
                b.ppq = std::ceil (b.ppq * 15360.0 - 1.0e-9) / 15360.0;
        });
        report (ctx, sc.name, sc.what, r, 0, 0);
    } });

    s.push_back ({ "ppq-rounded-960", "reported ppq is rounded to 1/960 beat (a host with tick resolution)", [] (Context& ctx, const Scenario& sc)
    {
        auto r = run (ctx, 200, 512, [] (int block, double, BlockSpec& b)
        {
            if (block >= 50)
                b.ppq = std::round (b.ppq * 960.0) / 960.0;
        });
        report (ctx, sc.name, sc.what, r, ctx.isV1 ? 0 : -1, 0);
    } });

    s.push_back ({ "cycle-wrap-4-beats", "position jumps back 4 beats every 4 beats (a one-bar cycle)", [] (Context& ctx, const Scenario& sc)
    {
        // The loop is 4 beats, so a 4-beat cycle is seamless.
        auto r = run (ctx, 600, 441, [] (int, double trueSamples, BlockSpec& b)
        {
            const double beat = 8.0 + std::fmod (trueSamples * kBeatsPerSample, 4.0);
            b.ppq = beat;
            b.timelineSamples = beat / kBeatsPerSample;
        });
        report (ctx, sc.name, sc.what, r, 0, 0);
    } });

    s.push_back ({ "reset-mid-note", "AudioUnitReset while a note is held (hosts do this on locate/stop/bypass)", [] (Context& ctx, const Scenario& sc)
    {
        auto r = run (ctx, 200, 512, [] (int block, double, BlockSpec& b) { b.resetBefore = block == 100; });
        const float after = r.main.peak (120 * 512, 200 * 512);
        report (ctx, sc.name, sc.what, r, 0, 0, "held note after reset: peak " + juce::String (after, 3), true);
    } });

    s.push_back ({ "reinit-mid-note", "Uninitialize + Initialize while a note is held", [] (Context& ctx, const Scenario& sc)
    {
        auto r = run (ctx, 200, 512, [] (int block, double, BlockSpec& b) { b.reinitBefore = block == 100; });
        const float after = r.main.peak (120 * 512, 200 * 512);
        // Voices are cleared, so the note is cut (a break) and stays silent.
        report (ctx, sc.name, sc.what, r, ctx.isV1 ? 0 : 1, 0, "held note after re-initialise: peak " + juce::String (after, 3), true);
    } });

    s.push_back ({ "too-many-frames", "one render call asks for more frames than MaximumFramesPerSlice", [] (Context& ctx, const Scenario& sc)
    {
        auto r = run (ctx, 200, 512, [] (int block, double, BlockSpec& b)
        {
            if (block == 100) { b.frames = 2048; b.expectError = true; }
        });
        // The AU refuses that block; our buffer keeps the 0.123 marker, which
        // the recurrence check sees as a break at each edge.
        report (ctx, sc.name, sc.what, r, -1, 0, "errors " + juce::String (r.main.renderErrors), r.main.renderErrors == 1);
    } });

    s.push_back ({ "note-off-then-silence", "note released: output must be silent 0.2 s later", [] (Context& ctx, const Scenario& sc)
    {
        auto r = run (ctx, 200, 512, nullptr, 2, 60);
        const float tail = r.main.peak (60 * 512 + 8820, 200 * 512);
        report (ctx, sc.name, sc.what, r, 0, 0, "peak after release: " + juce::String (tail, 6), tail < 1.0e-6f);
    } });

    s.push_back ({ "all-notes-off", "CC 123 instead of a note-off: output must go silent", [] (Context& ctx, const Scenario& sc)
    {
        auto r = run (ctx, 200, 512, [] (int block, double, BlockSpec& b)
        {
            if (block == 60) b.midi.push_back ({ 0xB0, 123, 0, 0 });
        });
        r.main.checkRanges = { { 2 * 512 + 100, 60 * 512 } };
        const float tail = r.main.peak (60 * 512 + 8820, 200 * 512);
        report (ctx, sc.name, sc.what, r, 0, 0, "peak after CC123: " + juce::String (tail, 6), ctx.isV1 || tail < 1.0e-6f);
    } });

    s.push_back ({ "state-calls-while-rendering", "another thread saves state, restores it and sets a parameter while audio renders",
                   [] (Context& ctx, const Scenario& sc)
    {
        // Can't use run(): the other thread needs the AU. A restore swaps the
        // loop table, which is allowed to click once; nothing may crash, hang,
        // produce NaN or leave a stuck or silent note.
        Host host;
        juce::String error;
        RunResult r;
        if (! host.open (ctx.desc, ctx.options.outOfProcess, error) || ! host.setPluginState (ctx.state))
        {
            r.ok = false; r.error = error;
            host.close();
            report (ctx, sc.name, sc.what, r, 0, 0);
            return;
        }
        std::atomic<bool> stop { false };
        std::atomic<int> saves { 0 }, restores { 0 };
        std::thread other ([&]
        {
            int i = 0;
            while (! stop.load())
            {
                if (host.saveState() > 0) ++saves;
                if (++i % 4 == 0 && host.setPluginState (ctx.state)) ++restores;
                AudioUnitSetParameter (host.au, 0, kAudioUnitScope_Global, 0, 0.5f, 0);
                std::this_thread::sleep_for (std::chrono::milliseconds (1));
            }
        });
        std::vector<float> left (1024), right (1024);
        bool finite = true;
        double trueSamples = 0.0;
        float lastPeak = 0.0f;
        for (int block = 0; block < 2000; ++block)
        {
            host.current = honest (trueSamples, 256);
            if (block == 2) host.midi (0x90, kProbeNote, 100, 0);
            if (host.renderBus (0, 256, host.current.sampleTime, left.data(), right.data()) != noErr)
                ++r.main.unexpectedErrors;
            lastPeak = 0.0f;
            for (int i = 0; i < 256; ++i)
            {
                finite = finite && std::isfinite (left[(size_t) i]) && std::abs (left[(size_t) i]) < 4.0f;
                lastPeak = juce::jmax (lastPeak, std::abs (left[(size_t) i]));
            }
            trueSamples += 256;
            std::this_thread::sleep_for (std::chrono::microseconds (200));
        }
        stop = true;
        other.join();
        host.close();
        r.blocks = 2000;
        report (ctx, sc.name, sc.what, r, 0, 0,
                juce::String (saves.load()) + " saves, " + juce::String (restores.load()) + " restores, output finite: "
                    + (finite ? "yes" : "NO") + ", note still sounding: " + (lastPeak > 0.1f ? "yes" : "NO"),
                finite && lastPeak > 0.1f && saves.load() > 0);
    } });

    s.push_back ({ "eight-instances-eight-threads", "8 instances rendered at once from 8 threads", [] (Context& ctx, const Scenario& sc)
    {
        std::vector<std::thread> threads;
        std::atomic<int> totalBreaks { 0 }, failures { 0 };
        std::mutex contextLock;
        for (int t = 0; t < 8; ++t)
            threads.emplace_back ([&]
            {
                Host host;
                juce::String error;
                bool opened;
                {
                    std::lock_guard<std::mutex> lock (contextLock);   // hosts open plugins one at a time
                    opened = host.open (ctx.desc, ctx.options.outOfProcess, error) && host.setPluginState (ctx.state);
                }
                if (! opened) { ++failures; host.close(); return; }
                Recording rec;
                std::vector<float> left (1024), right (1024);
                double trueSamples = 0.0;
                for (int block = 0; block < 400; ++block)
                {
                    host.current = honest (trueSamples, 512);
                    if (block == 2) host.midi (0x90, kProbeNote, 100, 0);
                    if (host.renderBus (0, 512, host.current.sampleTime, left.data(), right.data()) != noErr)
                        ++failures;
                    rec.samples.insert (rec.samples.end(), left.begin(), left.begin() + 512);
                    trueSamples += 512;
                }
                rec.checkRanges = { { 2 * 512 + 100, 400 * 512 } };
                totalBreaks += rec.discontinuities (omegaFor (kCycles1));
                std::lock_guard<std::mutex> lock (contextLock);
                host.close();
            });
        for (auto& t : threads) t.join();
        RunResult r;
        report (ctx, sc.name, sc.what, r, 0, 0,
                "breaks across all instances: " + juce::String (totalBreaks.load()) + ", failures: " + juce::String (failures.load()),
                totalBreaks.load() == 0 && failures.load() == 0);
    } });

    s.push_back ({ "thread-hopping", "every block is rendered from a different thread", [] (Context& ctx, const Scenario& sc)
    {
        Host host;
        juce::String error;
        RunResult r;
        if (! host.open (ctx.desc, ctx.options.outOfProcess, error) || ! host.setPluginState (ctx.state))
        {
            r.ok = false; r.error = error;
            host.close();
            report (ctx, sc.name, sc.what, r, 0, 0);
            return;
        }
        std::vector<float> left (1024), right (1024);
        double trueSamples = 0.0;
        for (int block = 0; block < 200; ++block)
        {
            std::thread ([&]
            {
                host.current = honest (trueSamples, 512);
                if (block == 2) host.midi (0x90, kProbeNote, 100, 0);
                if (host.renderBus (0, 512, host.current.sampleTime, left.data(), right.data()) != noErr)
                    ++r.main.unexpectedErrors;
            }).join();
            r.main.blockStarts.push_back ((int) r.main.samples.size());
            r.main.samples.insert (r.main.samples.end(), left.begin(), left.begin() + 512);
            trueSamples += 512;
        }
        r.main.checkRanges = { { 2 * 512 + 100, 200 * 512 } };
        host.close();
        report (ctx, sc.name, sc.what, r, 0, 0);
    } });

    return s;
}

//==============================================================================
// Timing: how long does one AudioUnitRender round trip take, and how does it
// grow with the number of buses pulled? (Matters out of process, where every
// call crosses to the helper and back.)
void timing (Context& ctx, bool paced)
{
    Host host;
    juce::String error;
    if (! host.open (ctx.desc, ctx.options.outOfProcess, error) || ! host.setPluginState (ctx.state))
    {
        std::cout << "timing: could not open: " << error << "\n";
        host.close();
        return;
    }
    std::vector<float> left (1024), right (1024);
    double trueSamples = 0.0;
    host.midi (0x90, kProbeNote, 100, 0);
    for (int pass = 0; pass < 2; ++pass)
    {
        const int buses = pass == 0 ? 1 : host.numBuses;
        std::vector<double> micros;
        int errors = 0;
        const auto start = std::chrono::steady_clock::now();
        const int numBlocks = paced ? 1500 : 4000;
        for (int block = 0; block < numBlocks; ++block)
        {
            // Paced: one block every 5.8 ms, like a live track, so every call
            // has to wake the plugin's side up again.
            if (paced)
                std::this_thread::sleep_until (start + std::chrono::microseconds ((long long) (block * 256.0 / kSampleRate * 1.0e6)));
            host.current = honest (trueSamples, 256);
            const auto t0 = juce::Time::getHighResolutionTicks();
            for (int bus = 0; bus < buses; ++bus)
                if (host.renderBus (bus, 256, host.current.sampleTime, left.data(), right.data()) != noErr)
                    ++errors;
            micros.push_back (1.0e6 * juce::Time::highResolutionTicksToSeconds (juce::Time::getHighResolutionTicks() - t0));
            trueSamples += 256;
        }
        std::sort (micros.begin(), micros.end());
        std::cout << "timing" << (paced ? " (real-time pace)" : " (back to back)") << ": " << buses << " bus(es) per 256-sample block (5805 us of audio): median "
                  << juce::String (micros[micros.size() / 2], 1) << " us, 99% "
                  << juce::String (micros[micros.size() * 99 / 100], 1) << " us, max "
                  << juce::String (micros.back(), 1) << " us, render errors " << errors << "\n";
    }
    host.close();
}

//==============================================================================
// What does the host get when the helper process doesn't answer in time?
// Loads the installed plugin out of process, holds a note, freezes the helper
// (SIGSTOP; a process this tool started) for a while, and reports what each
// AudioUnitRender call returned and left in the buffer.
std::vector<int> helperPids()
{
    std::vector<int> pids;
    juce::ChildProcess p;
    if (p.start ("/usr/bin/pgrep AUHostingServiceXPC"))
        for (const auto& line : juce::StringArray::fromLines (p.readAllProcessOutput()))
            if (line.trim().isNotEmpty())
                pids.push_back (line.trim().getIntValue());
    return pids;
}

int stallTest (Context& ctx, bool realtime)
{
    const auto before = helperPids();
    if (! before.empty())
    {
        std::cout << "stall test: an AUHostingService is already running (another host?); not touching it\n";
        return 2;
    }
    Host host;
    juce::String error;
    if (! host.open (ctx.desc, true, error) || ! host.setPluginState (ctx.state))
    {
        std::cout << "stall test: could not open: " << error << "\n";
        host.close();
        return 2;
    }
    const auto after = helperPids();
    if (after.size() != 1)
    {
        std::cout << "stall test: expected exactly one helper process, found " << after.size() << "\n";
        host.close();
        return 2;
    }
    const int helper = after[0];
    std::cout << "stall test: helper pid " << helper << "\n";

    std::vector<float> left (1024), right (1024), previous (1024, 0.0f);
    Recording rec;
    double trueSamples = 0.0;
    const auto start = std::chrono::steady_clock::now();
    std::map<juce::String, int> during;
    std::thread thawer;
    if (realtime)
    {
        // A time-constraint thread, like a host's audio thread.
        mach_timebase_info_data_t tb;
        mach_timebase_info (&tb);
        const auto toTicks = [&] (double ms) { return (uint32_t) (ms * 1.0e6 * tb.denom / tb.numer); };
        thread_time_constraint_policy_data_t policy { toTicks (5.8), toTicks (1.0), toTicks (5.8), 1 };
        const auto kr = thread_policy_set (pthread_mach_thread_np (pthread_self()), THREAD_TIME_CONSTRAINT_POLICY,
                                           (thread_policy_t) &policy, THREAD_TIME_CONSTRAINT_POLICY_COUNT);
        std::cout << "stall test: real-time render thread: " << (kr == KERN_SUCCESS ? "yes" : "FAILED") << "\n";
    }
    double worstCallMs = 0.0;
    int firstGoodAfter = -1;
    for (int block = 0; block < 900; ++block)
    {
        std::this_thread::sleep_until (start + std::chrono::microseconds ((long long) (block * 256.0 / kSampleRate * 1.0e6)));
        if (block == 300)
        {
            // Freeze the helper for ~0.46 s. The thaw comes from another
            // thread: this one may be stuck inside AudioUnitRender meanwhile.
            kill (helper, SIGSTOP);
            thawer = std::thread ([helper] { std::this_thread::sleep_for (std::chrono::milliseconds (464)); kill (helper, SIGCONT); });
        }
        host.current = honest (trueSamples, 256);
        if (block == 2)   host.midi (0x90, kProbeNote, 100, 0);
        if (block == 700) host.midi (0x80, kProbeNote, 0, 0);
        std::fill (left.begin(), left.end(), 0.123f);
        const auto t0 = juce::Time::getHighResolutionTicks();
        const auto status = host.renderBus (0, 256, host.current.sampleTime, left.data(), right.data());
        const double ms = 1000.0 * juce::Time::highResolutionTicksToSeconds (juce::Time::getHighResolutionTicks() - t0);

        bool marker = true, same = true, silent = true;
        for (int i = 0; i < 256; ++i)
        {
            marker = marker && juce::exactlyEqual (left[(size_t) i], 0.123f);
            same = same && juce::exactlyEqual (left[(size_t) i], previous[(size_t) i]);
            silent = silent && std::abs (left[(size_t) i]) < 1.0e-7f;
        }
        if (block >= 300 && block < 380)
        {
            worstCallMs = juce::jmax (worstCallMs, ms);
            ++during["status " + juce::String ((int) status) + ", buffer "
                     + (marker ? "untouched" : silent ? "silent" : same ? "same as the previous block" : "new audio")];
        }
        else if (block >= 380 && firstGoodAfter < 0 && status == noErr && ! marker && ! silent && ! same)
            firstGoodAfter = block - 380;
        if (block >= 380 && block < 400 && ctx.options.verbose)
            std::cout << "  block +" << (block - 380) << " after resume: status " << (int) status << ", "
                      << juce::String (ms, 2) << " ms, " << (marker ? "untouched" : silent ? "silent" : same ? "same as previous" : "new audio") << "\n";
        std::copy (left.begin(), left.begin() + 256, previous.begin());
        rec.blockStarts.push_back ((int) rec.samples.size());
        rec.samples.insert (rec.samples.end(), left.begin(), left.begin() + 256);
        trueSamples += 256;
    }
    for (const auto& [what, n] : during)
        std::cout << "stall test: while the helper was frozen: " << n << " blocks returned " << what << "\n";
    std::cout << "stall test: longest AudioUnitRender call while frozen: " << juce::String (worstCallMs, 1) << " ms\n";
    std::cout << "stall test: first good block " << firstGoodAfter << " blocks after the helper resumed\n";
    rec.checkRanges = { { 400 * 256, 700 * 256 } };
    std::cout << "stall test: breaks from 20 blocks after the resume to the note-off: " << rec.discontinuities (omegaFor (kCycles1)) << "\n";
    std::cout << "stall test: peak 0.2 s after the note-off: " << juce::String (rec.peak (700 * 256 + 8820, 900 * 256), 6) << "\n";
    writeWav (ctx, "stall-test", rec);
    if (thawer.joinable())
        thawer.join();
    host.close();
    return 0;
}

//==============================================================================
// Does work on one instance disturb another that is playing? In Logic every
// Loopo2 lives in the same helper process, so one instance being created,
// restored (decoding its loops) or saved shares a process with the ones that
// are rendering. Instance A plays at a real-time pace on a real-time thread;
// the main thread meanwhile creates instance B, restores a big state into it,
// saves it and destroys it, over and over.
juce::MemoryBlock makeBigState (int numLoops)
{
    loopo2::state::Snapshot snap;
    snap.presetName = "big";
    juce::Random random (1234);
    for (int i = 0; i < numLoops; ++i)
    {
        juce::AudioBuffer<float> noise (2, kLoopSamples);
        for (int ch = 0; ch < 2; ++ch)
            for (int n = 0; n < kLoopSamples; ++n)
                noise.setSample (ch, n, random.nextFloat() - 0.5f);
        const auto loop = loopo2::makeLoopFromAudio (noise, kSampleRate, "noise" + juce::String (i));
        loopo2::state::LoopEntry e;
        e.note = 20 + i;
        e.name = loop.sample->name;
        e.flac = loop.sample->flacData;
        snap.loops.push_back (std::move (e));
    }
    return loopo2::state::serialize (snap);
}

int neighbourTest (Context& ctx)
{
    const auto bigState = makeBigState (40);
    std::cout << "neighbour test: big state " << juce::String ((double) bigState.getSize() / 1048576.0, 1) << " MB, 40 loops\n";

    Host a;
    juce::String error;
    if (! a.open (ctx.desc, ctx.options.outOfProcess, error) || ! a.setPluginState (ctx.state))
    {
        std::cout << "neighbour test: could not open: " << error << "\n";
        a.close();
        return 2;
    }

    std::atomic<int> phase { 0 };       // 0 quiet, 1 neighbour busy, 2 done
    std::atomic<int> currentOp { 0 };   // round * 10 + (1 create, 2 restore, 3 save, 4 destroy)
    std::vector<std::pair<int, double>> slowCalls;   // op when the call started, ms
    const juce::String mode = juce::SystemStats::getEnvironmentVariable ("HOSTSIM_NEIGHBOUR", "all");
    struct Stats { std::vector<double> ms; int errors = 0; };
    Stats quiet, busy;
    Recording rec;
    std::thread renderThread ([&]
    {
        mach_timebase_info_data_t tb;
        mach_timebase_info (&tb);
        const auto toTicks = [&] (double ms) { return (uint32_t) (ms * 1.0e6 * tb.denom / tb.numer); };
        thread_time_constraint_policy_data_t policy { toTicks (5.8), toTicks (1.0), toTicks (5.8), 1 };
        thread_policy_set (pthread_mach_thread_np (pthread_self()), THREAD_TIME_CONSTRAINT_POLICY,
                           (thread_policy_t) &policy, THREAD_TIME_CONSTRAINT_POLICY_COUNT);
        std::vector<float> left (1024), right (1024);
        double trueSamples = 0.0;
        const auto start = std::chrono::steady_clock::now();
        for (int block = 0; phase.load() != 2; ++block)
        {
            std::this_thread::sleep_until (start + std::chrono::microseconds ((long long) (block * 256.0 / kSampleRate * 1.0e6)));
            a.current = honest (trueSamples, 256);
            if (block == 2) a.midi (0x90, kProbeNote, 100, 0);
            const int opAtStart = currentOp.load();
            const auto t0 = juce::Time::getHighResolutionTicks();
            const auto status = a.renderBus (0, 256, a.current.sampleTime, left.data(), right.data());
            const double ms = 1000.0 * juce::Time::highResolutionTicksToSeconds (juce::Time::getHighResolutionTicks() - t0);
            if (ms > 1.0)
                slowCalls.push_back ({ opAtStart, ms });
            auto& stats = phase.load() == 0 ? quiet : busy;
            stats.ms.push_back (ms);
            stats.errors += status != noErr ? 1 : 0;
            rec.blockStarts.push_back ((int) rec.samples.size());
            rec.samples.insert (rec.samples.end(), left.begin(), left.begin() + 256);
            trueSamples += 256;
        }
    });

    std::this_thread::sleep_for (std::chrono::seconds (3));
    phase = 1;
    int rounds = 0;
    double restoreMs = 0.0;
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds (6);
    while (std::chrono::steady_clock::now() < until)
    {
        Host b;
        juce::String e2;
        currentOp = rounds * 10 + 1;
        if (! b.open (ctx.desc, ctx.options.outOfProcess, e2))
        {
            std::cout << "neighbour test: could not open the second instance: " << e2 << "\n";
            break;
        }
        if (mode != "create")
        {
            currentOp = rounds * 10 + 2;
            const auto t0 = juce::Time::getHighResolutionTicks();
            b.setPluginState (ctx.isV1 ? ctx.state : bigState);
            restoreMs = 1000.0 * juce::Time::highResolutionTicksToSeconds (juce::Time::getHighResolutionTicks() - t0);
            currentOp = rounds * 10 + 3;
            b.saveState();
        }
        else
            std::this_thread::sleep_for (std::chrono::milliseconds (100));
        currentOp = rounds * 10 + 4;
        b.close();
        currentOp = rounds * 10 + 5;
        std::this_thread::sleep_for (std::chrono::milliseconds (50));
        ++rounds;
    }
    phase = 2;
    renderThread.join();

    auto report = [] (const char* name, Stats& st)
    {
        std::sort (st.ms.begin(), st.ms.end());
        const auto n = st.ms.size();
        if (n == 0) return;
        const auto over = [&] (double limit) { return (int) std::count_if (st.ms.begin(), st.ms.end(), [&] (double v) { return v > limit; }); };
        std::cout << "neighbour test: " << name << ": " << n << " blocks of 256 (5.8 ms each); render call median "
                  << juce::String (st.ms[n / 2] * 1000.0, 1) << " us, 99.9% " << juce::String (st.ms[n * 999 / 1000] * 1000.0, 1)
                  << " us, max " << juce::String (st.ms[n - 1], 2) << " ms; over 1 ms: " << over (1.0)
                  << ", over 5.8 ms (a dropout in a live host): " << over (5.8) << ", errors " << st.errors << "\n";
    };
    report ("nothing else happening", quiet);
    report ("another instance created/restored/saved/destroyed", busy);
    std::cout << "neighbour test: " << rounds << " rounds; last restore took " << juce::String (restoreMs, 0) << " ms\n";
    for (const auto& [op, ms] : slowCalls)
    {
        static const char* names[] = { "before the first round", "creating the instance", "restoring its state", "saving its state", "destroying it", "idle after destroying it" };
        std::cout << "neighbour test: a render call took " << juce::String (ms, 1) << " ms; it began in round " << (op / 10 + 1)
                  << " while: " << names[juce::jlimit (0, 5, op % 10)] << "\n";
    }
    rec.checkRanges = { { 10 * 256, (int) rec.samples.size() } };
    std::cout << "neighbour test: breaks in the playing instance's audio: " << rec.discontinuities (omegaFor (kCycles1)) << "\n";
    a.close();
    return 0;
}

} // namespace

//==============================================================================
int main (int argc, char* argv[])
{
    juce::ScopedJuceInitialiser_GUI juceInit;
    Context ctx;
    juce::String only;
    bool list = false, doTiming = false, paced = false, doStall = false, realtimeThread = false, doNeighbour = false;

    for (int i = 1; i < argc; ++i)
    {
        const juce::String a (argv[i]);
        auto next = [&] { return i + 1 < argc ? juce::String (argv[++i]) : juce::String(); };
        if (a == "--plugin")         ctx.options.plugin = next();
        else if (a == "--oop")       ctx.options.outOfProcess = true;
        else if (a == "--scenario")  only = next();
        else if (a == "--list")      list = true;
        else if (a == "--timing")    doTiming = true;
        else if (a == "--paced")     { doTiming = true; paced = true; }
        else if (a == "--stall-test") doStall = true;
        else if (a == "--realtime")  realtimeThread = true;
        else if (a == "--neighbour-test") doNeighbour = true;
        else if (a == "--verbose")   ctx.options.verbose = true;
        else if (a == "--log-dir")   ctx.options.logDir = juce::File::getCurrentWorkingDirectory().getChildFile (next());
        else if (a == "--wav")       ctx.options.wavDir = juce::File::getCurrentWorkingDirectory().getChildFile (next());
        else { std::cerr << "unknown option " << a << "\n"; return 2; }
    }

    const auto scenarios = makeScenarios();
    if (list)
    {
        for (const auto& s : scenarios)
            std::cout << s.name << ": " << s.what << "\n";
        return 0;
    }

    ctx.desc.componentType = kAudioUnitType_MusicDevice;
    ctx.desc.componentManufacturer = 'Mrtl';
    if (ctx.options.plugin == "dev")
    {
        // This build's identity: Loopo2Dev, or Loopo2 in a --release build.
        ctx.desc.componentSubType = (OSType) juce::ByteOrder::bigEndianInt (LOOPO2_PLUGIN_CODE);
        juce::String error;
        bool alsoInstalled = false;
       #ifdef LOOPO2_BUILT_AU
        if (! loopo2::render::registerAudioUnitInProcess (juce::File (LOOPO2_BUILT_AU), error, alsoInstalled))
        {
            std::cerr << "can't register the dev AU: " << error << "\n";
            return 2;
        }
       #endif
        if (alsoInstalled)
            std::cerr << "warning: a plugin with this identity is installed; it may be used instead of this build\n";
        if (ctx.options.outOfProcess)
        {
            std::cerr << "--oop needs an installed plugin (the helper process can't see this build)\n";
            return 2;
        }
    }
    else if (ctx.options.plugin == "installed")
    {
        ctx.desc.componentSubType = 'Lop2';
    }
    else if (ctx.options.plugin == "v1")
    {
        ctx.desc.componentSubType = 'Pp2g';
        ctx.desc.componentManufacturer = 'Manu';
        ctx.isV1 = true;
    }
    else
    {
        std::cerr << "--plugin must be dev, installed or v1\n";
        return 2;
    }

    if (ctx.isV1)
    {
        // v1 loads a folder of files from C2 up; its state is just the path.
        const auto dir = juce::File::getSpecialLocation (juce::File::tempDirectory).getChildFile ("loopo2-hostsim-v1-bank");
        dir.deleteRecursively();
        dir.createDirectory();
        juce::WavAudioFormat wav;
        const auto sine = makeSine (kCycles1, 0.5f);
        if (auto out = dir.getChildFile ("a.wav").createOutputStream())
            if (std::unique_ptr<juce::AudioFormatWriter> writer { wav.createWriterFor (out.release(), kSampleRate, 1, 24, {}, 0) })
                writer->writeFromAudioSampleBuffer (sine, 0, sine.getNumSamples());
        juce::XmlElement xml ("PLUGIN_PARAMS2");
        xml.setAttribute ("loopBankPathParam", dir.getFullPathName());
        juce::AudioProcessor::copyXmlToBinary (xml, ctx.state);
    }
    else
    {
        ctx.state = makeLoopo2State();
    }

    std::cout << "loopo2-hostsim: plugin " << ctx.options.plugin
              << (ctx.options.outOfProcess || doStall ? ", out of process (AUHostingService)" : ", in process") << "\n";

    if (doTiming)
    {
        timing (ctx, paced);
        return 0;
    }
    if (doNeighbour)
        return neighbourTest (ctx);
    if (doStall)
    {
        if (ctx.options.plugin == "dev")
        {
            std::cerr << "--stall-test needs --plugin installed or v1\n";
            return 2;
        }
        return stallTest (ctx, realtimeThread);
    }

    bool found = false;
    for (const auto& s : scenarios)
    {
        if (only.isNotEmpty() && only != s.name)
            continue;
        found = true;
        s.fn (ctx, s);
        const auto& o = ctx.outcomes.back();
        std::cout << (o.asExpected ? "  ok       " : "  MISMATCH ") << o.name << "\n"
                  << "             " << o.what << "\n"
                  << "             expected: " << o.expectation << "\n"
                  << "             measured: " << o.measured << "\n";
        if (o.logFlags.isNotEmpty())
            std::cout << "             plugin log: " << o.logFlags << "\n";
    }
    if (! found)
    {
        std::cerr << "no scenario named " << only << " (try --list)\n";
        return 2;
    }

    int mismatches = 0;
    for (const auto& o : ctx.outcomes)
        mismatches += o.asExpected ? 0 : 1;
    std::cout << ctx.outcomes.size() << " scenario(s), " << mismatches << " not as expected\n";
    return mismatches == 0 ? 0 : 1;
}
