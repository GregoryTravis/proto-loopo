#include "LoopSample.h"

namespace loopo2
{

juce::AudioFormatManager& getAudioFormatManager()
{
    static const std::unique_ptr<juce::AudioFormatManager> manager = []
    {
        auto m = std::make_unique<juce::AudioFormatManager>();
        m->registerBasicFormats();
        return m;
    }();
    return *manager;
}

bool isSupportedAudioFile (const juce::File& file)
{
    auto& fm = getAudioFormatManager();
    for (int i = 0; i < fm.getNumKnownFormats(); ++i)
        if (fm.getKnownFormat (i)->canHandleFile (file))
            return true;
    return false;
}

namespace
{
    // Encodes up to the first two channels of `audio` as FLAC.
    bool encodeFlac (const juce::AudioBuffer<float>& audio, double sampleRate, juce::MemoryBlock& out)
    {
        juce::FlacAudioFormat flac;
        out.reset();
        auto* stream = new juce::MemoryOutputStream (out, false);

        const auto numChannels = (unsigned int) juce::jmin (2, audio.getNumChannels());
        std::unique_ptr<juce::AudioFormatWriter> writer (
            flac.createWriterFor (stream, sampleRate, numChannels, kStoredBitDepth, {}, 0));

        if (writer == nullptr)
        {
            delete stream;   // not taken over on failure
            return false;
        }

        return writer->writeFromAudioSampleBuffer (audio, 0, audio.getNumSamples());
        // writer (and the stream) flush on destruction
    }

    LoopLoadResult decodeFlac (const juce::MemoryBlock& flacBytes,
                               const juce::String& name,
                               const juce::String& originalPath)
    {
        juce::FlacAudioFormat flac;
        std::unique_ptr<juce::AudioFormatReader> reader (
            flac.createReaderFor (new juce::MemoryInputStream (flacBytes, false), true));

        if (reader == nullptr)
            return { nullptr, "Stored audio for \"" + name + "\" is not valid FLAC" };

        if (! (reader->sampleRate >= 1000.0 && reader->sampleRate <= 768000.0))
            return { nullptr, "Stored audio for \"" + name + "\" has an impossible sample rate" };

        if (reader->numChannels < 1 || reader->numChannels > 8)
            return { nullptr, "Stored audio for \"" + name + "\" has an impossible channel count" };

        if (reader->lengthInSamples <= 0)
            return { nullptr, "\"" + name + "\" is empty" };

        if ((double) reader->lengthInSamples > kMaxLoopSeconds * reader->sampleRate)
            return { nullptr, "\"" + name + "\" is too long" };

        auto sample = std::make_shared<LoopSample>();
        const auto numChannels = (int) juce::jlimit (1u, 2u, reader->numChannels);
        const auto numSamples = (int) reader->lengthInSamples;
        sample->audio.setSize (numChannels, numSamples);
        reader->read (&sample->audio, 0, numSamples, 0, true, numChannels > 1);
        sample->sourceSampleRate = reader->sampleRate;
        sample->name = name;
        sample->originalPath = originalPath;
        sample->flacData = flacBytes;
        computeOverview (*sample);
        return { sample, {} };
    }
}

void computeOverview (LoopSample& sample)
{
    const int n = sample.audio.getNumSamples();
    sample.overview.assign ((size_t) LoopSample::kOverviewPoints, 0.0f);
    if (n <= 0)
        return;
    for (int i = 0; i < LoopSample::kOverviewPoints; ++i)
    {
        const int start = (int) ((juce::int64) n * i / LoopSample::kOverviewPoints);
        const int end = juce::jmax (start + 1, (int) ((juce::int64) n * (i + 1) / LoopSample::kOverviewPoints));
        float peak = 0.0f;
        for (int ch = 0; ch < sample.audio.getNumChannels(); ++ch)
            peak = juce::jmax (peak, sample.audio.getMagnitude (ch, start, juce::jmin (end, n) - start));
        sample.overview[(size_t) i] = std::isfinite (peak) ? peak : 0.0f;
    }
}

float normalizePeak (juce::AudioBuffer<float>& audio)
{
    float peak = 0.0f;
    for (int ch = 0; ch < audio.getNumChannels(); ++ch)
        peak = juce::jmax (peak, audio.getMagnitude (ch, 0, audio.getNumSamples()));

    if (peak < kSilenceThreshold || ! std::isfinite (peak))
        return 1.0f;   // silence (or garbage): don't blow up the noise floor

    const float gain = kNormalizePeak / peak;
    audio.applyGain (gain);
    return gain;
}

LoopLoadResult makeLoopFromAudio (const juce::AudioBuffer<float>& audio, double sampleRate, const juce::String& name)
{
    if (audio.getNumSamples() <= 0 || audio.getNumChannels() <= 0)
        return { nullptr, "\"" + name + "\" is empty" };

    juce::MemoryBlock flacBytes;
    if (! encodeFlac (audio, sampleRate, flacBytes))
        return { nullptr, "Couldn't encode \"" + name + "\" as FLAC" };

    return decodeFlac (flacBytes, name, {});
}

LoopLoadResult loadLoopFromFile (const juce::File& file, bool normalize)
{
    const auto name = file.getFileNameWithoutExtension();

    if (! file.existsAsFile())
        return { nullptr, "File not found: " + file.getFullPathName() };

    std::unique_ptr<juce::AudioFormatReader> reader (getAudioFormatManager().createReaderFor (file));
    if (reader == nullptr)
        return { nullptr, "Not a readable audio file: " + file.getFileName() };

    if (reader->lengthInSamples <= 0)
        return { nullptr, "\"" + file.getFileName() + "\" is empty" };

    if ((double) reader->lengthInSamples > kMaxLoopSeconds * reader->sampleRate)
        return { nullptr, "\"" + file.getFileName() + "\" is too long for a loop" };

    const auto numChannels = (int) juce::jlimit (1u, 2u, reader->numChannels);
    const auto numSamples = (int) reader->lengthInSamples;
    juce::AudioBuffer<float> audio (numChannels, numSamples);
    reader->read (&audio, 0, numSamples, 0, true, numChannels > 1);

    // New files are normalized once, here. Restoring a state or preset
    // (loadLoopFromFlac) uses the stored, already-normalized audio as-is.
    if (normalize)
        normalizePeak (audio);

    juce::MemoryBlock flacBytes;
    if (! encodeFlac (audio, reader->sampleRate, flacBytes))
        return { nullptr, "Couldn't encode \"" + file.getFileName() + "\" as FLAC" };

    return decodeFlac (flacBytes, name, file.getFullPathName());
}

LoopLoadResult loadLoopFromFlac (const juce::MemoryBlock& flac, const juce::String& name, const juce::String& originalPath)
{
    return decodeFlac (flac, name, originalPath);
}

bool writeLoopAsFlac (const LoopSample& sample, const juce::File& destination)
{
    if (! destination.getParentDirectory().createDirectory())
        return false;
    return destination.replaceWithData (sample.flacData.getData(), sample.flacData.getSize());
}

} // namespace loopo2
