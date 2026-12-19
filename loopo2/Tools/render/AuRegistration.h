#pragma once

#include <juce_core/juce_core.h>

namespace loopo2::render
{

// "Fake install" for an AU bundle: loads the .component's code into this
// process and registers its factory with AudioComponentRegister, so this
// process (only) can find and open it like an installed AU. Nothing is
// copied into ~/Library/Audio/Plug-Ins and no other process sees it.
//
// That is enough for JUCE's AU host (the render tool) but not for `auval`,
// which runs in its own process and only sees installed AUs.
//
// Returns false with an error if the bundle can't be loaded or registered.
// Sets `alsoInstalled` if an AU with the same codes is installed system-wide,
// in which case the host might open that one instead.
bool registerAudioUnitInProcess (const juce::File& componentBundle, juce::String& error, bool& alsoInstalled);

} // namespace loopo2::render
