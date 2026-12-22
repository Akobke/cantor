#pragma once

#include "NoteEditor.h"

class CantorAudioProcessorEditor : public juce::AudioProcessorEditor,
                                   public juce::FileDragAndDropTarget,
                                   private juce::ChangeListener,
                                   private juce::Timer
{
public:
    /** A result to show for a few seconds over the processor status (export saved / failed). */
    void showMessage (const juce::String& text);
    explicit CantorAudioProcessorEditor (CantorAudioProcessor&);
    ~CantorAudioProcessorEditor() override;

    void paint (juce::Graphics&) override;
    void resized() override;

    bool isInterestedInFileDrag (const juce::StringArray& files) override;
    void filesDropped (const juce::StringArray& files, int, int) override;

private:
    void changeListenerCallback (juce::ChangeBroadcaster*) override;
    void timerCallback() override;
    void updateButtons();
    void syncExpressionSliders();
    void syncScaleBoxes();
    void describeSelection();
    void scaleChosen();
    /** Applies `edit` to every targeted note as one live gesture (used by sliders). */
    void editTargets (const std::function<void (cantor::Note&)>& edit);

    CantorAudioProcessor& audioProcessor;
    NoteEditor noteEditor;

    juce::TextButton transferButton { "Transfer" }, loadButton { "Load..." }, playButton { "Play" };
    juce::TextButton undoButton { "Undo" }, redoButton { "Redo" }, mergeButton { "Merge" }, muteButton { "Mute" };
    juce::TextButton correctButton { "Correct Pitch" };
    /** Writes the take's MIDI to `file`; false (with a status message) when there is nothing to write. */
    bool writeMidi (const juce::File& file);
    juce::ComboBox midiModeBox, bendRangeBox, instrumentBox, sourceBox;
    juce::TextButton exportMidiButton { "Export..." }, hearMidiButton { "Hear MIDI" };
    void exportMidiToChosenFile();
    juce::String message;
    juce::uint32 messageAt = 0;
    void exportAudioToChosenFile();
    juce::PopupMenu recordingMenu();
    void recordingMenuChosen (int item);
    void locateRecording();
    void removeUnusedRecordings();
    std::unique_ptr<juce::Component> midiDragHandle;
    juce::ComboBox keyBox, scaleBox;
    juce::Slider correctStrength, driftSlider, modulationSlider;
    juce::Label keyLabel { {}, "Key" }, strengthLabel { {}, "Strength" }, driftLabel { {}, "Drift corr." }, modulationLabel { {}, "Modulation" }, statusLabel;

    bool sliderDragging = false;
    juce::String selectionText; // shown instead of the status while one note is selected
    juce::TooltipWindow tooltips { this };
    std::unique_ptr<juce::FileChooser> chooser;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (CantorAudioProcessorEditor)
};
