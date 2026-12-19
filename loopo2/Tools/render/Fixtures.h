#pragma once

#include <juce_core/juce_core.h>

namespace loopo2::render
{

// Writes deterministic test inputs into `dir`:
//   loop-a.wav   stereo 1.7 s, sines + a click at the top of the loop
//   loop-b.wav   mono 0.9 s, saw
//   loop-c.wav   stereo 2.5 s, noise with a tick on every beat
//   basic.mid, tempo-change.mid, count-in.mid, routing.mid
// Synthesized rather than committed, so only the golden outputs are binary.
// Levels are low enough that every golden scenario stays below 0 dBFS (24-bit
// goldens would clip and hide differences).
bool writeFixtures (const juce::File& dir, juce::String& error);

} // namespace loopo2::render
