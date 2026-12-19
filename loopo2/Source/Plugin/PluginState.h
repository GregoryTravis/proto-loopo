#pragma once

#include <juce_data_structures/juce_data_structures.h>
#include <functional>
#include <optional>
#include <vector>

namespace loopo2::state
{

// The plugin state: what Logic stores in the project and in .aupreset files,
// and what our .loopo2 preset files contain.
//
// Layout (little-endian):
//   "LP2S"          4-byte magic
//   header size     uint32
//   checksum        uint64, FNV-1a of everything after this field
//   header          UTF-8 XML, `header size` bytes
//   blobs           FLAC data for the loops, back to back
//
//   <LOOPO2_STATE stateVersion="1" presetName="...">
//     <PARAMS> ...AudioProcessorValueTreeState XML... </PARAMS>
//     <LOOPS>
//       <LOOP note="48" output="0" speed="2" name="kick" path="/x/kick.wav"
//             flacOffset="0" flacSize="123456"/>
//     </LOOPS>
//   </LOOPO2_STATE>
//
// Why this shape:
// - The structure is XML because JUCE's XML parser copes with any input. JUCE's
//   *binary* ValueTree reader trusts its input, and a bad count makes it spin
//   or allocate gigabytes. The checksum alone only catches accidents.
// - The audio is raw bytes referenced by offset/size, so there's no base64
//   bloat, and every reference is bounds-checked.
// - Every field is validated on load. Bad values are reported as warnings and
//   the entry is skipped or clamped, never trusted.
//
// Versioning: stateVersion is bumped when the layout changes in a way old
// code can't read. On load, migrations run in order (v1->v2, v2->v3, ...);
// saving always writes the current version. Unknown attributes/elements are
// ignored, so purely additive changes don't need a bump.

constexpr int kCurrentVersion = 1;

// Limits used when validating.
constexpr size_t kMaxHeaderBytes = 16u * 1024u * 1024u;
constexpr size_t kMaxFlacBytes = 512u * 1024u * 1024u;
constexpr int kMaxNameLength = 256;
constexpr int kMaxPathLength = 4096;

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
    inline const juce::Identifier flacOffset   { "flacOffset" };
    inline const juce::Identifier flacSize     { "flacSize" };
}

struct LoopEntry
{
    int note = 0;
    int output = 0;        // 0-based bus
    int speedIndex = 2;
    juce::String name;
    juce::String path;
    juce::MemoryBlock flac;
};

struct Snapshot
{
    juce::String presetName;
    juce::ValueTree params;            // APVTS state; may be invalid
    std::vector<LoopEntry> loops;
};

struct ParseResult
{
    std::optional<Snapshot> snapshot;  // empty if the data was rejected
    juce::String error;                // why it was rejected
    juce::StringArray warnings;        // problems in data that still loaded
    int loadedVersion = 0;             // stateVersion found in the data
};

juce::MemoryBlock serialize (const Snapshot& snapshot);
ParseResult deserialize (const void* data, size_t size);

// The framing on its own: header XML plus blobs, wrapped with magic, size and
// checksum. Exposed so tests can hand-craft states with a valid checksum.
juce::MemoryBlock frame (const juce::String& headerXml, const juce::MemoryBlock& blobs);
bool unframe (const void* data, size_t size, juce::String& headerXml, juce::MemoryBlock& blobs, juce::String& error);

// A migration upgrades the header XML from version N to N+1, in place.
// migrations[i] upgrades version (i+1) to (i+2). (The header is worked on as
// XML, never converted wholesale to a ValueTree: ValueTree::fromXml asserts
// on stray text in untrusted input.)
using Migration = std::function<void (juce::XmlElement&)>;
const std::vector<Migration>& getMigrations();

// Runs migrations from the header's stateVersion up to targetVersion.
// Returns false if it's newer than targetVersion (left unchanged).
bool migrate (juce::XmlElement& header, const std::vector<Migration>& migrations, int targetVersion);

// Strict integer parsing for untrusted text: optional '-', digits only, in range.
std::optional<juce::int64> parseInteger (const juce::String& text, juce::int64 min, juce::int64 max);

} // namespace loopo2::state
