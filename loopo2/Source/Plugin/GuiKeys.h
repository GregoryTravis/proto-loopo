#pragma once

#include <juce_audio_basics/juce_audio_basics.h>

#include <array>
#include <atomic>

namespace loopo2
{

// Notes played with the mouse on the editor's keys, handed to the audio
// thread without a lock. (juce::MidiKeyboardState takes a lock in every
// audio block, so a click could hold up the audio.)
//
// A click shorter than a block still sounds: its note-on goes in one block
// and its note-off in the next.
class GuiKeys
{
public:
    // Message thread.
    void noteOn (int note) noexcept
    {
        if (! juce::isPositiveAndBelow (note, 128))
            return;
        held[word (note)].fetch_or (bit (note));
        pressed[word (note)].fetch_or (bit (note));     // after `held`: see addEventsTo
    }

    void noteOff (int note) noexcept
    {
        if (juce::isPositiveAndBelow (note, 128))
            held[word (note)].fetch_and (~bit (note));
    }

    // Audio thread: adds what changed since the last block at its start.
    void addEventsTo (juce::MidiBuffer& midi)
    {
        for (int w = 0; w < 2; ++w)
        {
            // `pressed` is read first, so a press seen here has its `held`
            // set already, unless the key was released again.
            const auto on = pressed[(size_t) w].exchange (0);
            const auto down = held[(size_t) w].load();
            const auto off = sounding[(size_t) w] & (~down | on);
            sounding[(size_t) w] = (sounding[(size_t) w] & ~off) | on;

            if ((on | off) == 0)
                continue;
            for (int i = 0; i < 64; ++i)
            {
                const auto b = juce::uint64 (1) << i;
                if ((off & b) != 0)  midi.addEvent (juce::MidiMessage::noteOff (1, w * 64 + i, 0.0f), 0);
                if ((on & b) != 0)   midi.addEvent (juce::MidiMessage::noteOn (1, w * 64 + i, 0.8f), 0);
            }
        }
    }

    // With audio stopped (prepareToPlay): the engine has forgotten its notes.
    void reset() noexcept
    {
        for (auto& p : pressed)
            p.store (0);
        sounding = {};
    }

private:
    static size_t word (int note) noexcept          { return (size_t) note / 64; }
    static juce::uint64 bit (int note) noexcept     { return juce::uint64 (1) << (note % 64); }

    static_assert (std::atomic<juce::uint64>::is_always_lock_free);
    std::array<std::atomic<juce::uint64>, 2> held {}, pressed {};
    std::array<juce::uint64, 2> sounding {};        // audio thread
};

} // namespace loopo2
