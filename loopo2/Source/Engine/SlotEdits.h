#pragma once

#include "LoopTable.h"

#include <bitset>
#include <vector>

namespace loopo2
{

// Pure functions for rearranging loop slots (drag and drop in the editor).
// No GUI, no locking: the processor applies the result as one undoable edit.

using SlotArray = std::array<LoopSlot, kNumNotes>;
using NoteSet = std::bitset<kNumNotes>;

enum class MoveMode
{
    move,      // plain drag: the loops move; whatever was at the targets is replaced
    copy,      // option-drag: like move, but the originals stay
    permute    // cmd-drag: nothing is lost. One note: swap. Several: the
               // selection moves and the loops in the way slide into the gaps.
};

inline bool sameSlot (const LoopSlot& a, const LoopSlot& b) noexcept
{
    return a.sample == b.sample && a.outputBus == b.outputBus && a.speedIndex == b.speedIndex;
}

inline bool sameSlots (const SlotArray& a, const SlotArray& b) noexcept
{
    for (size_t i = 0; i < a.size(); ++i)
        if (! sameSlot (a[i], b[i]))
            return false;
    return true;
}

// Limits `delta` so every selected note stays inside 0..127.
inline int clampDelta (const NoteSet& selection, int delta) noexcept
{
    if (selection.none())
        return 0;
    int lowest = kNumNotes, highest = -1;
    for (int n = 0; n < kNumNotes; ++n)
        if (selection.test ((size_t) n))
        {
            lowest = juce::jmin (lowest, n);
            highest = juce::jmax (highest, n);
        }
    return juce::jlimit (-lowest, kNumNotes - 1 - highest, delta);
}

inline NoteSet shiftNotes (const NoteSet& selection, int delta) noexcept
{
    NoteSet out;
    for (int n = 0; n < kNumNotes; ++n)
        if (selection.test ((size_t) n) && juce::isPositiveAndBelow (n + delta, kNumNotes))
            out.set ((size_t) (n + delta));
    return out;
}

// Moves the selected slots by `delta` notes (clamped to the keyboard).
// In move/copy mode, empty selected slots are skipped, so they never wipe a
// target; in permute mode every slot, empty or not, is a position.
inline SlotArray applyMove (const SlotArray& in, const NoteSet& selection, int delta, MoveMode mode)
{
    delta = clampDelta (selection, delta);
    if (delta == 0 || selection.none())
        return in;

    SlotArray out = in;

    if (mode == MoveMode::permute)
    {
        if (selection.count() == 1)
        {
            for (int n = 0; n < kNumNotes; ++n)
                if (selection.test ((size_t) n))
                    std::swap (out[(size_t) n], out[(size_t) (n + delta)]);
            return out;
        }

        // Selected slots land at n + delta; all the others keep their order
        // and fill the remaining positions.
        const auto targets = shiftNotes (selection, delta);
        std::vector<LoopSlot> others;
        for (int n = 0; n < kNumNotes; ++n)
            if (! selection.test ((size_t) n))
                others.push_back (in[(size_t) n]);

        size_t next = 0;
        for (int n = 0; n < kNumNotes; ++n)
        {
            if (targets.test ((size_t) n))
                out[(size_t) n] = in[(size_t) (n - delta)];
            else
                out[(size_t) n] = others[next++];
        }
        return out;
    }

    if (mode == MoveMode::move)
        for (int n = 0; n < kNumNotes; ++n)
            if (selection.test ((size_t) n) && in[(size_t) n].sample != nullptr)
                out[(size_t) n] = {};

    for (int n = 0; n < kNumNotes; ++n)
        if (selection.test ((size_t) n) && in[(size_t) n].sample != nullptr)
            out[(size_t) (n + delta)] = in[(size_t) n];

    return out;
}

// Copies the selected slots of `source` (another instance) into `target`,
// shifted by `delta`; replaces what's there. Empty source slots are skipped.
inline SlotArray pasteSlots (const SlotArray& target, const SlotArray& source, const NoteSet& selection, int delta)
{
    delta = clampDelta (selection, delta);
    SlotArray out = target;
    for (int n = 0; n < kNumNotes; ++n)
        if (selection.test ((size_t) n) && source[(size_t) n].sample != nullptr)
            out[(size_t) (n + delta)] = source[(size_t) n];
    return out;
}

// Selection with the usual macOS rules: click selects one, shift-click
// selects the range from the last plain/cmd click, cmd-click adds or removes
// one note.
struct NoteSelection
{
    NoteSet notes;
    int anchor = -1;

    bool contains (int note) const noexcept
    {
        return juce::isPositiveAndBelow (note, kNumNotes) && notes.test ((size_t) note);
    }

    void clear() noexcept                { notes.reset(); anchor = -1; }

    void selectOnly (int note) noexcept
    {
        notes.reset();
        if (juce::isPositiveAndBelow (note, kNumNotes))
        {
            notes.set ((size_t) note);
            anchor = note;
        }
    }

    void toggle (int note) noexcept
    {
        if (! juce::isPositiveAndBelow (note, kNumNotes))
            return;
        notes.flip ((size_t) note);
        anchor = note;
    }

    void extendTo (int note) noexcept
    {
        if (! juce::isPositiveAndBelow (note, kNumNotes))
            return;
        if (anchor < 0)
        {
            selectOnly (note);
            return;
        }
        notes.reset();
        for (int n = juce::jmin (anchor, note); n <= juce::jmax (anchor, note); ++n)
            notes.set ((size_t) n);
    }

    void shiftBy (int delta) noexcept
    {
        notes = shiftNotes (notes, delta);
        if (anchor >= 0)
            anchor = juce::jlimit (0, kNumNotes - 1, anchor + delta);
    }
};

} // namespace loopo2
