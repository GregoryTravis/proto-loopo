#pragma once

#include <juce_audio_formats/juce_audio_formats.h>
#include <memory>
#include <vector>

namespace loopo2
{

// One loaded loop. Immutable once created and shared between threads via
// shared_ptr<const LoopSample>, so it's only ever freed off the audio thread
// (see PluginProcessor's table handoff).
//
// The stored form is FLAC (embedded in the plugin state). `audio` is always
// decoded *from that FLAC*, so what plays is bit-identical before and after a
// save/reload.
struct LoopSample
{
    juce::AudioBuffer<float> audio;   // 1 or 2 channels
    double sourceSampleRate = 44100.0;
    juce::String name;                // file name without extension, for display
    juce::String originalPath;        // full path when first loaded; may no longer exist
    juce::MemoryBlock flacData;
    // Waveform overview for the editor: peak level (0..1+, all channels) of
    // kOverviewPoints equal slices of the loop. Empty for test-made loops.
    static constexpr int kOverviewPoints = 256;
    std::vector<float> overview;

    int getNumSamples() const noexcept  { return audio.getNumSamples(); }
    int getNumChannels() const noexcept { return audio.getNumChannels(); }
};

using LoopSamplePtr = std::shared_ptr<const LoopSample>;

struct LoopLoadResult
{
    LoopSamplePtr sample;   // null on failure
    juce::String error;
};

// Longest loop we accept. A loop is one bar, so this is very generous.
constexpr double kMaxLoopSeconds = 600.0;
// FLAC bit depth used for storage. Float sources are quantized to this.
constexpr int kStoredBitDepth = 24;

// Shared, lazily-created manager with the basic formats (wav, aiff, flac,
// ogg, mp3 where available). Safe to use from any non-audio thread.
juce::AudioFormatManager& getAudioFormatManager();

// Peak level new files are normalized to when first loaded (0 dBFS).
constexpr float kNormalizePeak = 1.0f;
// Files quieter than this (about -120 dBFS) are treated as silence, not boosted.
constexpr float kSilenceThreshold = 1.0e-6f;

// Scales all channels by the same gain so the loudest sample hits
// kNormalizePeak. Returns the gain applied (1 for silence).
float normalizePeak (juce::AudioBuffer<float>& audio);

// Reads any supported audio file, normalizes it (once, at first load),
// encodes it to FLAC, and decodes it again.
// `normalize` = false is for comparisons with v1 (which didn't normalize).
LoopLoadResult loadLoopFromFile (const juce::File& file, bool normalize = true);

// Rebuilds a loop from stored FLAC bytes (used when restoring state).
LoopLoadResult loadLoopFromFlac (const juce::MemoryBlock& flac,
                                 const juce::String& name,
                                 const juce::String& originalPath);

// Builds a loop straight from audio (tests, fixtures). Goes through FLAC too,
// so the result behaves exactly like a file-loaded loop.
LoopLoadResult makeLoopFromAudio (const juce::AudioBuffer<float>& audio,
                                  double sampleRate,
                                  const juce::String& name);

// Writes the loop's FLAC bytes to a file (used for dragging a loop out when
// the original file is gone).
bool writeLoopAsFlac (const LoopSample& sample, const juce::File& destination);

// Fills `overview` from `audio` (done for every loop when it's built).
void computeOverview (LoopSample& sample);

// True if `file` has an extension our format manager can read.
bool isSupportedAudioFile (const juce::File& file);

} // namespace loopo2
