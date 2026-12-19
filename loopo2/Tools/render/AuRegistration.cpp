#include "AuRegistration.h"

#if JUCE_MAC
 #include <AudioToolbox/AudioToolbox.h>
 #include <CoreFoundation/CoreFoundation.h>
#endif

namespace loopo2::render
{

#if JUCE_MAC
namespace
{
    OSType fourCC (CFDictionaryRef dict, CFStringRef key)
    {
        auto value = CFDictionaryGetValue (dict, key);
        if (value == nullptr || CFGetTypeID (value) != CFStringGetTypeID())
            return 0;
        char buf[8] = {};
        if (! CFStringGetCString ((CFStringRef) value, buf, sizeof (buf), kCFStringEncodingASCII) || std::strlen (buf) != 4)
            return 0;
        return (OSType) (((juce::uint8) buf[0] << 24) | ((juce::uint8) buf[1] << 16)
                         | ((juce::uint8) buf[2] << 8) | (juce::uint8) buf[3]);
    }

    juce::String cfString (CFDictionaryRef dict, CFStringRef key)
    {
        auto value = CFDictionaryGetValue (dict, key);
        if (value == nullptr || CFGetTypeID (value) != CFStringGetTypeID())
            return {};
        return juce::String::fromCFString ((CFStringRef) value);
    }
}
#endif

bool registerAudioUnitInProcess (const juce::File& componentBundle, juce::String& error, bool& alsoInstalled)
{
    alsoInstalled = false;

   #if JUCE_MAC
    if (! componentBundle.isDirectory())
    {
        error = "Not a bundle: " + componentBundle.getFullPathName();
        return false;
    }

    auto path = componentBundle.getFullPathName().toCFString();
    auto url = CFURLCreateWithFileSystemPath (kCFAllocatorDefault, path, kCFURLPOSIXPathStyle, true);
    CFRelease (path);
    CFBundleRef bundle = CFBundleCreate (kCFAllocatorDefault, url);   // intentionally never released: code stays loaded
    CFRelease (url);

    if (bundle == nullptr)
    {
        error = "Can't open bundle " + componentBundle.getFullPathName();
        return false;
    }

    auto components = (CFArrayRef) CFBundleGetValueForInfoDictionaryKey (bundle, CFSTR ("AudioComponents"));
    if (components == nullptr || CFGetTypeID (components) != CFArrayGetTypeID() || CFArrayGetCount (components) < 1)
    {
        error = "No AudioComponents entry in " + componentBundle.getFileName() + "/Contents/Info.plist";
        return false;
    }

    auto entry = (CFDictionaryRef) CFArrayGetValueAtIndex (components, 0);
    if (CFGetTypeID (entry) != CFDictionaryGetTypeID())
    {
        error = "Bad AudioComponents entry";
        return false;
    }

    AudioComponentDescription desc {};
    desc.componentType = fourCC (entry, CFSTR ("type"));
    desc.componentSubType = fourCC (entry, CFSTR ("subtype"));
    desc.componentManufacturer = fourCC (entry, CFSTR ("manufacturer"));
    const auto name = cfString (entry, CFSTR ("name"));
    const auto factoryName = cfString (entry, CFSTR ("factoryFunction"));

    UInt32 version = 0;
    if (auto v = CFDictionaryGetValue (entry, CFSTR ("version")); v != nullptr && CFGetTypeID (v) == CFNumberGetTypeID())
        CFNumberGetValue ((CFNumberRef) v, kCFNumberSInt32Type, &version);

    if (desc.componentType == 0 || factoryName.isEmpty())
    {
        error = "Incomplete AudioComponents entry";
        return false;
    }

    // Is a copy with the same codes installed? Then the host might pick that.
    alsoInstalled = AudioComponentFindNext (nullptr, &desc) != nullptr;

    CFErrorRef loadError = nullptr;
    if (! CFBundleLoadExecutableAndReturnError (bundle, &loadError))
    {
        error = "Can't load the code in " + componentBundle.getFileName();
        if (loadError != nullptr)
        {
            auto description = CFErrorCopyDescription (loadError);
            error << ": " << juce::String::fromCFString (description);
            CFRelease (description);
            CFRelease (loadError);
        }
        return false;
    }

    auto factoryNameCF = factoryName.toCFString();
    auto factory = (AudioComponentFactoryFunction) CFBundleGetFunctionPointerForName (bundle, factoryNameCF);
    CFRelease (factoryNameCF);
    if (factory == nullptr)
    {
        error = "Factory function " + factoryName + " not found in " + componentBundle.getFileName();
        return false;
    }

    auto nameCF = name.toCFString();
    auto registered = AudioComponentRegister (&desc, nameCF, version, factory);
    CFRelease (nameCF);
    if (registered == nullptr)
    {
        error = "AudioComponentRegister failed";
        return false;
    }
    return true;
   #else
    juce::ignoreUnused (componentBundle);
    error = "AUs are macOS only";
    return false;
   #endif
}

} // namespace loopo2::render
