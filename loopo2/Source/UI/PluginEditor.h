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
//   status line                                                 [Undo] [Redo]
//
// Selecting rows (click the key or the name): click selects one,
// shift-click selects a range, cmd-click adds/removes one. Delete clears the
// selected loops, cmd-A selects all, Esc deselects.
//
// Dragging a row's name moves the selection (or just that row, if it isn't
// selected):
//   plain drag   move; loops at the targets are replaced
//   option-drag  copy; the originals stay
//   cmd-drag     permute; nothing is lost: one note swaps, several slide the
//                loops in the way into the gaps
//   to another Loopo2 window: copy (with output and speed)
//   anywhere else (Finder, Logic): the loops as audio files
// Cmd-Z / shift-cmd-Z undo and redo (when the window has keyboard focus;
// the buttons always work).
class Loopo2Editor : public juce::AudioProcessorEditor,
                     public juce::DragAndDropContainer,
                     private RowHost,
                     private juce::ChangeListener,
                     private juce::Timer
{
public:
    explicit Loopo2Editor (Loopo2Processor&);
    ~Loopo2Editor() override;

    void paint (juce::Graphics&) override;
    void resized() override;
    bool keyPressed (const juce::KeyPress&) override;

    // For tests: what the mouse would do, without the mouse.
    const NoteSelection& getSelection() const noexcept   { return selection; }
    void clickRowForTesting (int note, juce::ModifierKeys mods)  { rowMouseDown (note, mods); rowClicked (note, mods); }
    void beginDragForTesting (int fromNote)              { prepareDrag (fromNote); }
    void dropForTesting (Loopo2Editor& source, int targetNote, MoveMode mode)  { dropFrom (source, targetNote, mode); }
    juce::StringArray getDragFilesForTesting() const     { return filesForDrag(); }
    bool isUndoEnabledForTesting() const                 { return undoButton.isEnabled(); }
    void refreshForTesting()                             { refreshAll(); }
    void timerTickForTesting()                           { timerCallback(); }
    KeyRow& rowForTesting (int note)                     { return *rows[(size_t) note]; }

protected:
    bool shouldDropFilesWhenDraggedExternally (const juce::DragAndDropTarget::SourceDetails&,
                                                juce::StringArray& files, bool& canMoveFiles) override;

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
    void repaintRows();

    // RowHost
    bool isNoteSelected (int note) const override        { return selection.contains (note); }
    void rowMouseDown (int note, const juce::ModifierKeys&) override;
    void rowClicked (int note, const juce::ModifierKeys&) override;
    void rowDragStarted (KeyRow&) override;
    bool canAcceptNoteDrag (const juce::DragAndDropTarget::SourceDetails&) const override;
    void noteDragHover (int note, const juce::DragAndDropTarget::SourceDetails&) override;
    void noteDragExit() override;
    void notesDropped (int note, const juce::DragAndDropTarget::SourceDetails&) override;
    void rowOutputChanged (int note, int bus) override;
    void rowSpeedChanged (int note, int speedIndex) override;

    void prepareDrag (int fromNote);
    void dropFrom (Loopo2Editor& source, int targetNote, MoveMode);
    juce::StringArray filesForDrag() const;
    static Loopo2Editor* editorForDrag (const juce::DragAndDropTarget::SourceDetails&);
    NoteSet editTargets (int note) const;   // the selection if `note` is in it, else just `note`

    NoteSelection selection;
    NoteSet draggedNotes;     // what this editor is dragging, if anything
    int dragFromNote = -1;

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
    juce::Label loadReadout;      // audio load etc. (diagnostic)
    juce::Label positionReadout;  // host beat position vs sample count (diagnostic)
    juce::ToggleButton logButton { "Log to /tmp/loopo2-logs" };   // Diagnostics.h
    juce::Label logFileLabel;
    void updateLogControls();
    int loadReadoutTicks = 0;
    void updateOutputsReadout();

    juce::Viewport viewport;
    juce::Component rowsHolder;
    std::vector<std::unique_ptr<KeyRow>> rows;   // index = note

    juce::Label statusLabel;
    juce::TextButton undoButton { "Undo" };
    juce::TextButton redoButton { "Redo" };
    std::unique_ptr<juce::FileChooser> chooser;
    juce::TooltipWindow tooltips { this };

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (Loopo2Editor)
};

} // namespace loopo2
