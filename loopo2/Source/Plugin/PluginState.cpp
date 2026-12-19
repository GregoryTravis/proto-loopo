#include "PluginState.h"

namespace loopo2::state
{

namespace
{
    constexpr char kMagic[4] = { 'L', 'P', '2', 'S' };
    constexpr size_t kHeaderSize = 4 + 4 + 8;
    constexpr size_t kMaxPayload = (size_t) 1 << 31;   // 2 GB: well beyond any real state

    juce::uint64 fnv1a (const void* data, size_t size) noexcept
    {
        juce::uint64 hash = 14695981039346656037ull;
        const auto* bytes = static_cast<const juce::uint8*> (data);
        for (size_t i = 0; i < size; ++i)
        {
            hash ^= bytes[i];
            hash *= 1099511628211ull;
        }
        return hash;
    }
}

juce::MemoryBlock frameTree (const juce::ValueTree& tree)
{
    juce::MemoryBlock payload;
    {
        juce::MemoryOutputStream stream (payload, false);
        tree.writeToStream (stream);
    }

    juce::MemoryBlock out;
    juce::MemoryOutputStream stream (out, false);
    stream.write (kMagic, sizeof (kMagic));
    stream.writeInt ((int) (juce::uint32) payload.getSize());
    stream.writeInt64 ((juce::int64) fnv1a (payload.getData(), payload.getSize()));
    stream.write (payload.getData(), payload.getSize());
    stream.flush();
    return out;
}

juce::ValueTree unframeTree (const void* data, size_t size, juce::String& error)
{
    if (data == nullptr || size < kHeaderSize || std::memcmp (data, kMagic, sizeof (kMagic)) != 0)
    {
        error = "Not a Loopo2 state";
        return {};
    }

    juce::MemoryInputStream header (data, kHeaderSize, false);
    header.skipNextBytes (sizeof (kMagic));
    const auto payloadSize = (size_t) (juce::uint32) header.readInt();
    const auto checksum = (juce::uint64) header.readInt64();
    const auto* payload = static_cast<const char*> (data) + kHeaderSize;

    if (payloadSize > kMaxPayload || payloadSize != size - kHeaderSize)
    {
        error = "Loopo2 state is truncated or damaged";
        return {};
    }

    if (fnv1a (payload, payloadSize) != checksum)
    {
        error = "Loopo2 state is damaged (checksum mismatch)";
        return {};
    }

    auto tree = juce::ValueTree::readFromData (payload, payloadSize);
    if (! tree.hasType (ids::root))
    {
        error = "Loopo2 state is damaged";
        return {};
    }
    return tree;
}

const std::vector<Migration>& getMigrations()
{
    // Add new steps at the end when bumping kCurrentVersion, e.g.
    //   [] (juce::ValueTree& t) { /* v1 -> v2 */ },
    // and add a test in StateTests that loads a saved v1 blob.
    static const std::vector<Migration> migrations {};
    return migrations;
}

bool migrate (juce::ValueTree& tree, const std::vector<Migration>& migrations, int targetVersion)
{
    int version = tree.getProperty (ids::stateVersion, 1);
    if (version > targetVersion)
        return false;

    while (version < targetVersion)
    {
        const auto index = (size_t) (version - 1);
        if (version >= 1 && index < migrations.size() && migrations[index])
            migrations[index] (tree);
        ++version;
        tree.setProperty (ids::stateVersion, version, nullptr);
    }
    return true;
}

juce::MemoryBlock serialize (const Snapshot& snapshot)
{
    juce::ValueTree root (ids::root);
    root.setProperty (ids::stateVersion, kCurrentVersion, nullptr);
    root.setProperty (ids::presetName, snapshot.presetName, nullptr);

    juce::ValueTree params (ids::params);
    if (snapshot.params.isValid())
        params.appendChild (snapshot.params.createCopy(), nullptr);
    root.appendChild (params, nullptr);

    juce::ValueTree loops (ids::loops);
    for (const auto& e : snapshot.loops)
    {
        juce::ValueTree loop (ids::loop);
        loop.setProperty (ids::note, e.note, nullptr);
        loop.setProperty (ids::output, e.output, nullptr);
        loop.setProperty (ids::speed, e.speedIndex, nullptr);
        loop.setProperty (ids::name, e.name, nullptr);
        loop.setProperty (ids::path, e.path, nullptr);
        loop.setProperty (ids::flac, juce::var (e.flac), nullptr);
        loops.appendChild (loop, nullptr);
    }
    root.appendChild (loops, nullptr);

    return frameTree (root);
}

ParseResult deserialize (const void* data, size_t size)
{
    ParseResult result;

    auto tree = unframeTree (data, size, result.error);
    if (! tree.isValid())
        return result;

    result.loadedVersion = tree.getProperty (ids::stateVersion, 1);

    if (! migrate (tree, getMigrations(), kCurrentVersion))
        result.error = "Saved by a newer Loopo2 (state version " + juce::String (result.loadedVersion)
                     + "); loading what this version understands";

    Snapshot snap;
    snap.presetName = tree.getProperty (ids::presetName).toString();

    const auto params = tree.getChildWithName (ids::params);
    if (params.getNumChildren() > 0)
        snap.params = params.getChild (0).createCopy();

    const auto loops = tree.getChildWithName (ids::loops);
    for (const auto& loop : loops)
    {
        if (! loop.hasType (ids::loop))
            continue;

        LoopEntry e;
        e.note = loop.getProperty (ids::note, -1);
        e.output = loop.getProperty (ids::output, 0);
        e.speedIndex = loop.getProperty (ids::speed, 2);
        e.name = loop.getProperty (ids::name).toString();
        e.path = loop.getProperty (ids::path).toString();

        if (const auto* block = loop.getProperty (ids::flac).getBinaryData())
            e.flac = *block;

        if (! juce::isPositiveAndBelow (e.note, 128) || e.flac.isEmpty())
            continue;   // skip damaged entries, keep the rest

        snap.loops.push_back (std::move (e));
    }

    result.snapshot = std::move (snap);
    return result;
}

} // namespace loopo2::state
