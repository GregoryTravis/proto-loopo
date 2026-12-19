#include "HostedState.h"

#include <juce_audio_processors/juce_audio_processors.h>

#if JUCE_MAC
 #include <CoreFoundation/CoreFoundation.h>
#endif

namespace loopo2::render
{

juce::MemoryBlock wrapStateForVst3Host (const juce::MemoryBlock& pluginState)
{
    juce::XmlElement state ("VST3PluginState");
    state.createNewChildElement ("IComponent")->addTextElement (pluginState.toBase64Encoding());
    juce::MemoryBlock out;
    juce::AudioProcessor::copyXmlToBinary (state, out);
    return out;
}

juce::MemoryBlock wrapStateForAuHost (const juce::MemoryBlock& currentHostState,
                                      const juce::MemoryBlock& pluginState)
{
   #if JUCE_MAC
    juce::MemoryBlock out;

    CFDataRef currentData = CFDataCreate (kCFAllocatorDefault,
                                          static_cast<const UInt8*> (currentHostState.getData()),
                                          (CFIndex) currentHostState.getSize());
    CFPropertyListRef plist = CFPropertyListCreateWithData (kCFAllocatorDefault, currentData,
                                                            kCFPropertyListImmutable, nullptr, nullptr);
    CFRelease (currentData);

    if (plist == nullptr || CFGetTypeID (plist) != CFDictionaryGetTypeID())
    {
        if (plist != nullptr)
            CFRelease (plist);
        return out;
    }

    CFMutableDictionaryRef dict = CFDictionaryCreateMutableCopy (kCFAllocatorDefault, 0, (CFDictionaryRef) plist);
    CFRelease (plist);

    CFDataRef stateData = CFDataCreate (kCFAllocatorDefault,
                                        static_cast<const UInt8*> (pluginState.getData()),
                                        (CFIndex) pluginState.getSize());
    CFDictionarySetValue (dict, CFSTR ("jucePluginState"), stateData);
    CFRelease (stateData);

    if (CFDataRef encoded = CFPropertyListCreateData (kCFAllocatorDefault, dict,
                                                      kCFPropertyListBinaryFormat_v1_0, 0, nullptr))
    {
        out.append (CFDataGetBytePtr (encoded), (size_t) CFDataGetLength (encoded));
        CFRelease (encoded);
    }
    CFRelease (dict);
    return out;
   #else
    juce::ignoreUnused (currentHostState, pluginState);
    return {};
   #endif
}

juce::MemoryBlock makeAuPreset (const juce::MemoryBlock& hostState, const juce::String& name)
{
   #if JUCE_MAC
    juce::MemoryBlock out;
    CFDataRef data = CFDataCreate (kCFAllocatorDefault, static_cast<const UInt8*> (hostState.getData()),
                                   (CFIndex) hostState.getSize());
    CFPropertyListRef plist = CFPropertyListCreateWithData (kCFAllocatorDefault, data, kCFPropertyListImmutable,
                                                            nullptr, nullptr);
    CFRelease (data);
    if (plist == nullptr || CFGetTypeID (plist) != CFDictionaryGetTypeID())
    {
        if (plist != nullptr)
            CFRelease (plist);
        return out;
    }

    CFMutableDictionaryRef dict = CFDictionaryCreateMutableCopy (kCFAllocatorDefault, 0, (CFDictionaryRef) plist);
    CFRelease (plist);
    CFStringRef cfName = CFStringCreateWithCString (kCFAllocatorDefault, name.toRawUTF8(), kCFStringEncodingUTF8);
    CFDictionarySetValue (dict, CFSTR ("name"), cfName);
    CFRelease (cfName);

    if (CFDataRef encoded = CFPropertyListCreateData (kCFAllocatorDefault, dict, kCFPropertyListXMLFormat_v1_0, 0, nullptr))
    {
        out.append (CFDataGetBytePtr (encoded), (size_t) CFDataGetLength (encoded));
        CFRelease (encoded);
    }
    CFRelease (dict);
    return out;
   #else
    juce::ignoreUnused (hostState, name);
    return {};
   #endif
}

} // namespace loopo2::render
