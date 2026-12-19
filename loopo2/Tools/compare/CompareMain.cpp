// loopo2-compare: compare two WAV files sample by sample (golden tests).
//
//   loopo2-compare expected.wav actual.wav [--tolerance 1e-5]
//                  [--skip-a N] [--skip-b N] [--max-relative-rms DB]
//
// Exit 0 if they have the same channel count and length and every sample
// differs by at most the tolerance; otherwise prints where they differ and
// exits 1.
//
// --skip-a / --skip-b drop the first N samples of either file before
// comparing, to line up renders that started at different times. With a
// skip, only the overlapping part is compared (lengths may differ).
//
// --max-relative-rms DB passes if the RMS of the difference is at most DB
// relative to the first file's RMS (e.g. -50), instead of the per-sample
// tolerance. For comparisons that are close but not exact (v1 vs v2).

#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_events/juce_events.h>
#include <iostream>

namespace
{
    bool readWav (const juce::File& file, juce::AudioBuffer<float>& out, double& rate, juce::String& error)
    {
        juce::AudioFormatManager fm;
        fm.registerBasicFormats();
        std::unique_ptr<juce::AudioFormatReader> reader (fm.createReaderFor (file));
        if (reader == nullptr)
        {
            error = "can't read " + file.getFullPathName();
            return false;
        }
        out.setSize ((int) reader->numChannels, (int) reader->lengthInSamples);
        reader->read (&out, 0, (int) reader->lengthInSamples, 0, true, true);
        rate = reader->sampleRate;
        return true;
    }
}

int main (int argc, char* argv[])
{
    juce::ScopedJuceInitialiser_GUI juceInit;

    juce::StringArray args;
    for (int i = 1; i < argc; ++i)
        args.add (juce::CharPointer_UTF8 (argv[i]));

    double tolerance = 1.0e-5;
    int skipA = 0, skipB = 0;
    double maxRelativeRms = 1.0;   // > 0: not used
    juce::StringArray files;
    for (int i = 0; i < args.size(); ++i)
    {
        if (args[i] == "--tolerance" && i + 1 < args.size())
            tolerance = args[++i].getDoubleValue();
        else if (args[i] == "--skip-a" && i + 1 < args.size())
            skipA = juce::jmax (0, args[++i].getIntValue());
        else if (args[i] == "--skip-b" && i + 1 < args.size())
            skipB = juce::jmax (0, args[++i].getIntValue());
        else if (args[i] == "--max-relative-rms" && i + 1 < args.size())
            maxRelativeRms = args[++i].getDoubleValue();
        else
            files.add (args[i]);
    }

    if (files.size() != 2)
    {
        std::cerr << "usage: loopo2-compare expected.wav actual.wav [--tolerance 1e-5] [--skip-a N] [--skip-b N]" << std::endl;
        return 2;
    }
    const bool overlapOnly = skipA > 0 || skipB > 0;

    const auto cwd = juce::File::getCurrentWorkingDirectory();
    juce::AudioBuffer<float> a, b;
    double rateA = 0, rateB = 0;
    juce::String error;
    if (! readWav (cwd.getChildFile (files[0]), a, rateA, error) || ! readWav (cwd.getChildFile (files[1]), b, rateB, error))
    {
        std::cerr << "loopo2-compare: " << error << std::endl;
        return 2;
    }

    bool ok = true;
    if (std::abs (rateA - rateB) > 0.5)
    {
        std::cout << "sample rate differs: " << rateA << " vs " << rateB << std::endl;
        ok = false;
    }
    if (a.getNumChannels() != b.getNumChannels())
    {
        std::cout << "channel count differs: " << a.getNumChannels() << " vs " << b.getNumChannels() << std::endl;
        ok = false;
    }
    if (! overlapOnly && a.getNumSamples() != b.getNumSamples())
    {
        std::cout << "length differs: " << a.getNumSamples() << " vs " << b.getNumSamples() << " samples" << std::endl;
        ok = false;
    }

    const int channels = juce::jmin (a.getNumChannels(), b.getNumChannels());
    const int samples = juce::jmin (a.getNumSamples() - skipA, b.getNumSamples() - skipB);
    if (samples <= 0)
    {
        std::cout << "nothing to compare after skipping" << std::endl;
        return 1;
    }
    if (overlapOnly)
        std::cout << "comparing " << samples << " overlapping samples (skip " << skipA << " / " << skipB << ")" << std::endl;
    float maxDiff = 0.0f;
    int worstChannel = 0, worstSample = 0, firstBad = -1, badCount = 0;
    double sumSqA = 0.0, sumSqDiff = 0.0;

    for (int ch = 0; ch < channels; ++ch)
    {
        const float* pa = a.getReadPointer (ch) + skipA;
        const float* pb = b.getReadPointer (ch) + skipB;
        for (int i = 0; i < samples; ++i)
        {
            const float d = std::abs (pa[i] - pb[i]);
            sumSqA += (double) pa[i] * pa[i];
            sumSqDiff += (double) d * d;
            if (d > maxDiff)
            {
                maxDiff = d;
                worstChannel = ch;
                worstSample = i;
            }
            if (d > tolerance)
            {
                ++badCount;
                if (firstBad < 0 || i < firstBad)
                    firstBad = i;
            }
        }
    }

    std::cout << "max difference " << maxDiff << " ("
              << juce::String (juce::Decibels::gainToDecibels (maxDiff, -200.0f), 1) << " dB) at channel "
              << worstChannel << ", sample " << worstSample;
    if (rateA > 0)
        std::cout << " (" << juce::String (worstSample / rateA, 4) << " s)";
    std::cout << std::endl;

    // How big the difference is overall, relative to the first file.
    const auto rmsDb = [] (double sumSq, double count)
    {
        return count > 0 && sumSq > 0 ? 10.0 * std::log10 (sumSq / count) : -200.0;
    };
    const double count = (double) channels * samples;
    std::cout << "rms: first file " << juce::String (rmsDb (sumSqA, count), 1) << " dB, difference "
              << juce::String (rmsDb (sumSqDiff, count), 1) << " dB ("
              << juce::String (rmsDb (sumSqDiff, count) - rmsDb (sumSqA, count), 1) << " dB relative)" << std::endl;

    if (maxRelativeRms <= 0.0)
    {
        const double relative = rmsDb (sumSqDiff, count) - rmsDb (sumSqA, count);
        const bool close = ok && relative <= maxRelativeRms;
        std::cout << (close ? "CLOSE ENOUGH" : "TOO DIFFERENT") << " (limit " << maxRelativeRms << " dB relative)" << std::endl;
        return close ? 0 : 1;
    }

    if (badCount > 0)
    {
        std::cout << badCount << " samples exceed tolerance " << tolerance << "; first at sample " << firstBad;
        if (rateA > 0)
            std::cout << " (" << juce::String (firstBad / rateA, 4) << " s)";
        std::cout << std::endl;
        ok = false;
    }

    std::cout << (ok ? "MATCH" : "DIFFERENT") << std::endl;
    return ok ? 0 : 1;
}
