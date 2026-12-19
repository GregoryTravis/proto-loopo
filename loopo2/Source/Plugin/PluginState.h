#pragma once

#include <juce_data_structures/juce_data_structures.h>
#include <functional>
#include <optional>
#include <vector>

namespace loopo2::state
{

// The plugin state (what Logic stores in the project and in .aupreset files,
// and what our .loopo2 preset files contain).
//
// Format (little-endian):
//   "LP2S"            4-byte magic
//   payload size      uint32
//   payload checksum  uint64, FNV-1a of the payload
//   payload           a juce::ValueTree in JUCE's binary form
// Binary rather than XML because it holds FLAC data; XML would base64 it.
// The size + checksum matter: JUCE's binary ValueTree reader trusts its
// input, and a corrupted count makes it spin for minutes or allocate
// gigabytes. Damaged data is rejected before it gets there.
//
//   LOOPO2_STATE  stateVersion=<int>  presetName=<string>
//     PARAMS      (the AudioProcessorValueTreeState tree, as-is)
//     LOOPS
//       LOOP      note=<int> output=<int> speed=<int>
//                 name=<string> path=<string> flac=<binary>
//
// Versioning: stateVersion is bumped whenever the layout changes in a way old
// code can't read. On load, migrations run in order (v1->v2, v2->v3, ...)
// until the state is current; saving always writes the current version.
// Unknown properties/children are ignored, so additions that old code can
// skip don't need a version bump.

constexpr int kCurrentVersion = 1;

namespace ids
{
    inline const juce::Identifier root         { "LOOPO2_STATE" };
    inline const juce::Identifier stateVersion { "stateVersion" };
    inline const juce::Identifier presetName   { "presetName" };
    inline const juce::Identifier params       { "PARAMS" };
    inline const juce::Identifier loops        { "LOOPS" };
    inline const juce::Identifier loop         { "LOOP" };
    inline const juce::Identifier note         { "note" };
    inline const juce::Identifier output       { "output" };
    inline const juce::Identifier speed        { "speed" };
    inline const juce::Identifier name         { "name" };
    inline const juce::Identifier path         { "path" };
    inline const juce::Identifier flac         { "flac" };
}

struct LoopEntry
{
    int note = 0;
    int output = 0;
    int speedIndex = 2;
    juce::String name;
    juce::String path;
    juce::MemoryBlock flac;
};

struct Snapshot
{
    juce::String presetName;
    juce::ValueTree params;           // APVTS state; may be invalid
    std::vector<LoopEntry> loops;
};

struct ParseResult
{
    std::optional<Snapshot> snapshot;
    juce::String error;               // why it failed, or a warning if it loaded
    int loadedVersion = 0;            // version found in the data
};

juce::MemoryBlock serialize (const Snapshot& snapshot);
ParseResult deserialize (const void* data, size_t size);

// The framing on its own (magic, size, checksum around a ValueTree). Exposed
// for tests that need to hand-craft a state tree.
juce::MemoryBlock frameTree (const juce::ValueTree& tree);
juce::ValueTree unframeTree (const void* data, size_t size, juce::String& error);

// A migration upgrades a tree from version N to N+1, in place.
// migrations[i] upgrades version (i+1) to (i+2).
using Migration = std::function<void (juce::ValueTree&)>;
const std::vector<Migration>& getMigrations();

// Runs migrations from the tree's stateVersion up to targetVersion.
// Returns false if the tree is newer than targetVersion (left unchanged; the
// caller may still try to read it).
bool migrate (juce::ValueTree& tree, const std::vector<Migration>& migrations, int targetVersion);

} // namespace loopo2::state
