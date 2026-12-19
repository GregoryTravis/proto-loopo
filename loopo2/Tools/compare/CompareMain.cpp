// loopo2-compare: compare two WAV files sample by sample (golden tests).
//
//   loopo2-compare expected.wav actual.wav [--tolerance 1e-5]
//
// Exit 0 if they have the same channel count and length and every sample
// differs by at most the tolerance; otherwise prints where they differ and
// exits 1.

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
    juce::StringArray files;
    for (int i = 0; i < args.size(); ++i)
    {
        if (args[i] == "--tolerance" && i + 1 < args.size())
            tolerance = args[++i].getDoubleValue();
        else
            files.add (args[i]);
    }

    if (files.size() != 2)
    {
        std::cerr << "usage: loopo2-compare expected.wav actual.wav [--tolerance 1e-5]" << std::endl;
        return 2;
    }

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
    if (a.getNumSamples() != b.getNumSamples())
    {
        std::cout << "length differs: " << a.getNumSamples() << " vs " << b.getNumSamples() << " samples" << std::endl;
        ok = false;
    }

    const int channels = juce::jmin (a.getNumChannels(), b.getNumChannels());
    const int samples = juce::jmin (a.getNumSamples(), b.getNumSamples());
    float maxDiff = 0.0f;
    int worstChannel = 0, worstSample = 0, firstBad = -1, badCount = 0;

    for (int ch = 0; ch < channels; ++ch)
    {
        const float* pa = a.getReadPointer (ch);
        const float* pb = b.getReadPointer (ch);
        for (int i = 0; i < samples; ++i)
        {
            const float d = std::abs (pa[i] - pb[i]);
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
