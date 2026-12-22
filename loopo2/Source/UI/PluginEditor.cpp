#include "PluginEditor.h"

namespace loopo2
{

namespace
{
    // A file for dragging a loop out of Loopo2: the original if it still
    // exists, otherwise a FLAC copy of the embedded audio in a temp folder.
    juce::File fileForLoop (const LoopSlot& slot)
    {
        if (slot.sample == nullptr)
            return {};

        const juce::File original (slot.sample->originalPath);
        if (slot.sample->originalPath.isNotEmpty() && original.existsAsFile())
            return original;

        auto name = juce::File::createLegalFileName (slot.sample->name.isNotEmpty() ? slot.sample->name : "loop");
        auto dest = juce::File::getSpecialLocation (juce::File::tempDirectory)
                        .getChildFile ("Loopo2 drag").getChildFile (name + ".flac");
        return writeLoopAsFlac (*slot.sample, dest) ? dest : juce::File();
    }
}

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
    advancedButton.setToggleState (true, juce::dontSendNotification);   // shown by default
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
    loadReadout.setColour (juce::Label::textColourId, juce::Colours::lightgrey);
    loadReadout.setTooltip ("Loopo2's own share of the audio deadline: time spent in this plugin's audio "
                            "callback / the block's duration: average, peak over the last half second, and "
                            "the highest (max) since this Loopo2 was created. "
                            "'over budget' counts blocks where Loopo2 alone took longer than the block. "
                            "Position jumps: times the host's position wasn't where the previous block "
                            "ended (cycle and locates do this; random jumps would be suspicious).");
    addChildComponent (loadReadout);
    positionReadout.setColour (juce::Label::textColourId, juce::Colours::lightgrey);
    positionReadout.setTooltip ("Checks the host's beat position against the sample count while playing (all in samples). "
                                "Host step: how far the host's position for a block is from where the last block "
                                "ended, now and the worst since this Loopo2 was created (jumps aren't included). "
                                "Logic rounds its position, so up to about 1.4 at 120 bpm is normal. "
                                "Uneven: blocks more than 2 off. "
                                "Loopo2 vs host: Loopo2 counts samples and only re-syncs to the host when they're more "
                                "than 4 apart (more at very slow tempos); this is how far apart they are. "
                                "Re-syncs: how often that happened while playing; in steady playback it shouldn't grow. "
                                "v1 offset: how far from here v1 would be in a 4-beat loop; it works from the "
                                "sample position and tempo, so it's far off after a tempo change.");
    addChildComponent (positionReadout);

    logButton.setTooltip ("Write the diagnostic logs of every Loopo2 in the project, one file each: the last "
                          "minute or so of audio blocks (kept in memory all the time), then everything from "
                          "now on, until you turn it off. Turn it on right after a glitch, from any Loopo2 "
                          "window. Logs older than 2 days are deleted.");
    logButton.onClick = [this]
    {
        if (! DiagnosticLog::setLoggingForAll (logButton.getToggleState()))
            logFileLabel.setText ("Couldn't create a log file in /tmp/loopo2-logs", juce::dontSendNotification);
        updateLogControls();
    };
    addChildComponent (logButton);
    logFileLabel.setColour (juce::Label::textColourId, juce::Colours::lightgrey);
    addChildComponent (logFileLabel);

    // High notes at the top, like a piano roll.
    rows.resize (kNumNotes);
    for (int note = kNumNotes - 1; note >= 0; --note)
    {
        rows[(size_t) note] = std::make_unique<KeyRow> (loopo, static_cast<RowHost&> (*this), note);
        rowsHolder.addAndMakeVisible (*rows[(size_t) note]);
    }
    viewport.setViewedComponent (&rowsHolder, false);
    viewport.setScrollBarsShown (true, false);
    addAndMakeVisible (viewport);

    statusLabel.setColour (juce::Label::textColourId, juce::Colours::lightgrey);
    addAndMakeVisible (statusLabel);

    undoButton.onClick = [this] { loopo.undo(); };
    redoButton.onClick = [this] { loopo.redo(); };
    addAndMakeVisible (undoButton);
    addAndMakeVisible (redoButton);

    setWantsKeyboardFocus (true);

