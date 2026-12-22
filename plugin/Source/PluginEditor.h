#pragma once

#include "NoteEditor.h"
#include "Theme.h"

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
    /** Keys that no control uses go to the notes, wherever the focus is. */
    bool keyPressed (const juce::KeyPress& key) override { return noteEditor.keyPressed (key); }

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

    juce::String takeSummary() const;

    Theme::LookAndFeel theme; // before every component that uses it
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
    void addRecordingItems (juce::PopupMenu&);
    void recordingMenuChosen (int item);
    void locateRecording();
    void removeUnusedRecordings();
    std::unique_ptr<juce::Component> midiDragHandle;
    juce::TextButton correctMenuButton { "Correct Pitch" }, settingsButton { "Settings" };
    void showCorrectMenu();
    void showSettingsMenu();
    /** Corrects the given notes at `strength` 0..1, as one undo step. */
    void correctNotes (const std::vector<uint32_t>& ids, double strength);
    juce::ToggleButton waveformSwitch;
    juce::TextButton zoomOutButton { "Zoom out" }, zoomInButton { "Zoom in" }, fitButton { "Fit" };
    Theme::LevelMeter meter;
    std::vector<int> dividers; // y of the sidebar's lines
    juce::Rectangle<int> infoIcon;
    bool warningShown = false;
    juce::ComboBox keyBox, scaleBox;
    juce::Slider correctStrength, driftSlider, modulationSlider;
    juce::Label keyLabel { {}, "Key" }, scaleLabel { {}, "Scale" }, strengthLabel { {}, "Strength" }, driftLabel { {}, "Drift Corr." }, modulationLabel { {}, "Modulation" },
                instrumentLabel { {}, "Pitch Mode" }, bendLabel { {}, "Bend" }, midiModeLabel { {}, "MIDI" }, viewLabel { {}, "View" }, waveformLabel { {}, "Waveform" },
                zoomLabel { {}, "Zoom" }, statusLabel;

    bool sliderDragging = false;
    juce::String selectionText; // shown instead of the status while one note is selected
    juce::TooltipWindow tooltips { this };
    std::unique_ptr<juce::FileChooser> chooser;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (CantorAudioProcessorEditor)
};
