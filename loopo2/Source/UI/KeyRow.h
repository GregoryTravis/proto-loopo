#pragma once

#include "Plugin/PluginProcessor.h"

#include <juce_gui_basics/juce_gui_basics.h>

namespace loopo2
{

// One row of the editor: a piano key for `note`, the loop's name, and its
// controls.
//
//  [key][ name ............ ][Replace…][x][Out 1 v][1x v]
//
// - Click the key to audition the note.
// - Drop audio files (from Finder or another Loopo2 instance) onto a row to
//   load them; several files fill consecutive notes; a folder loads as a bank.
// - Drag the name out to drop the loop somewhere else (another Loopo2
//   instance, Finder, Logic). If the original file is gone, a FLAC copy of the
//   embedded audio is written to a temp folder and dragged instead.
class KeyRow : public juce::Component,
               public juce::FileDragAndDropTarget
{
public:
    static constexpr int kKeyWidth = 70;

    KeyRow (Loopo2Processor& processor, int note);

    int getNote() const noexcept { return note; }

    void refreshFromModel();          // re-read name/output/speed
    void setSounding (bool);          // highlight while the note plays

    void paint (juce::Graphics&) override;
    void resized() override;
    void mouseDown (const juce::MouseEvent&) override;
    void mouseUp (const juce::MouseEvent&) override;
    void mouseDrag (const juce::MouseEvent&) override;

    bool isInterestedInFileDrag (const juce::StringArray& files) override;
    void fileDragEnter (const juce::StringArray&, int, int) override  { setDropHighlight (true); }
    void fileDragExit (const juce::StringArray&) override              { setDropHighlight (false); }
    void filesDropped (const juce::StringArray& files, int, int) override;

    static bool isBlackKey (int note) noexcept;

private:
    void chooseFile();
    void setDropHighlight (bool);
    juce::File fileForDragOut() const;

    Loopo2Processor& processor;
    const int note;
    bool sounding = false;
    bool dropHighlight = false;
    bool keyHeld = false;
    bool dragStarted = false;
    bool hasLoop = false;

    juce::Label nameLabel;
    juce::TextButton replaceButton { "Replace..." };
    juce::TextButton clearButton { "x" };
    juce::ComboBox outputBox;
    juce::ComboBox speedBox;
    std::unique_ptr<juce::FileChooser> chooser;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (KeyRow)
};

} // namespace loopo2