    setResizable (true, true);
    setResizeLimits (560, 300, 1600, 2000);
    setSize (720, 620);

    loopo.addChangeListener (this);
    refreshAll();
    startTimerHz (30);
    updateAdvancedVisibility();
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
        auto firstRow = r.removeFromTop (26);
        linearInterpolation.setBounds (firstRow.removeFromLeft (360));
        logButton.setBounds (firstRow.removeFromLeft (190));
        logFileLabel.setBounds (firstRow);
        outputsReadout.setBounds (r.removeFromTop (22));
        loadReadout.setBounds (r.removeFromTop (22));
        positionReadout.setBounds (r.removeFromTop (22));
    }

    auto bottom = r.removeFromBottom (24);
    redoButton.setBounds (bottom.removeFromRight (56).reduced (2));
    undoButton.setBounds (bottom.removeFromRight (56).reduced (2));
    statusLabel.setBounds (bottom);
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

void Loopo2Editor::updateLogControls()
{
    auto& diag = loopo.getDiagnostics();
    logButton.setToggleState (diag.isLogging(), juce::dontSendNotification);
    if (diag.isLogging())
    {
        logFileLabel.setText (diag.getLogFile().getFileName(), juce::dontSendNotification);
        logFileLabel.setTooltip (diag.getLogFile().getFullPathName());
    }
    else if (! logFileLabel.getText().startsWith ("Couldn't"))
    {
        logFileLabel.setText (diag.getLogFile() == juce::File() ? juce::String()
                                                                : "last: " + diag.getLogFile().getFileName(),
                              juce::dontSendNotification);
    }
}

void Loopo2Editor::updateAdvancedVisibility()
{
    linearInterpolation.setVisible (advancedButton.getToggleState());
    outputsReadout.setVisible (advancedButton.getToggleState());
    loadReadout.setVisible (advancedButton.getToggleState());
    positionReadout.setVisible (advancedButton.getToggleState());
    logButton.setVisible (kDiagnosticsCompiledIn && advancedButton.getToggleState());
    logFileLabel.setVisible (kDiagnosticsCompiledIn && advancedButton.getToggleState());
    updateLogControls();
    loadReadoutTicks = 1000;   // update on the next timer tick
    if (loadReadout.getText().isEmpty())
        loadReadout.setText ("Audio load: no audio processed yet", juce::dontSendNotification);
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
    if (auto restored = loopo.takeSelectionToRestore())
    {
        selection.notes = *restored;
        if (! selection.contains (selection.anchor))
            selection.anchor = -1;
        for (int n = 0; n < kNumNotes && selection.anchor < 0; ++n)
            if (selection.notes.test ((size_t) n))
                selection.anchor = n;
        repaintRows();
    }

    for (auto& row : rows)
        row->refreshFromModel();

    const auto name = loopo.getPresetName();
    if (presetName.getText() != name && ! presetName.hasKeyboardFocus (true))
        presetName.setText (name, juce::dontSendNotification);

    statusLabel.setText (loopo.isLoading() && loopo.getStatus().isEmpty() ? "Loading..." : loopo.getStatus(),
                         juce::dontSendNotification);

    undoButton.setEnabled (loopo.canUndo());
    redoButton.setEnabled (loopo.canRedo());
    undoButton.setTooltip (loopo.canUndo() ? "Undo " + loopo.getUndoDescription() + " (cmd-Z)" : juce::String());
    redoButton.setTooltip (loopo.canRedo() ? "Redo " + loopo.getRedoDescription() + " (shift-cmd-Z)" : juce::String());
}

void Loopo2Editor::repaintRows()
{
    for (auto& row : rows)
        row->repaint();
}

//==============================================================================
// Selection and drags

NoteSet Loopo2Editor::editTargets (int note) const
{
    if (selection.contains (note))
        return selection.notes;
    NoteSet one;
    if (juce::isPositiveAndBelow (note, kNumNotes))
        one.set ((size_t) note);
    return one;
}

