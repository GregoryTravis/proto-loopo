#pragma once

#include "Plugin/PluginProcessor.h"

#include <juce_gui_basics/juce_gui_basics.h>

namespace loopo2
{

class KeyRow;

// What a row needs from the editor: selection, drags between rows, and
// edits that may apply to the whole selection.
class RowHost
{
public:
    virtual ~RowHost() = default;
    virtual bool isNoteSelected (int note) const = 0;
    virtual void rowMouseDown (int note, const juce::ModifierKeys&) = 0;
    virtual void rowClicked (int note, const juce::ModifierKeys&) = 0;   // mouse up, no drag
    virtual void rowDragStarted (KeyRow&) = 0;
    virtual bool canAcceptNoteDrag (const juce::DragAndDropTarget::SourceDetails&) const = 0;
    virtual void noteDragHover (int note, const juce::DragAndDropTarget::SourceDetails&) = 0;
    virtual void noteDragExit() = 0;
    virtual void notesDropped (int note, const juce::DragAndDropTarget::SourceDetails&) = 0;
    virtual void rowOutputChanged (int note, int bus) = 0;
    virtual void rowSpeedChanged (int note, int speedIndex) = 0;
};

// One row of the editor: a piano key for `note`, the loop's name, and its
// controls.
//
//  [key][ name ............ ][Replace…][x][Main v][1x v]
//
// - Click the key to audition the note. Clicking the key or the name also
//   selects (click / shift-click / cmd-click, see the editor).
// - Drop audio files (from Finder or another Loopo2 instance) onto a row to
//   load them; several files fill consecutive notes; a folder loads as a bank.
// - Drag the name to move the selected loops (the editor decides what a drop
//   means). Dragged outside Loopo2, they become files.
class KeyRow : public juce::Component,
               public juce::FileDragAndDropTarget,
               public juce::DragAndDropTarget
{
public:
    static constexpr int kKeyWidth = 70;
    static constexpr const char* kDragDescription = "loopo2-notes";

    KeyRow (Loopo2Processor& processor, RowHost& host, int note);
    // Releases the key if the mouse is still holding it: the window can close
    // mid-click (Logic closing the plug-in window, a track being deleted),
    // and then mouseUp never comes and the note would sound for ever.
    ~KeyRow() override;

    int getNote() const noexcept { return note; }

    void refreshFromModel();          // re-read name/output/speed
    void setSounding (bool);          // highlight while the note plays
    void setDropHighlight (bool);     // a drag would land here

    void paint (juce::Graphics&) override;
    void resized() override;
    void mouseDown (const juce::MouseEvent&) override;
    void mouseUp (const juce::MouseEvent&) override;
    void mouseDrag (const juce::MouseEvent&) override;

    bool isInterestedInFileDrag (const juce::StringArray& files) override;
    void fileDragEnter (const juce::StringArray&, int, int) override  { setDropHighlight (true); }
    void fileDragExit (const juce::StringArray&) override              { setDropHighlight (false); }
    void filesDropped (const juce::StringArray& files, int, int) override;

    bool isInterestedInDragSource (const SourceDetails&) override;
    void itemDragEnter (const SourceDetails&) override;
    void itemDragMove (const SourceDetails&) override;
    void itemDragExit (const SourceDetails&) override;
    void itemDropped (const SourceDetails&) override;

    static bool isBlackKey (int note) noexcept;

private:
    void chooseFile();
    void layoutNameArea();

    Loopo2Processor& processor;
    RowHost& host;
    const int note;
    bool sounding = false;
    bool dropHighlight = false;
    bool keyHeld = false;
    bool dragStarted = false;
    bool hasLoop = false;

    juce::Label nameLabel;
    juce::Rectangle<int> nameArea, waveArea;
    std::vector<float> overview;
    juce::TextButton replaceButton { "Replace..." };
    juce::TextButton clearButton { "x" };
    juce::ComboBox outputBox;
    juce::ComboBox speedBox;
    std::unique_ptr<juce::FileChooser> chooser;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (KeyRow)
};

} // namespace loopo2
