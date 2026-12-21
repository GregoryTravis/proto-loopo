#include "KeyRow.h"

namespace loopo2
{

bool KeyRow::isBlackKey (int n) noexcept
{
    switch (n % 12)
    {
        case 1: case 3: case 6: case 8: case 10: return true;
        default: return false;
    }
}

KeyRow::KeyRow (Loopo2Processor& p, RowHost& h, int n)
    : processor (p), host (h), note (n)
{
    nameLabel.setInterceptsMouseClicks (false, false);   // the row handles drags
    nameLabel.setMinimumHorizontalScale (0.6f);
    nameLabel.setJustificationType (juce::Justification::centredRight);
    addAndMakeVisible (nameLabel);

    replaceButton.setTooltip ("Choose an audio file for this note");
    replaceButton.onClick = [this] { chooseFile(); };
    addAndMakeVisible (replaceButton);

    clearButton.setTooltip ("Remove the loop from this note");
    clearButton.onClick = [this] { processor.clearLoop (note); };
    addAndMakeVisible (clearButton);

    for (int bus = 1; bus <= kNumOutputBuses; ++bus)
        outputBox.addItem (outputBusName (bus - 1), bus);
    outputBox.setTooltip ("Output for this loop. Main is this track's own channel strip. "
                          "3-4 and up go to their own aux channel in Logic (Multi Output version; "
                          "add auxes with the + at the bottom of the channel strip). In Logic, an "
                          "output with no aux plays on the main channel strip. On a selected row, "
                          "sets every selected loop.");
    outputBox.onChange = [this] { host.rowOutputChanged (note, outputBox.getSelectedId() - 1); };
    addAndMakeVisible (outputBox);

    for (int i = 0; i < kNumSpeeds; ++i)
        speedBox.addItem (kSpeedNames[i], i + 1);
    speedBox.setTooltip ("Speed for this loop (multiplied by the global speed). "
                         "On a selected row, sets every selected loop.");
    speedBox.onChange = [this] { host.rowSpeedChanged (note, speedBox.getSelectedId() - 1); };
    addAndMakeVisible (speedBox);

    refreshFromModel();
}

void KeyRow::refreshFromModel()
{
    const auto slot = processor.getSlot (note);
    hasLoop = slot.sample != nullptr;

    nameLabel.setText (hasLoop ? slot.sample->name : juce::String(), juce::dontSendNotification);
    overview = hasLoop ? slot.sample->overview : std::vector<float>();
    layoutNameArea();
    nameLabel.setTooltip (hasLoop ? slot.sample->originalPath : juce::String());
    outputBox.setSelectedId (slot.outputBus + 1, juce::dontSendNotification);
    speedBox.setSelectedId (slot.speedIndex + 1, juce::dontSendNotification);

    clearButton.setEnabled (hasLoop);
    outputBox.setEnabled (hasLoop);
    speedBox.setEnabled (hasLoop);
    repaint();
}

void KeyRow::setSounding (bool s)
{
    if (s != sounding)
    {
        sounding = s;
        repaint();
    }
}

void KeyRow::setDropHighlight (bool h)
{
    if (h != dropHighlight)
    {
        dropHighlight = h;
        repaint();
    }
}

void KeyRow::paint (juce::Graphics& g)
{
    auto bounds = getLocalBounds();
    const bool black = isBlackKey (note);

    // Row background (alternating like a piano roll).
    g.setColour (black ? juce::Colour (0xff23262b) : juce::Colour (0xff2c3036));
    g.fillRect (bounds);

    if (host.isNoteSelected (note))
    {
        g.setColour (juce::Colour (0xff3d6fb4).withAlpha (0.55f));
        g.fillRect (bounds);
    }

    if (dropHighlight)
    {
        g.setColour (juce::Colours::orange.withAlpha (0.35f));
        g.fillRect (bounds);
    }

    // The key.
    auto key = bounds.removeFromLeft (kKeyWidth);
    const auto keyColour = sounding ? juce::Colour (0xff4fc3f7)
                         : black    ? juce::Colour (0xff111111)
                                    : juce::Colour (0xfff2f2f2);
    if (black)
    {
        g.setColour (juce::Colour (0xfff2f2f2));
        g.fillRect (key);
        g.setColour (keyColour);
        g.fillRect (key.withWidth (kKeyWidth * 6 / 10).reduced (0, 1));
    }
    else
    {
        g.setColour (keyColour);
        g.fillRect (key);
    }

    // Note name, Logic convention (middle C = C3).
    g.setColour (black && ! sounding ? juce::Colours::lightgrey : juce::Colours::black);
    if (black)
        g.setColour (juce::Colours::darkgrey);
    if (host.isNoteSelected (note))
    {
        g.setColour (juce::Colour (0xff3d6fb4));
        g.drawRect (key, 2);
        g.setColour (black ? juce::Colours::darkgrey : juce::Colours::black);
    }
    g.setFont (juce::FontOptions (11.0f));
    g.drawText (juce::MidiMessage::getMidiNoteName (note, true, true, 3),
                key.reduced (4, 0), juce::Justification::centredRight);

    // Line between rows; stronger at each C.
    g.setColour (note % 12 == 0 ? juce::Colour (0xff6b7079) : juce::Colour (0xff3a3e45));
    g.drawHorizontalLine (getHeight() - 1, 0.0f, (float) getWidth());

    if (hasLoop && ! overview.empty() && ! waveArea.isEmpty())
    {
        // Peaks as a mirrored bar graph, one column per pixel. While the
        // note sounds it grows to the full row height and brightens (as v1's
        // thumbnail did), a visual cue for what's playing.
        // Also a few pixels wider while sounding, for a throb (v1's thumbnail
        // grew in both directions).
        const auto area = waveArea.toFloat().reduced (sounding ? 0.0f : 3.0f, 3.0f);
        const float mid = area.getCentreY(), half = area.getHeight() * 0.5f * (sounding ? 1.0f : 0.55f);
        float overall = 0.0f;
        for (auto p : overview)
            overall = juce::jmax (overall, p);
        const float scale = overall > 0.0f ? 1.0f / overall : 0.0f;
        g.setColour (sounding ? juce::Colour (0xffb8dcff) : juce::Colour (0xff7fb2e5).withAlpha (0.8f));
        const int width = (int) area.getWidth();
        for (int x = 0; x < width; ++x)
        {
            const auto i0 = (size_t) ((size_t) x * overview.size() / (size_t) width);
            const auto i1 = juce::jmax (i0 + 1, (size_t) ((size_t) (x + 1) * overview.size() / (size_t) width));
            float peak = 0.0f;
            for (auto i = i0; i < i1 && i < overview.size(); ++i)
                peak = juce::jmax (peak, overview[i]);
            const float h = juce::jlimit (0.5f, half, peak * scale * half);
            g.fillRect (area.getX() + (float) x, mid - h, 1.0f, 2.0f * h);
        }
    }

    if (! hasLoop)
    {
        g.setColour (juce::Colours::grey.withAlpha (0.5f));
        g.setFont (juce::FontOptions (12.0f));
        g.drawText ("drop a file", nameArea.reduced (4, 0), juce::Justification::centredLeft);
    }
}

void KeyRow::resized()
{
    auto r = getLocalBounds().reduced (0, 1);
    r.removeFromLeft (kKeyWidth + 4);

    speedBox.setBounds (r.removeFromRight (70));
    r.removeFromRight (4);
    outputBox.setBounds (r.removeFromRight (78));
    r.removeFromRight (4);
    clearButton.setBounds (r.removeFromRight (24));
    r.removeFromRight (2);
    replaceButton.setBounds (r.removeFromRight (78));
    r.removeFromRight (4);
    nameArea = r;
    layoutNameArea();
}

// The waveform starts at the left of the name area and runs right up to the
// loop's name, which sits at the right end.
void KeyRow::layoutNameArea()
{
    auto r = nameArea;
    const auto font = nameLabel.getFont();
    const int textWidth = juce::jmin (r.getWidth() * 2 / 3,
                                      (int) std::ceil (juce::GlyphArrangement::getStringWidth (font, nameLabel.getText())) + 12);
    nameLabel.setBounds (r.removeFromRight (textWidth));
    r.removeFromRight (6);
    waveArea = r.getWidth() >= 24 ? r.withTrimmedLeft (4) : juce::Rectangle<int>();
    repaint();
}

KeyRow::~KeyRow()
{
    if (keyHeld)
        processor.getGuiKeys().noteOff (note);
}

void KeyRow::mouseDown (const juce::MouseEvent& e)
{
    dragStarted = false;
    if (e.x < kKeyWidth)
    {
        keyHeld = true;
        processor.getGuiKeys().noteOn (note);
    }
    host.rowMouseDown (note, e.mods);
}

void KeyRow::mouseUp (const juce::MouseEvent& e)
{
    if (keyHeld)
    {
        keyHeld = false;
        processor.getGuiKeys().noteOff (note);
    }
    if (! dragStarted)
        host.rowClicked (note, e.mods);
}

void KeyRow::mouseDrag (const juce::MouseEvent& e)
{
    // Dragging from the name area moves loops; the key just plays.
    if (keyHeld || dragStarted || e.mouseDownPosition.x < kKeyWidth)
        return;
    if (e.getDistanceFromDragStart() < 6)
        return;

    dragStarted = true;
    host.rowDragStarted (*this);
}

bool KeyRow::isInterestedInDragSource (const SourceDetails& details)
{
    return host.canAcceptNoteDrag (details);
}

void KeyRow::itemDragEnter (const SourceDetails& details)   { host.noteDragHover (note, details); }
void KeyRow::itemDragMove (const SourceDetails& details)    { host.noteDragHover (note, details); }
void KeyRow::itemDragExit (const SourceDetails&)            { host.noteDragExit(); }

void KeyRow::itemDropped (const SourceDetails& details)
{
    host.noteDragExit();
    host.notesDropped (note, details);
}

bool KeyRow::isInterestedInFileDrag (const juce::StringArray& files)
{
    for (const auto& path : files)
    {
        const juce::File f (path);
        if (f.isDirectory() || isSupportedAudioFile (f))
            return true;
    }
    return false;
}

void KeyRow::filesDropped (const juce::StringArray& paths, int, int)
{
    setDropHighlight (false);

    juce::Array<juce::File> files;
    for (const auto& path : paths)
    {
        const juce::File f (path);
        if (f.isDirectory())
        {
            // A folder loads as a bank starting at this note.
            processor.loadFolderAsync (note, f);
            return;
        }
        if (isSupportedAudioFile (f))
            files.add (f);
    }
    processor.loadFilesAsync (note, files);
}

void KeyRow::chooseFile()
{
    const auto slot = processor.getSlot (note);
    auto start = slot.sample != nullptr ? juce::File (slot.sample->originalPath).getParentDirectory()
                                        : juce::File::getSpecialLocation (juce::File::userMusicDirectory);

    chooser = std::make_unique<juce::FileChooser> (
        "Choose a loop for " + juce::MidiMessage::getMidiNoteName (note, true, true, 3),
        start, getAudioFormatManager().getWildcardForAllFormats());

    chooser->launchAsync (juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
                          [this] (const juce::FileChooser& fc)
                          {
                              const auto result = fc.getResult();
                              if (result.existsAsFile())
                                  processor.loadFileAsync (note, result);
                          });
}

} // namespace loopo2