void Loopo2Editor::rowMouseDown (int note, const juce::ModifierKeys& mods)
{
    grabKeyboardFocus();
    // A plain press on an unselected row selects it right away, so a drag
    // that starts now drags it. Everything else happens on mouse up.
    if (! mods.isCommandDown() && ! mods.isShiftDown() && ! selection.contains (note))
    {
        selection.selectOnly (note);
        repaintRows();
    }
}

void Loopo2Editor::rowClicked (int note, const juce::ModifierKeys& mods)
{
    if (mods.isCommandDown())     selection.toggle (note);
    else if (mods.isShiftDown())  selection.extendTo (note);
    else                          selection.selectOnly (note);
    repaintRows();
}

void Loopo2Editor::prepareDrag (int fromNote)
{
    if (! selection.contains (fromNote))
        selection.selectOnly (fromNote);
    draggedNotes = selection.notes;
    dragFromNote = fromNote;
    repaintRows();
}

void Loopo2Editor::rowDragStarted (KeyRow& row)
{
    prepareDrag (row.getNote());

    const auto slots = loopo.getSlots();
    bool anyLoop = false;
    for (int n = 0; n < kNumNotes; ++n)
        anyLoop = anyLoop || (draggedNotes.test ((size_t) n) && slots[(size_t) n].sample != nullptr);
    if (! anyLoop)
        return;

    // Inside JUCE windows (this one, other Loopo2 windows in the same host)
    // this is a JUCE drag; leaving them, it turns into a file drag
    // (shouldDropFilesWhenDraggedExternally).
    startDragging (KeyRow::kDragDescription, &row, juce::ScaledImage(), true);
}

Loopo2Editor* Loopo2Editor::editorForDrag (const juce::DragAndDropTarget::SourceDetails& details)
{
    if (details.description.toString() != KeyRow::kDragDescription || details.sourceComponent == nullptr)
        return nullptr;
    return details.sourceComponent->findParentComponentOfClass<Loopo2Editor>();
}

bool Loopo2Editor::canAcceptNoteDrag (const juce::DragAndDropTarget::SourceDetails& details) const
{
    return editorForDrag (details) != nullptr;
}

void Loopo2Editor::noteDragHover (int note, const juce::DragAndDropTarget::SourceDetails& details)
{
    auto* source = editorForDrag (details);
    if (source == nullptr)
        return;
    const int delta = clampDelta (source->draggedNotes, note - source->dragFromNote);
    const auto targets = shiftNotes (source->draggedNotes, delta);
    for (int n = 0; n < kNumNotes; ++n)
        rows[(size_t) n]->setDropHighlight (targets.test ((size_t) n));
}

void Loopo2Editor::noteDragExit()
{
    for (auto& row : rows)
        row->setDropHighlight (false);
}

void Loopo2Editor::notesDropped (int note, const juce::DragAndDropTarget::SourceDetails& details)
{
    auto* source = editorForDrag (details);
    if (source == nullptr)
        return;
    const auto mods = juce::ModifierKeys::getCurrentModifiersRealtime();
    const auto mode = mods.isCommandDown() ? MoveMode::permute
                    : mods.isAltDown()     ? MoveMode::copy
                                           : MoveMode::move;
    dropFrom (*source, note, mode);
}

void Loopo2Editor::dropFrom (Loopo2Editor& source, int targetNote, MoveMode mode)
{
    const auto notes = source.draggedNotes;
    const int delta = clampDelta (notes, targetNote - source.dragFromNote);
    const auto landed = shiftNotes (notes, delta);
    // Undo reselects what was dragged (here: the same notes for a move; for a
    // drop from another window, what was selected here before); redo
    // reselects where it landed.
    const Loopo2Processor::SelectionHint hint { &source == this ? notes : selection.notes, landed };

    if (&source == this)
        loopo.moveNotes (notes, delta, mode, hint);
    else
        loopo.pasteNotesFrom (source.loopo.getSlots(), notes, delta, hint);   // another instance: always a copy

    selection.notes = landed;
    selection.anchor = juce::jlimit (0, kNumNotes - 1, targetNote);
    repaintRows();
    grabKeyboardFocus();
}

