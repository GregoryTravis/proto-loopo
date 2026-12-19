#pragma once

#include "Plugin/PluginProcessor.h"
#include "UI/KeyRow.h"

#include <juce_audio_processors/juce_audio_processors.h>

namespace loopo2
{

// Main window:
//
//   [Preset: name______] [Load Preset...] [Save Preset...] [Load Folder...]  Speed [1x v]
//   +--------------------------------------------------------------------------+
//   | vertical keyboard, one row per MIDI note (high notes at the top), scrolls |
//   +--------------------------------------------------------------------------+
//   status line
class Loopo2Editor : public juce::AudioProcessorEditor,
                     private juce::ChangeListener,
                     private juce::Timer
{
public:
    explicit Loopo2Editor (Loopo2Processor&);
    ~Loopo2Editor() override;

    void paint (juce::Graphics&) override;
    void resized() override;

private:
    static constexpr int kRowHeight = 24;
    bool hasScrolledInitially = false;

    void changeListenerCallback (juce::ChangeBroadcaster*) override;
    void timerCallback() override;
    void refreshAll();
    void loadPresetClicked();
    void savePresetClicked();
    void loadFolderClicked();
    void scrollToNote (int note);
    void updateAdvancedVisibility();

    Loopo2Processor& loopo;

    juce::Label presetLabel { {}, "Preset:" };
    juce::TextEditor presetName;
    juce::TextButton loadPresetButton { "Load Preset..." };
    juce::TextButton savePresetButton { "Save Preset..." };
    juce::TextButton loadFolderButton { "Load Folder..." };
    juce::Label speedLabel { {}, "Speed:" };
    juce::ComboBox globalSpeed;
    std::unique_ptr<juce::AudioProcessorValueTreeState::ComboBoxAttachment> globalSpeedAttachment;

    // Advanced panel: a row under the top bar, shown by the Advanced button.
    juce::TextButton advancedButton { "Advanced" };
    juce::ToggleButton linearInterpolation { "Linear interpolation (like v1; default is cubic)" };
    std::unique_ptr<juce::AudioProcessorValueTreeState::ButtonAttachment> linearInterpolationAttachment;
    juce::Label outputsReadout;   // which outputs the host gives us (diagnostic)
    void updateOutputsReadout();

    juce::Viewport viewport;
    juce::Component rowsHolder;
    std::vector<std::unique_ptr<KeyRow>> rows;   // index = note

    juce::Label statusLabel;
    std::unique_ptr<juce::FileChooser> chooser;
    juce::TooltipWindow tooltips { this };

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (Loopo2Editor)
};

} // namespace loopo2
