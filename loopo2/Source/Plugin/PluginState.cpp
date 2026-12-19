#include "PluginState.h"

#include <set>

namespace loopo2::state
{

namespace
{
    constexpr char kMagic[4] = { 'L', 'P', '2', 'S' };
    constexpr size_t kPrefixSize = 4 + 4 + 8;
    constexpr int kNumOutputBuses = 16;
    constexpr int kNumSpeeds = 5;
    constexpr int kDefaultSpeedIndex = 2;

    juce::uint64 fnv1a (const void* data, size_t size, juce::uint64 hash = 14695981039346656037ull) noexcept
    {
        const auto* bytes = static_cast<const juce::uint8*> (data);
        for (size_t i = 0; i < size; ++i)
        {
            hash ^= bytes[i];
            hash *= 1099511628211ull;
        }
        return hash;
    }

    juce::String cleanText (const juce::String& text, int maxLength, const juce::String& what,
                            juce::StringArray& warnings)
    {
        // Drop control characters (they'd mess up labels/file names).
        juce::String cleaned;
        for (auto p = text.getCharPointer(); ! p.isEmpty(); ++p)
            if (*p >= 32 && *p != 127)
                cleaned += *p;

        if (cleaned.length() > maxLength)
        {
            warnings.add (what + " was too long and has been shortened");
            cleaned = cleaned.substring (0, maxLength);
        }
        else if (cleaned != text)
        {
            warnings.add (what + " contained control characters, removed");
        }
        return cleaned;
    }
}

namespace
{
    bool hasNoTextElements (const juce::XmlElement& e)
    {
        for (const auto* child : e.getChildIterator())
            if (child->isTextElement() || ! hasNoTextElements (*child))
                return false;
        return true;
    }
}

std::optional<juce::int64> parseInteger (const juce::String& text, juce::int64 min, juce::int64 max)
{
    const auto t = text.trim();
    const auto digits = t.startsWithChar ('-') ? t.substring (1) : t;
    if (digits.isEmpty() || digits.length() > 18 || ! digits.containsOnly ("0123456789"))
        return std::nullopt;
    const auto value = t.getLargeIntValue();
    if (value < min || value > max)
        return std::nullopt;
    return value;
}

//==============================================================================
const std::vector<Migration>& getMigrations()
{
    // Add new steps at the end when bumping kCurrentVersion, e.g.
    //   [] (juce::XmlElement& header) { /* v1 -> v2 */ },
    // and add a test in StateTests that loads a saved v1 blob.
    static const std::vector<Migration> migrations {};
    return migrations;
}

bool migrate (juce::XmlElement& header, const std::vector<Migration>& migrations, int targetVersion)
{
    int version = header.getIntAttribute (ids::stateVersion, 1);
    if (version > targetVersion)
        return false;

    while (version < targetVersion)
    {
        const auto index = (size_t) (version - 1);
        if (version >= 1 && index < migrations.size() && migrations[index])
            migrations[index] (header);
        ++version;
        header.setAttribute (ids::stateVersion, version);
    }
    return true;
}

//==============================================================================
juce::MemoryBlock frame (const juce::String& headerXml, const juce::MemoryBlock& blobs)
{
    const auto header = headerXml.toStdString();

    juce::uint64 checksum = fnv1a (header.data(), header.size());
    checksum = fnv1a (blobs.getData(), blobs.getSize(), checksum);

    juce::MemoryBlock out;
    juce::MemoryOutputStream stream (out, false);
    stream.write (kMagic, sizeof (kMagic));
    stream.writeInt ((int) (juce::uint32) header.size());
    stream.writeInt64 ((juce::int64) checksum);
    stream.write (header.data(), header.size());
    stream.write (blobs.getData(), blobs.getSize());
    stream.flush();
    return out;
}

bool unframe (const void* data, size_t size, juce::String& headerXml, juce::MemoryBlock& blobs, juce::String& error)
{
    if (data == nullptr || size < kPrefixSize || std::memcmp (data, kMagic, sizeof (kMagic)) != 0)
    {
        error = "Not a Loopo2 state";
        return false;
    }

    juce::MemoryInputStream prefix (data, kPrefixSize, false);
    prefix.skipNextBytes (sizeof (kMagic));
    const auto headerSize = (size_t) (juce::uint32) prefix.readInt();
    const auto checksum = (juce::uint64) prefix.readInt64();
    const auto* body = static_cast<const char*> (data) + kPrefixSize;
    const auto bodySize = size - kPrefixSize;

    if (headerSize == 0 || headerSize > kMaxHeaderBytes || headerSize > bodySize)
    {
        error = "Loopo2 state is truncated or damaged";
        return false;
    }

    if (fnv1a (body, bodySize) != checksum)
    {
        error = "Loopo2 state is damaged (checksum mismatch)";
        return false;
    }

    headerXml = juce::String::fromUTF8 (body, (int) headerSize);
    blobs = juce::MemoryBlock (body + headerSize, bodySize - headerSize);
    return true;
}

//==============================================================================
juce::MemoryBlock serialize (const Snapshot& snapshot)
{
    juce::XmlElement root (ids::root.toString());
    root.setAttribute (ids::stateVersion, kCurrentVersion);
    root.setAttribute (ids::presetName, snapshot.presetName);

    auto* params = root.createNewChildElement (ids::params.toString());
    if (snapshot.params.isValid())
        if (auto xml = snapshot.params.createXml())
            params->addChildElement (xml.release());

    juce::MemoryBlock blobs;
    auto* loops = root.createNewChildElement (ids::loops.toString());
    for (const auto& e : snapshot.loops)
    {
        auto* loop = loops->createNewChildElement (ids::loop.toString());
        loop->setAttribute (ids::note, e.note);
        loop->setAttribute (ids::output, e.output);
        loop->setAttribute (ids::speed, e.speedIndex);
        loop->setAttribute (ids::name, e.name);
        loop->setAttribute (ids::path, e.path);
        loop->setAttribute (ids::flacOffset, juce::String ((juce::int64) blobs.getSize()));
        loop->setAttribute (ids::flacSize, juce::String ((juce::int64) e.flac.getSize()));
        blobs.append (e.flac.getData(), e.flac.getSize());
    }

    return frame (root.toString (juce::XmlElement::TextFormat().singleLine()), blobs);
}

ParseResult deserialize (const void* data, size_t size)
{
    ParseResult result;
    juce::String headerXml;
    juce::MemoryBlock blobs;

    if (! unframe (data, size, headerXml, blobs, result.error))
        return result;

    auto xml = juce::parseXML (headerXml);
    if (xml == nullptr || ! xml->hasTagName (ids::root.toString()))
    {
        result.error = "Loopo2 state header is damaged";
        return result;
    }

    const auto version = parseInteger (xml->getStringAttribute (ids::stateVersion), 1, 1000000);
    if (! version.has_value())
    {
        result.error = "Loopo2 state has no valid stateVersion";
        return result;
    }
    result.loadedVersion = (int) *version;

    if (! migrate (*xml, getMigrations(), kCurrentVersion))
        result.warnings.add ("Saved by a newer Loopo2 (state version " + juce::String (result.loadedVersion)
                             + "); loading what this version understands");

    auto& warnings = result.warnings;
    Snapshot snap;
    snap.presetName = cleanText (xml->getStringAttribute (ids::presetName), kMaxNameLength, "Preset name", warnings);

    if (const auto* params = xml->getChildByName (ids::params.toString()))
        if (const auto* apvts = params->getFirstChildElement(); apvts != nullptr && ! apvts->isTextElement())
        {
            if (hasNoTextElements (*apvts))
                snap.params = juce::ValueTree::fromXml (*apvts);
            else
                warnings.add ("Parameter data is malformed; using defaults");
        }

    std::set<int> seenNotes;
    int loopIndex = 0;
    const auto* loopsXml = xml->getChildByName (ids::loops.toString());
    for (const auto* loop = loopsXml != nullptr ? loopsXml->getChildByName (ids::loop.toString()) : nullptr;
         loop != nullptr;
         loop = loop->getNextElementWithTagName (ids::loop.toString()))
    {
        ++loopIndex;
        const auto where = "Loop #" + juce::String (loopIndex);

        if (loopIndex > 128)
        {
            warnings.add ("More than 128 loops; the rest were ignored");
            break;
        }

        const auto note = parseInteger (loop->getStringAttribute (ids::note), 0, 127);
        if (! note.has_value())
        {
            warnings.add (where + " has an invalid note; skipped");
            continue;
        }
        if (! seenNotes.insert ((int) *note).second)
        {
            warnings.add (where + ": note " + juce::String (*note) + " is used twice; kept the first");
            continue;
        }

        LoopEntry e;
        e.note = (int) *note;

        if (auto output = parseInteger (loop->getStringAttribute (ids::output), 0, kNumOutputBuses - 1))
            e.output = (int) *output;
        else
            warnings.add (where + " has an invalid output; using Main");

        if (auto speed = parseInteger (loop->getStringAttribute (ids::speed), 0, kNumSpeeds - 1))
            e.speedIndex = (int) *speed;
        else
        {
            e.speedIndex = kDefaultSpeedIndex;
            warnings.add (where + " has an invalid speed; using 1x");
        }

        e.name = cleanText (loop->getStringAttribute (ids::name), kMaxNameLength, where + " name", warnings);
        e.path = cleanText (loop->getStringAttribute (ids::path), kMaxPathLength, where + " path", warnings);

        const auto offset = parseInteger (loop->getStringAttribute (ids::flacOffset), 0, (juce::int64) blobs.getSize());
        const auto length = parseInteger (loop->getStringAttribute (ids::flacSize), 1, (juce::int64) kMaxFlacBytes);
        if (! offset.has_value() || ! length.has_value() || *offset + *length > (juce::int64) blobs.getSize())
        {
            warnings.add (where + " (" + e.name + ") has no valid audio data; skipped");
            continue;
        }

        const auto* bytes = static_cast<const char*> (blobs.getData()) + *offset;
        if (*length < 4 || std::memcmp (bytes, "fLaC", 4) != 0)
        {
            warnings.add (where + " (" + e.name + ") audio isn't FLAC; skipped");
            continue;
        }

        e.flac = juce::MemoryBlock (bytes, (size_t) *length);
        snap.loops.push_back (std::move (e));
    }

    result.snapshot = std::move (snap);
    return result;
}

} // namespace loopo2::state