juce::StringArray Loopo2Editor::filesForDrag() const
{
    juce::StringArray files;
    const auto slots = loopo.getSlots();
    for (int n = 0; n < kNumNotes; ++n)
        if (draggedNotes.test ((size_t) n))
        {
            const auto f = fileForLoop (slots[(size_t) n]);
            if (f.existsAsFile())
                files.add (f.getFullPathName());
        }
    return files;
}

bool Loopo2Editor::shouldDropFilesWhenDraggedExternally (const juce::DragAndDropTarget::SourceDetails& details,
                                                         juce::StringArray& files, bool& canMoveFiles)
{
    if (details.description.toString() != KeyRow::kDragDescription)
        return false;
    files = filesForDrag();
    canMoveFiles = false;
    return ! files.isEmpty();
}

void Loopo2Editor::rowOutputChanged (int note, int bus)
{
    const auto targets = editTargets (note);
    if (targets.count() > 1) loopo.setOutputForNotes (targets, bus, Loopo2Processor::SelectionHint { selection.notes, selection.notes });
    else                     loopo.setLoopOutput (note, bus);
}

void Loopo2Editor::rowSpeedChanged (int note, int speedIndex)
{
    const auto targets = editTargets (note);
    if (targets.count() > 1) loopo.setSpeedForNotes (targets, speedIndex, Loopo2Processor::SelectionHint { selection.notes, selection.notes });
    else                     loopo.setLoopSpeed (note, speedIndex);
}

bool Loopo2Editor::keyPressed (const juce::KeyPress& key)
{
    const auto mods = key.getModifiers();
    const int code = key.getKeyCode();

    if (mods.isCommandDown() && (code == 'z' || code == 'Z'))
    {
        if (mods.isShiftDown()) loopo.redo();
        else                    loopo.undo();
        return true;
    }
    if (mods.isCommandDown() && (code == 'a' || code == 'A'))
    {
        selection.notes.set();
        repaintRows();
        return true;
    }
    if (code == juce::KeyPress::escapeKey)
    {
        selection.clear();
        repaintRows();
        return true;
    }
    if ((code == juce::KeyPress::deleteKey || code == juce::KeyPress::backspaceKey) && selection.notes.any())
    {
        loopo.clearNotes (selection.notes, Loopo2Processor::SelectionHint { selection.notes, selection.notes });
        return true;
    }
    return false;
}

void Loopo2Editor::timerCallback()
{
    for (int note = 0; note < kNumNotes; ++note)
        rows[(size_t) note]->setSounding (loopo.getEngine().isNoteSounding (note));
    if (outputsReadout.isVisible())
        updateOutputsReadout();

    // Twice a second: the load readout (peak is "since last update").
    if (loadReadout.isVisible() && ++loadReadoutTicks >= 15)
    {
        loadReadoutTicks = 0;
        updateLogControls();    // another Loopo2's window may have switched logging on or off
        const auto s = loopo.takeAudioStats();
        loadReadout.setText (s.lastBlockSize == 0
                                 ? juce::String ("Audio load: no audio processed yet")
                                 : "Load: " + juce::String (s.averageLoadPercent, 1) + "% avg, "
                                       + juce::String (s.peakLoadPercent, 1) + "% peak, "
                                       + juce::String (s.peakLoadEverPercent, 1) + "% max; over budget: "
                                       + juce::String (s.overBudgetBlocks) + "; block "
                                       + juce::String (s.lastBlockSize) + "; jumps: "
                                       + juce::String (s.positionJumps) + "; stuck playhead: "
                                       + juce::String (s.stalePositions),
                             juce::dontSendNotification);
        positionReadout.setText ("Host step " + juce::String (s.positionErrorSamples, 2) + " / "
                                     + juce::String (s.worstPositionErrorSamples, 2) + " worst; uneven: "
                                     + juce::String (s.unevenBlocks) + "; Loopo2 vs host "
                                     + juce::String (s.hostOffsetSamples, 2) + " / "
                                     + juce::String (s.worstHostOffsetSamples, 2) + " worst; re-syncs: "
                                     + juce::String (s.resyncs) + "; v1 offset: "
                                     + (s.v1OffsetSamples.has_value() ? juce::String (*s.v1OffsetSamples, 1) + " samples"
                                                                      : juce::String ("not played yet")),
                                 juce::dontSendNotification);
    }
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
