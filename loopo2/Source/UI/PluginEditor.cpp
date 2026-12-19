#include "PluginEditor.h"

namespace loopo2
{

Loopo2Editor::Loopo2Editor (Loopo2Processor& p)
    : AudioProcessorEditor (p), loopo (p)
{
    addAndMakeVisible (presetLabel);

    presetName.setTextToShowWhenEmpty ("untitled", juce::Colours::grey);
    presetName.onTextChange = [this] { loopo.setPresetName (presetName.getText()); };
    addAndMakeVisible (presetName);

    loadPresetButton.onClick = [this] { loadPresetClicked(); };
    savePresetButton.onClick = [this] { savePresetClicked(); };
    loadFolderButton.onClick = [this] { loadFolderClicked(); };
    loadFolderButton.setTooltip ("Load every audio file in a folder, in name order, starting at C2 (note 48)");
    addAndMakeVisible (loadPresetButton);
    addAndMakeVisible (savePresetButton);
    addAndMakeVisible (loadFolderButton);

    addAndMakeVisible (speedLabel);
    for (int i = 0; i < kNumSpeeds; ++i)
        globalSpeed.addItem (kSpeedNames[i], i + 1);
    globalSpeed.setTooltip ("Global speed: multiplies every loop's speed");
    globalSpeedAttachment = std::make_unique<juce::AudioProcessorValueTreeState::ComboBoxAttachment> (
        loopo.getParameters(), Loopo2Processor::kGlobalSpeedParamId, globalSpeed);
    addAndMakeVisible (globalSpeed);

    advancedButton.setClickingTogglesState (true);
    advancedButton.setTooltip ("Show or hide advanced settings");
    advancedButton.onClick = [this] { updateAdvancedVisibility(); };
    addAndMakeVisible (advancedButton);
    linearInterpolation.setTooltip ("Resample loops with linear interpolation, as Loopo v1 did. "
                                    "Cubic (the default) is smoother. Saved with the plugin's state.");
    linearInterpolationAttachment = std::make_unique<juce::AudioProcessorValueTreeState::ButtonAttachment> (
        loopo.getParameters(), Loopo2Processor::kLinearInterpolationParamId, linearInterpolation);
    addChildComponent (linearInterpolation);
    outputsReadout.setColour (juce::Label::textColourId, juce::Colours::lightgrey);
    outputsReadout.setTooltip ("What Logic actually gives the plugin, as seen while audio runs. "
                               "Logic doesn't tell plugins which aux channels exist.");
    addChildComponent (outputsReadout);

    // High notes at the top, like a piano roll.
    rows.resize (kNumNotes);
    for (int note = kNumNotes - 1; note >= 0; --note)
    {
        rows[(size_t) note] = std::make_unique<KeyRow> (loopo, note);
        rowsHolder.addAndMakeVisible (*rows[(size_t) note]);
    }
    viewport.setViewedComponent (&rowsHolder, false);
    viewport.setScrollBarsShown (true, false);
    addAndMakeVisible (viewport);

    statusLabel.setColour (juce::Label::textColourId, juce::Colours::lightgrey);
    addAndMakeVisible (statusLabel);

    setResizable (true, true);
    setResizeLimits (560, 300, 1600, 2000);
    setSize (720, 620);

    loopo.addChangeListener (this);
    refreshAll();
    startTimerHz (30);
}

Loopo2Editor::~Loopo2Editor()
{
    loopo.removeChangeListener (this);
}

void Loopo2Editor::paint (juce::Graphics& g)
{
    g.fillAll (juce::Colour (0xff1e2024));
}

void Loopo2Editor::resized()
{
    auto r = getLocalBounds().reduced (6);

    auto top = r.removeFromTop (28);
    presetLabel.setBounds (top.removeFromLeft (52));
    presetName.setBounds (top.removeFromLeft (juce::jmax (100, top.getWidth() - 550)).reduced (0, 2));
    top.removeFromLeft (6);
    loadPresetButton.setBounds (top.removeFromLeft (100).reduced (2));
    savePresetButton.setBounds (top.removeFromLeft (100).reduced (2));
    loadFolderButton.setBounds (top.removeFromLeft (100).reduced (2));
    advancedButton.setBounds (top.removeFromRight (76).reduced (2));
    globalSpeed.setBounds (top.removeFromRight (80).reduced (0, 2));
    speedLabel.setBounds (top.removeFromRight (50));

    if (advancedButton.getToggleState())
    {
        linearInterpolation.setBounds (r.removeFromTop (26).removeFromLeft (360));
        outputsReadout.setBounds (r.removeFromTop (22));
    }

    statusLabel.setBounds (r.removeFromBottom (22));
    r.removeFromTop (4);
    viewport.setBounds (r);

    const int width = viewport.getMaximumVisibleWidth();
    rowsHolder.setSize (width, kRowHeight * kNumNotes);
    for (int note = 0; note < kNumNotes; ++note)
        rows[(size_t) note]->setBounds (0, (kNumNotes - 1 - note) * kRowHeight, width, kRowHeight);

    if (! hasScrolledInitially && viewport.getHeight() > 0)
    {
        // Folders load from C2 (note 48, same as v1): open with C2 near the
        // bottom and the notes above it in view.
        hasScrolledInitially = true;
        const int visibleRows = viewport.getHeight() / kRowHeight;
        scrollToNote (Loopo2Processor::kDefaultFirstNote + juce::jmax (0, visibleRows - 3));
    }
}

void Loopo2Editor::updateAdvancedVisibility()
{
    linearInterpolation.setVisible (advancedButton.getToggleState());
    outputsReadout.setVisible (advancedButton.getToggleState());
    updateOutputsReadout();
    resized();
}

void Loopo2Editor::scrollToNote (int note)
{
    viewport.setViewPosition (0, (kNumNotes - 1 - juce::jlimit (0, kNumNotes - 1, note)) * kRowHeight);
}

void Loopo2Editor::changeListenerCallback (juce::ChangeBroadcaster*)
{
    refreshAll();
}

void Loopo2Editor::refreshAll()
{
    for (auto& row : rows)
        row->refreshFromModel();

    const auto name = loopo.getPresetName();
    if (presetName.getText() != name && ! presetName.hasKeyboardFocus (true))
        presetName.setText (name, juce::dontSendNotification);

    statusLabel.setText (loopo.isLoading() ? "Loading..." : loopo.getStatus(), juce::dontSendNotification);
}

void Loopo2Editor::timerCallback()
{
    for (int note = 0; note < kNumNotes; ++note)
        rows[(size_t) note]->setSounding (loopo.getEngine().isNoteSounding (note));
    if (outputsReadout.isVisible())
        updateOutputsReadout();
}

void Loopo2Editor::updateOutputsReadout()
{
    const int channels = loopo.getLastBlockChannels();
    const auto text = channels == 0
        ? juce::String ("Outputs from the host: no audio processed yet")
        : "Outputs from the host: " + Loopo2Processor::describeOutputs (loopo.getActiveOutputMask())
              + " (" + juce::String (channels) + " channels per block)";
    if (outputsReadout.getText() != text)
        outputsReadout.setText (text, juce::dontSendNotification);
}

void Loopo2Editor::loadPresetClicked()
{
    const auto folder = Loopo2Processor::getDefaultPresetFolder();
    folder.createDirectory();
    chooser = std::make_unique<juce::FileChooser> ("Load a Loopo2 preset", folder,
                                                   juce::String ("*") + Loopo2Processor::kPresetExtension);
    chooser->launchAsync (juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
                          [this] (const juce::FileChooser& fc)
                          {
                              const auto file = fc.getResult();
                              if (file.existsAsFile())
                                  loopo.loadPreset (file);
                          });
}

void Loopo2Editor::savePresetClicked()
{
    const auto folder = Loopo2Processor::getDefaultPresetFolder();
    folder.createDirectory();
    auto name = juce::File::createLegalFileName (loopo.getPresetName());
    if (name.isEmpty())
        name = "Untitled";

    chooser = std::make_unique<juce::FileChooser> ("Save Loopo2 preset",
                                                   folder.getChildFile (name + Loopo2Processor::kPresetExtension),
                                                   juce::String ("*") + Loopo2Processor::kPresetExtension);
    chooser->launchAsync (juce::FileBrowserComponent::saveMode
                              | juce::FileBrowserComponent::canSelectFiles
                              | juce::FileBrowserComponent::warnAboutOverwriting,
                          [this] (const juce::FileChooser& fc)
                          {
                              auto file = fc.getResult();
                              if (file == juce::File())
                                  return;
                              if (! file.hasFileExtension (Loopo2Processor::kPresetExtension))
                                  file = file.withFileExtension (Loopo2Processor::kPresetExtension);
                              loopo.savePreset (file);
                          });
}

void Loopo2Editor::loadFolderClicked()
{
    chooser = std::make_unique<juce::FileChooser> ("Choose a folder of loops",
                                                   juce::File::getSpecialLocation (juce::File::userMusicDirectory));
    chooser->launchAsync (juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectDirectories,
                          [this] (const juce::FileChooser& fc)
                          {
                              const auto folder = fc.getResult();
                              if (folder.isDirectory())
                                  loopo.loadFolderAsync (Loopo2Processor::kDefaultFirstNote, folder);
                          });
}

} // namespace loopo2
