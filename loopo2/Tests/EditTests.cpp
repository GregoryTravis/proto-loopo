// Rearranging loops, selection, undo/redo, and the editor's mouse/keyboard
// handling (driven through its test hooks rather than real mouse events).

#include "Plugin/PluginProcessor.h"
#include "UI/PluginEditor.h"

#include <atomic>
#include <thread>

using namespace loopo2;

namespace
{

LoopSamplePtr namedLoop (const juce::String& name, float value = 0.5f)
{
    juce::AudioBuffer<float> b (2, 1000);
    for (int ch = 0; ch < 2; ++ch)
        juce::FloatVectorOperations::fill (b.getWritePointer (ch), value, 1000);
    return makeLoopFromAudio (b, 44100.0, name).sample;
}

// "a b - c" style picture of slots [from, from+count): loop names, '-' = empty.
juce::String picture (const SlotArray& s, int from, int count)
{
    juce::StringArray parts;
    for (int n = from; n < from + count; ++n)
        parts.add (s[(size_t) n].sample != nullptr ? s[(size_t) n].sample->name : "-");
    return parts.joinIntoString (" ");
}

SlotArray slotsFrom (int from, const juce::String& names)
{
    SlotArray s {};
    auto tokens = juce::StringArray::fromTokens (names, " ", "");
    for (int i = 0; i < tokens.size(); ++i)
        if (tokens[i] != "-")
            s[(size_t) (from + i)].sample = namedLoop (tokens[i]);
    return s;
}

NoteSet notesOf (std::initializer_list<int> notes)
{
    NoteSet s;
    for (auto n : notes)
        s.set ((size_t) n);
    return s;
}

class EditTests : public juce::UnitTest
{
public:
    EditTests() : juce::UnitTest ("Edits", "Loopo2") {}

