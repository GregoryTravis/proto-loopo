#pragma once

#include <juce_core/juce_core.h>

namespace loopo2::render
{

// When Loopo2 is loaded through a plugin host (--plugin), the host's
// setStateInformation doesn't take the plugin's own state bytes directly: it
// takes the *host wrapper's* format, which carries the plugin's bytes inside.
//
// VST3: XML <VST3PluginState><IComponent>base64(plugin state)</IComponent>...
// AU:   a binary property list (the AU "ClassInfo"), with the plugin state
//       under the key "jucePluginState".

juce::MemoryBlock wrapStateForVst3Host (const juce::MemoryBlock& pluginState);

// `currentHostState` is what the hosted AU's getStateInformation returned;
// its other keys (type, subtype, manufacturer, version...) are kept. Returns
// an empty block if it isn't a property list.
juce::MemoryBlock wrapStateForAuHost (const juce::MemoryBlock& currentHostState,
                                      const juce::MemoryBlock& pluginState);

// An .aupreset file (what Logic and other AU hosts read from
// ~/Library/Audio/Presets/<manufacturer>/<plugin>/): the hosted AU's ClassInfo
// property list as XML, with "name" set. Empty if `hostState` isn't a plist.
juce::MemoryBlock makeAuPreset (const juce::MemoryBlock& hostState, const juce::String& name);

} // namespace loopo2::render