    void runTest() override
    {
        //======================================================================
        // Pure slot edits
        beginTest ("move: the loop moves and replaces what was there");
        {
            auto s = slotsFrom (10, "a b c d");
            expectEquals (picture (applyMove (s, notesOf ({ 10 }), 2, MoveMode::move), 10, 4), juce::String ("- b a d"));
        }

        beginTest ("copy: the original stays");
        {
            auto s = slotsFrom (10, "a b c d");
            expectEquals (picture (applyMove (s, notesOf ({ 10 }), 2, MoveMode::copy), 10, 4), juce::String ("a b a d"));
        }

        beginTest ("permute one note: swap");
        {
            auto s = slotsFrom (10, "a b c d");
            expectEquals (picture (applyMove (s, notesOf ({ 10 }), 3, MoveMode::permute), 10, 4), juce::String ("d b c a"));
            expectEquals (picture (applyMove (s, notesOf ({ 11 }), 1, MoveMode::permute), 10, 4), juce::String ("a c b d"));
        }

        beginTest ("permute several: the selection moves, the others slide into the gaps");
        {
            auto s = slotsFrom (10, "a b c d e f");
            expectEquals (picture (applyMove (s, notesOf ({ 11, 12 }), 2, MoveMode::permute), 10, 6),
                          juce::String ("a d e b c f"));
            expectEquals (picture (applyMove (s, notesOf ({ 13, 14 }), -3, MoveMode::permute), 10, 6),
                          juce::String ("d e a b c f"));
            // Non-contiguous selection keeps its spacing.
            expectEquals (picture (applyMove (s, notesOf ({ 10, 12 }), 1, MoveMode::permute), 10, 6),
                          juce::String ("b a d c e f"));
            // Nothing is lost.
            auto moved = applyMove (s, notesOf ({ 10, 12, 15 }), 5, MoveMode::permute);
            int count = 0;
            for (auto& slot : moved)
                count += slot.sample != nullptr ? 1 : 0;
            expectEquals (count, 6);
        }

        beginTest ("several notes, plain move: targets replaced, sources emptied");
        {
            auto s = slotsFrom (10, "a b c d e");
            expectEquals (picture (applyMove (s, notesOf ({ 10, 11 }), 1, MoveMode::move), 10, 5), juce::String ("- a b d e"));
            expectEquals (picture (applyMove (s, notesOf ({ 10, 11 }), 3, MoveMode::move), 10, 5), juce::String ("- - c a b"));
        }

        beginTest ("empty slots in a move or copy don't wipe the target");
        {
            auto s = slotsFrom (10, "a - c d");
            expectEquals (picture (applyMove (s, notesOf ({ 10, 11 }), 2, MoveMode::move), 10, 4), juce::String ("- - a d"));
        }

        beginTest ("moves are clamped to the keyboard");
        {
            auto s = slotsFrom (125, "a b c");
            expectEquals (clampDelta (notesOf ({ 125, 126 }), 10), 1);
            expectEquals (clampDelta (notesOf ({ 2, 5 }), -10), -2);
            expectEquals (picture (applyMove (s, notesOf ({ 125 }), 50, MoveMode::move), 125, 3), juce::String ("- b a"));
            expect (sameSlots (applyMove (s, NoteSet(), 3, MoveMode::move), s));
        }

        beginTest ("paste from another instance copies loops with their settings");
        {
            auto source = slotsFrom (40, "x y");
            source[40].outputBus = 3;
            source[41].speedIndex = 4;
            auto target = slotsFrom (60, "p q r");
            auto out = pasteSlots (target, source, notesOf ({ 40, 41 }), 21);
            expectEquals (picture (out, 60, 3), juce::String ("p x y"));
            expectEquals (out[61].outputBus, 3);
            expectEquals (out[62].speedIndex, 4);
        }

        beginTest ("selection: click, shift-click, cmd-click");
        {
            NoteSelection sel;
            sel.selectOnly (50);
            sel.extendTo (53);
            expect (sel.notes == notesOf ({ 50, 51, 52, 53 }));
            sel.extendTo (48);   // range from the anchor (50), replacing
            expect (sel.notes == notesOf ({ 48, 49, 50 }));
            sel.toggle (60);
            expect (sel.notes == notesOf ({ 48, 49, 50, 60 }));
            sel.toggle (49);
            expect (sel.notes == notesOf ({ 48, 50, 60 }));
            sel.extendTo (62);   // anchor is now 49 (last cmd-click)
            expect (sel.notes == notesOf ({ 49, 50, 51, 52, 53, 54, 55, 56, 57, 58, 59, 60, 61, 62 }));
            sel.clear();
            expect (sel.notes.none());
            sel.extendTo (5);    // no anchor: acts like a click
            expect (sel.notes == notesOf ({ 5 }));
        }

        //======================================================================
        // Undo in the processor
        beginTest ("undo and redo a loop assignment");
        {
            Loopo2Processor p;
            expect (! p.canUndo());
            p.setLoop (48, namedLoop ("a"));
            expect (p.canUndo());
            expect (p.getUndoDescription().contains ("C2"));
            expect (p.undo());
            expect (p.getSlot (48).sample == nullptr);
            expect (p.redo());
            expectEquals (p.getSlot (48).sample->name, juce::String ("a"));
        }

        beginTest ("an edit that changes nothing is not an undo step");
        {
            Loopo2Processor p;
            p.setLoopOutput (48, 0);     // already 0, no loop anyway
            p.clearLoop (48);
            expect (! p.canUndo());
        }

        beginTest ("redo of a file load works after the file is deleted");
        {
            auto file = juce::File::createTempFile (".flac");
            expect (writeLoopAsFlac (*namedLoop ("f"), file));
            Loopo2Processor p;
            p.loadFileAsync (50, file);
            p.waitForLoads();
            expect (p.getSlot (50).sample != nullptr);
            expect (file.deleteFile());

            expect (p.undo());
            expect (p.getSlot (50).sample == nullptr);
            expect (p.redo());   // the decoded audio is in the undo step, no file needed
            expect (p.getSlot (50).sample != nullptr && p.getSlot (50).sample->audio.getNumSamples() == 1000);
        }

        beginTest ("loading several files or a folder is one undo step");
        {
            auto dir = juce::File::createTempFile ("loopo2-undo");
            dir.createDirectory();
            for (auto name : { "a", "b", "c" })
                writeLoopAsFlac (*namedLoop (name), dir.getChildFile (juce::String (name) + ".flac"));

            Loopo2Processor p;
            p.loadFolderAsync (60, dir);
            p.waitForLoads();
            expectEquals (picture (p.getSlots(), 60, 3), juce::String ("a b c"));
            expect (p.getUndoDescription().contains (dir.getFileName()));
            p.undo();
            expectEquals (picture (p.getSlots(), 60, 3), juce::String ("- - -"));
            expect (! p.canUndo());
            dir.deleteRecursively();
        }

        beginTest ("moves, multi-note settings and clears undo in one step each");
        {
            Loopo2Processor p;
            p.editSlots ("setup", [] (SlotArray& s) { s = slotsFrom (20, "a b c d"); });

            p.moveNotes (notesOf ({ 20, 21 }), 2, MoveMode::permute);
            expectEquals (picture (p.getSlots(), 20, 4), juce::String ("c d a b"));
            expect (p.getUndoDescription().startsWith ("Shift"));

            p.setOutputForNotes (notesOf ({ 20, 21, 30 }), 5);   // 30 has no loop: untouched
            expectEquals (p.getSlot (20).outputBus, 5);
            expectEquals (p.getSlot (21).outputBus, 5);
            expectEquals (p.getSlot (30).outputBus, 0);

            p.clearNotes (notesOf ({ 22, 23 }));
            expectEquals (picture (p.getSlots(), 20, 4), juce::String ("c d - -"));

            p.undo();
            p.undo();
            expectEquals (p.getSlot (20).outputBus, 0);
            p.undo();
            expectEquals (picture (p.getSlots(), 20, 4), juce::String ("a b c d"));
        }

        beginTest ("undo history frees replaced audio once past its memory budget");
        {
            // Each step replaces a ~4 MB loop (2 ch x 500k samples x 4 bytes,
            // plus a little FLAC), so each counts ~5 units; with a 512-unit
            // budget only ~100 such steps fit, and the oldest audio is freed.
            Loopo2Processor p;
            std::weak_ptr<const LoopSample> first;
            for (int i = 0; i < 160; ++i)
            {
                juce::AudioBuffer<float> b (2, 500000);
                b.clear();
                auto loop = makeLoopFromAudio (b, 44100.0, "big" + juce::String (i)).sample;
                if (i == 0)
                    first = loop;
                p.setLoop (48, loop);
            }
            const int steps = p.getNumUndoStepsForTesting();
            expect (steps >= Loopo2Processor::kMinUndoSteps && steps < 150, "steps kept: " + juce::String (steps));
            expect (first.expired(), "the first loop's audio was freed");

            // Small edits are cheap: lots of them fit.
            Loopo2Processor q;
            q.setLoop (48, namedLoop ("a"));
            for (int i = 0; i < 300; ++i)
                q.setLoopSpeed (48, i % kNumSpeeds);
            expect (q.getNumUndoStepsForTesting() > 250);
        }

        beginTest ("edits tell the host the state changed; restoring state doesn't");
        {
            struct Listener : juce::AudioProcessorListener
            {
                int stateChanges = 0, editCountChanges = 0, editCountIndex = -1;
                void audioProcessorParameterChanged (juce::AudioProcessor*, int index, float) override
                {
                    if (index == editCountIndex) ++editCountChanges;
                }
                void audioProcessorChanged (juce::AudioProcessor*, const ChangeDetails& d) override
                {
                    if (d.nonParameterStateChanged) ++stateChanges;
                }
            } listener;

            Loopo2Processor source;
            source.setLoop (60, namedLoop ("s"));
            source.setPresetName ("several");
            source.setPresetName ("edits");      // the saved edit count isn't 0
            juce::MemoryBlock state;
            source.getStateInformation (state);

            Loopo2Processor p;
            auto* editCount = p.getParameters().getParameter (Loopo2Processor::kEditCountParamId);
            listener.editCountIndex = editCount->getParameterIndex();
            expect (! editCount->isAutomatable(), "the edit counter isn't automatable");
            p.addListener (&listener);
            p.setStateInformation (state.getData(), (int) state.getSize());
            expectEquals (listener.stateChanges, 0, "a host restore isn't a change");
            expectEquals (listener.editCountChanges, 0, "restoring doesn't touch the edit counter");
            const int changesAfterRestore = listener.editCountChanges;
            p.setLoop (61, namedLoop ("t"));
            expectEquals (listener.stateChanges, 1);
            expectEquals (listener.editCountChanges, changesAfterRestore + 1, "an edit changes the hidden parameter");
            p.moveNotes (notesOf ({ 61 }), 2, MoveMode::move);
            p.undo();
            expectEquals (listener.stateChanges, 3, "edit, undo");
            expectEquals (listener.editCountChanges, changesAfterRestore + 3);
            p.setPresetName ("renamed");
            expectEquals (listener.stateChanges, 4);
            p.removeListener (&listener);

            // It wraps instead of running out of range.
            for (int i = 0; i < Loopo2Processor::kEditCountWrap + 5; ++i)
                p.setPresetName ("n" + juce::String (i));
            expect (editCount->getValue() >= 0.0f && editCount->getValue() <= 1.0f);
        }

        beginTest ("global speed and interpolation changes from the GUI are undo steps; automation isn't");
        {
            Loopo2Processor p;
            auto* speed = p.getParameters().getParameter (Loopo2Processor::kGlobalSpeedParamId);
            auto* interp = p.getParameters().getParameter (Loopo2Processor::kLinearInterpolationParamId);
            const float oneX = speed->getValue();
            const float twoX = speed->convertTo0to1 (3.0f);

            // What the editor's attachments do: a complete gesture.
            speed->beginChangeGesture();
            speed->setValueNotifyingHost (twoX);
            speed->endChangeGesture();
            interp->beginChangeGesture();
            interp->setValueNotifyingHost (1.0f);
            interp->endChangeGesture();
            expect (p.canUndo());
            expect (p.getUndoDescription().containsIgnoreCase ("interpolation"));

            p.undo();
            expectEquals (interp->getValue(), 0.0f);
            p.undo();
            expectEquals (speed->getValue(), oneX);
            p.redo();
            expectEquals (speed->getValue(), twoX);

            // Host automation: no gesture, no undo step.
            const auto stepsBefore = p.getNumUndoStepsForTesting();
            speed->setValueNotifyingHost (oneX);
            expectEquals (p.getNumUndoStepsForTesting(), stepsBefore);
        }

        beginTest ("loading a preset is undoable; the host restoring state clears history");
        {
            Loopo2Processor source;
            source.setLoop (70, namedLoop ("preset-loop"));
            auto file = juce::File::createTempFile (Loopo2Processor::kPresetExtension);
            expect (source.savePreset (file));

            Loopo2Processor p;
            p.setLoop (40, namedLoop ("mine"));
            expect (p.loadPreset (file));
            expect (p.getSlot (70).sample != nullptr && p.getSlot (40).sample == nullptr);
            p.undo();
            expect (p.getSlot (70).sample == nullptr && p.getSlot (40).sample != nullptr);

            juce::MemoryBlock state;
            source.getStateInformation (state);
            p.setStateInformation (state.getData(), (int) state.getSize());
            expect (! p.canUndo() && ! p.canRedo());
            file.deleteFile();
        }

        //======================================================================
        // The editor, as the mouse and keyboard would drive it
        beginTest ("editor: clicks select like macOS");
        {
            Loopo2Processor p;
            std::unique_ptr<Loopo2Editor> ed (dynamic_cast<Loopo2Editor*> (p.createEditor()));
            const juce::ModifierKeys none, shift (juce::ModifierKeys::shiftModifier),
                                     cmd (juce::ModifierKeys::commandModifier);
            ed->clickRowForTesting (50, none);
            ed->clickRowForTesting (53, shift);
            expect (ed->getSelection().notes == notesOf ({ 50, 51, 52, 53 }));
            ed->clickRowForTesting (51, cmd);
            expect (ed->getSelection().notes == notesOf ({ 50, 52, 53 }));
            ed->clickRowForTesting (52, none);
            expect (ed->getSelection().notes == notesOf ({ 52 }));
            ed->keyPressed (juce::KeyPress ('a', cmd, 0));
            expectEquals ((int) ed->getSelection().notes.count(), kNumNotes);
            ed->keyPressed (juce::KeyPress (juce::KeyPress::escapeKey));
            expect (ed->getSelection().notes.none());
        }

        beginTest ("editor: drags move, copy and permute; the selection follows");
        {
            Loopo2Processor p;
            p.editSlots ("setup", [] (SlotArray& s) { s = slotsFrom (30, "a b c d e"); });
            std::unique_ptr<Loopo2Editor> ed (dynamic_cast<Loopo2Editor*> (p.createEditor()));
            const juce::ModifierKeys none, shift (juce::ModifierKeys::shiftModifier);

            // cmd-drag one row onto another: swap
            ed->clickRowForTesting (30, none);
            ed->beginDragForTesting (30);
            ed->dropForTesting (*ed, 34, MoveMode::permute);
            expectEquals (picture (p.getSlots(), 30, 5), juce::String ("e b c d a"));
            expect (ed->getSelection().notes == notesOf ({ 34 }));

            // select two, cmd-drag them up past the others
            ed->clickRowForTesting (31, none);
            ed->clickRowForTesting (32, shift);
            ed->beginDragForTesting (31);
            ed->dropForTesting (*ed, 33, MoveMode::permute);
            expectEquals (picture (p.getSlots(), 30, 5), juce::String ("e d a b c"));
            expect (ed->getSelection().notes == notesOf ({ 33, 34 }));

            // dragging an unselected row drags just that row (and selects it)
            ed->beginDragForTesting (30);
            ed->dropForTesting (*ed, 31, MoveMode::move);
            expectEquals (picture (p.getSlots(), 30, 5), juce::String ("- e a b c"));
            expect (ed->getSelection().notes == notesOf ({ 31 }));

            // option-drag copies
            ed->beginDragForTesting (31);
            ed->dropForTesting (*ed, 30, MoveMode::copy);
            expectEquals (picture (p.getSlots(), 30, 5), juce::String ("e e a b c"));

            // cmd-Z steps back through all of it
            const juce::ModifierKeys cmd (juce::ModifierKeys::commandModifier);
            for (int i = 0; i < 4; ++i)
                ed->keyPressed (juce::KeyPress ('z', cmd, 0));
            expectEquals (picture (p.getSlots(), 30, 5), juce::String ("a b c d e"));
            ed->keyPressed (juce::KeyPress ('z', cmd.withFlags (juce::ModifierKeys::shiftModifier), 0));
            expectEquals (picture (p.getSlots(), 30, 5), juce::String ("e b c d a"));
        }

        beginTest ("editor: undo reselects what was dragged; redo reselects where it landed");
        {
            Loopo2Processor p;
            p.editSlots ("setup", [] (SlotArray& s) { s = slotsFrom (30, "a b c d e"); });
            std::unique_ptr<Loopo2Editor> ed (dynamic_cast<Loopo2Editor*> (p.createEditor()));
            const juce::ModifierKeys none, shift (juce::ModifierKeys::shiftModifier);

            ed->clickRowForTesting (30, none);              // single: a onto d
            ed->beginDragForTesting (30);
            ed->dropForTesting (*ed, 33, MoveMode::move);
            expect (ed->getSelection().notes == notesOf ({ 33 }));
            p.undo();
            ed->refreshForTesting();
            expect (ed->getSelection().notes == notesOf ({ 30 }), "undo selects the source");
            p.redo();
            ed->refreshForTesting();
            expect (ed->getSelection().notes == notesOf ({ 33 }), "redo selects the target");
            p.undo();
            ed->refreshForTesting();

            ed->clickRowForTesting (31, none);              // several, cmd-drag
            ed->clickRowForTesting (32, shift);
            ed->beginDragForTesting (31);
            ed->dropForTesting (*ed, 33, MoveMode::permute);
            expect (ed->getSelection().notes == notesOf ({ 33, 34 }));
            ed->keyPressed (juce::KeyPress ('z', juce::ModifierKeys (juce::ModifierKeys::commandModifier), 0));
            ed->refreshForTesting();
            expect (ed->getSelection().notes == notesOf ({ 31, 32 }));

            // Edits that carry no selection (e.g. a file load) leave it alone.
            p.setLoop (40, namedLoop ("z"));
            p.undo();
            ed->refreshForTesting();
            expect (ed->getSelection().notes == notesOf ({ 31, 32 }));
        }

        beginTest ("loops carry a waveform overview");
        {
            juce::AudioBuffer<float> b (2, 1000);
            b.clear();
            b.setSample (0, 10, 0.5f);      // a spike near the start
            b.setSample (1, 990, -0.8f);    // and near the end, other channel
            auto loop = makeLoopFromAudio (b, 44100.0, "spikes").sample;
            expectEquals ((int) loop->overview.size(), LoopSample::kOverviewPoints);
            // 1000 samples in 256 slices: sample 10 is in slice 2, sample 990 in slice 253.
            expectWithinAbsoluteError (loop->overview[2], 0.5f, 1e-3f);
            expectWithinAbsoluteError (loop->overview[253], 0.8f, 1e-3f);
            expectEquals (loop->overview[128], 0.0f);
        }

        beginTest ("editor: Delete clears the selected loops (one undo step)");
        {
            Loopo2Processor p;
            p.editSlots ("setup", [] (SlotArray& s) { s = slotsFrom (30, "a b c"); });
            std::unique_ptr<Loopo2Editor> ed (dynamic_cast<Loopo2Editor*> (p.createEditor()));
            ed->clickRowForTesting (30, {});
            ed->clickRowForTesting (31, juce::ModifierKeys (juce::ModifierKeys::shiftModifier));
            expect (ed->keyPressed (juce::KeyPress (juce::KeyPress::deleteKey)));
            expectEquals (picture (p.getSlots(), 30, 3), juce::String ("- - c"));
            p.undo();
            expectEquals (picture (p.getSlots(), 30, 3), juce::String ("a b c"));
        }

        beginTest ("editor: drag between two instances copies, with settings");
        {
            Loopo2Processor a, b;
            a.editSlots ("setup", [] (SlotArray& s) { s = slotsFrom (40, "x y"); s[41].outputBus = 2; });
            b.editSlots ("setup", [] (SlotArray& s) { s = slotsFrom (60, "p q r"); });
            std::unique_ptr<Loopo2Editor> edA (dynamic_cast<Loopo2Editor*> (a.createEditor()));
            std::unique_ptr<Loopo2Editor> edB (dynamic_cast<Loopo2Editor*> (b.createEditor()));

            edA->clickRowForTesting (40, {});
            edA->clickRowForTesting (41, juce::ModifierKeys (juce::ModifierKeys::shiftModifier));
            edA->beginDragForTesting (40);
            edB->dropForTesting (*edA, 61, MoveMode::permute);   // mode is ignored across instances
            expectEquals (picture (b.getSlots(), 60, 3), juce::String ("p x y"));
            expectEquals (b.getSlot (62).outputBus, 2);
            expectEquals (picture (a.getSlots(), 40, 2), juce::String ("x y"), "source untouched");
            b.undo();
            expectEquals (picture (b.getSlots(), 60, 3), juce::String ("p q r"));
        }

        beginTest ("editor: closing the window while a key is held releases the note");
        {
            // Logic can close the plug-in window mid-click; mouseUp then never comes.
            Loopo2Processor p;
            p.prepareToPlay (44100.0, 256);
            p.setLoop (60, namedLoop ("held"));
            std::unique_ptr<Loopo2Editor> ed (dynamic_cast<Loopo2Editor*> (p.createEditor()));
            auto& row = ed->rowForTesting (60);
            const juce::MouseEvent press (juce::Desktop::getInstance().getMainMouseSource(), { 5.0f, 5.0f },
                                          juce::ModifierKeys::leftButtonModifier, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f,
                                          &row, &row, juce::Time::getCurrentTime(), { 5.0f, 5.0f },
                                          juce::Time::getCurrentTime(), 1, false);
            row.mouseDown (press);
            juce::AudioBuffer<float> buffer (p.getTotalNumOutputChannels(), 256);
            juce::MidiBuffer midi;
            p.processBlock (buffer, midi);
            expect (p.getEngine().isNoteSounding (60), "the key plays the note");

            ed.reset();                                  // window closed, button still down
            for (int i = 0; i < 40; ++i)                 // well past the release fade
            {
                midi.clear();
                p.processBlock (buffer, midi);
            }
            expect (! p.getEngine().isNoteSounding (60), "the note was released");
        }

        beginTest ("GUI keys: on, off, quick click, re-press, reset");
        {
            GuiKeys keys;
            const auto next = [&keys]
            {
                juce::MidiBuffer midi;
                keys.addEventsTo (midi);
                juce::String s;
                for (const auto metadata : midi)
                {
                    const auto m = metadata.getMessage();
                    s << (m.isNoteOn() ? "+" : "-") << m.getNoteNumber() << " ";
                }
                return s.trim();
            };
            expectEquals (next(), juce::String());
            keys.noteOn (60); keys.noteOn (127);
            expectEquals (next(), juce::String ("+60 +127"));
            expectEquals (next(), juce::String());
            keys.noteOff (60); keys.noteOff (127);
            expectEquals (next(), juce::String ("-60 -127"));

            keys.noteOn (0); keys.noteOff (0);              // shorter than a block
            expectEquals (next(), juce::String ("+0"));
            expectEquals (next(), juce::String ("-0"));
            expectEquals (next(), juce::String());

            keys.noteOn (64);
            next();
            keys.noteOff (64); keys.noteOn (64);            // re-pressed within a block
            expectEquals (next(), juce::String ("-64 +64"));
            keys.reset();                                   // engine re-prepared, key still down
            expectEquals (next(), juce::String());
            keys.noteOff (64);
            expectEquals (next(), juce::String());
        }

        beginTest ("an edit during a state load never loses its undo step");
        {
            Loopo2Processor source;
            source.setLoop (40, namedLoop ("restored"));
            juce::MemoryBlock state;
            source.getStateInformation (state);

            Loopo2Processor p;
            int lost = 0;
            for (int round = 0; round < 2000; ++round)
            {
                p.setLoop (50, nullptr);
                std::atomic<bool> go { false };
                std::thread edit ([&]
                {
                    while (! go) {}
                    for (int spin = 0; spin < round % 200; ++spin)
                        juce::Thread::yield();
                    p.setLoop (50, source.getSlot (40).sample);
                });
                go = true;
                p.setStateInformation (state.getData(), (int) state.getSize());
                edit.join();
                if (p.getSlot (50).sample != nullptr && ! p.canUndo())
                    ++lost;
            }
            expectEquals (lost, 0);
        }

        beginTest ("editor: dragging out exports loops whose file is gone");
        {
            Loopo2Processor p;
            p.setLoop (45, namedLoop ("gone-loop"));   // no original file
            std::unique_ptr<Loopo2Editor> ed (dynamic_cast<Loopo2Editor*> (p.createEditor()));
            ed->beginDragForTesting (45);
            const auto files = ed->getDragFilesForTesting();
            expectEquals (files.size(), 1);
            expect (juce::File (files[0]).existsAsFile());
            expect (files[0].endsWith ("gone-loop.flac"));
        }
    }
};

static EditTests editTests;

} // namespace
