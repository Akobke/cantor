#include "PluginEditor.h"

namespace
{
    constexpr int toolbarHeight = 40;
    constexpr int playheadRefreshHz = 30;

    void setupSlider (juce::Slider& s, double min, double max, double value, const juce::String& suffix)
    {
        s.setSliderStyle (juce::Slider::LinearHorizontal);
        s.setTextBoxStyle (juce::Slider::TextBoxRight, false, 48, 20);
        s.setRange (min, max, 1.0);
        s.setValue (value, juce::dontSendNotification);
        s.setTextValueSuffix (suffix);
    }
}

CantorAudioProcessorEditor::CantorAudioProcessorEditor (CantorAudioProcessor& p)
    : AudioProcessorEditor (&p), audioProcessor (p), noteEditor (p)
{
    for (auto* c : std::initializer_list<juce::Component*> { &transferButton, &loadButton, &playButton, &undoButton, &redoButton,
                                                              &mergeButton, &muteButton, &correctButton, &correctStrength,
                                                              &driftLabel, &driftSlider, &modulationLabel, &modulationSlider,
                                                              &statusLabel, &noteEditor })
        addAndMakeVisible (c);

    transferButton.setClickingTogglesState (false);
    transferButton.setColour (juce::TextButton::buttonOnColourId, juce::Colour (0xffb03030));
    transferButton.onClick = [this] { audioProcessor.setTransferArmed (! audioProcessor.isTransferArmed()); };

    loadButton.onClick = [this]
    {
        chooser = std::make_unique<juce::FileChooser> ("Load vocal", juce::File(), "*.wav;*.aif;*.aiff;*.flac;*.mp3");
        chooser->launchAsync (juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
                              [this] (const juce::FileChooser& fc)
                              {
                                  if (fc.getResult().existsAsFile())
                                      audioProcessor.loadAudioFile (fc.getResult());
                              });
    };

    playButton.onClick = [this] { audioProcessor.setPreviewPlaying (! audioProcessor.isPreviewPlaying()); };
    undoButton.onClick = [this] { audioProcessor.undo(); };
    redoButton.onClick = [this] { audioProcessor.redo(); };

    mergeButton.onClick = [this]
    {
        const auto* take = audioProcessor.getTake();
        const auto& sel = noteEditor.getSelection();
        if (take == nullptr || sel.size() < 2)
            return;
        const std::vector<uint32_t> ids (sel.begin(), sel.end());
        audioProcessor.applyEdit ([&] (cantor::NoteList& notes) { return cantor::NoteOps::merge (notes, take->analysis.track, ids); });
    };

    muteButton.onClick = [this]
    {
        noteEditor.keyPressed (juce::KeyPress (juce::KeyPress::deleteKey));
    };

    setupSlider (correctStrength, 0.0, 100.0, 100.0, "%");
    correctButton.onClick = [this]
    {
        const auto ids = noteEditor.targetIds();
        const double strength = correctStrength.getValue() / 100.0;
        audioProcessor.applyEdit ([&] (cantor::NoteList& notes)
        {
            for (auto& n : notes)
                if (std::find (ids.begin(), ids.end(), n.id) != ids.end())
                    n.pitchShift = cantor::NoteOps::centreCorrectionShift (n, strength);
            return true;
        });
    };

    setupSlider (driftSlider, 0.0, 100.0, 0.0, "%");
    setupSlider (modulationSlider, 0.0, 200.0, 100.0, "%");
    driftSlider.onDragStart = modulationSlider.onDragStart = [this] { audioProcessor.beginGesture(); };
    driftSlider.onValueChange = [this] { editTargets ([v = driftSlider.getValue() / 100.0] (cantor::Note& n) { n.driftCorrection = v; }); };
    modulationSlider.onValueChange = [this] { editTargets ([v = modulationSlider.getValue() / 100.0] (cantor::Note& n) { n.modulationScale = v; }); };

    noteEditor.onSelectionChanged = [this] { syncExpressionSliders(); updateButtons(); };

    statusLabel.setJustificationType (juce::Justification::centredRight);
    statusLabel.setColour (juce::Label::textColourId, juce::Colour (0xffb8bcc6));

    audioProcessor.addChangeListener (this);
    setResizable (true, true);
    setResizeLimits (700, 400, 3000, 2000);
    setSize (1150, 650);
    startTimerHz (playheadRefreshHz);
    updateButtons();
}

CantorAudioProcessorEditor::~CantorAudioProcessorEditor()
{
    audioProcessor.removeChangeListener (this);
}

void CantorAudioProcessorEditor::editTargets (const std::function<void (cantor::Note&)>& edit)
{
    // Slider changes by keyboard/text arrive without a drag gesture: make them undoable too.
    const bool inGesture = driftSlider.isMouseButtonDown() || modulationSlider.isMouseButtonDown();
    if (! inGesture)
        audioProcessor.beginGesture();

    const auto ids = noteEditor.targetIds();
    auto notes = audioProcessor.getNotes();
    for (auto& n : notes)
        if (std::find (ids.begin(), ids.end(), n.id) != ids.end())
            edit (n);
    audioProcessor.updateDuringGesture (notes);
}

void CantorAudioProcessorEditor::syncExpressionSliders()
{
    const auto ids = noteEditor.targetIds();
    for (const auto& n : audioProcessor.getNotes())
    {
        if (std::find (ids.begin(), ids.end(), n.id) == ids.end())
            continue;
        driftSlider.setValue (n.driftCorrection * 100.0, juce::dontSendNotification);
        modulationSlider.setValue (n.modulationScale * 100.0, juce::dontSendNotification);
        return;
    }
}

void CantorAudioProcessorEditor::updateButtons()
{
    const bool hasTake = audioProcessor.getTake() != nullptr;
    transferButton.setToggleState (audioProcessor.isTransferArmed(), juce::dontSendNotification);
    transferButton.setButtonText (audioProcessor.isCapturing() ? "Recording" : "Transfer");
    playButton.setButtonText (audioProcessor.isPreviewPlaying() ? "Stop" : "Play");
    playButton.setEnabled (hasTake);
    undoButton.setEnabled (audioProcessor.canUndo());
    redoButton.setEnabled (audioProcessor.canRedo());
    mergeButton.setEnabled (noteEditor.getSelection().size() >= 2);
    muteButton.setEnabled (! noteEditor.getSelection().empty());
    for (auto* c : std::initializer_list<juce::Component*> { &correctButton, &correctStrength, &driftSlider, &modulationSlider })
        c->setEnabled (hasTake);
    statusLabel.setText (audioProcessor.getStatus(), juce::dontSendNotification);
}

void CantorAudioProcessorEditor::changeListenerCallback (juce::ChangeBroadcaster*)
{
    noteEditor.refresh();
    syncExpressionSliders();
    updateButtons();
}

void CantorAudioProcessorEditor::timerCallback()
{
    // Playhead and transport state change on the audio thread.
    noteEditor.repaint();
    updateButtons();
}

void CantorAudioProcessorEditor::paint (juce::Graphics& g)
{
    g.fillAll (juce::Colour (0xff25282f));
}

void CantorAudioProcessorEditor::resized()
{
    auto area = getLocalBounds();
    auto bar = area.removeFromTop (toolbarHeight).reduced (6, 7);

    auto place = [&bar] (juce::Component& c, int width, int gap = 4)
    {
        c.setBounds (bar.removeFromLeft (width));
        bar.removeFromLeft (gap);
    };

    place (transferButton, 80);
    place (loadButton, 64);
    place (playButton, 56, 14);
    place (undoButton, 52);
    place (redoButton, 52, 14);
    place (mergeButton, 58);
    place (muteButton, 52, 14);
    place (correctButton, 96);
    place (correctStrength, 120, 14);
    place (driftLabel, 70, 0);
    place (driftSlider, 120, 10);
    place (modulationLabel, 74, 0);
    place (modulationSlider, 120, 10);
    statusLabel.setBounds (bar);

    noteEditor.setBounds (area);
}

bool CantorAudioProcessorEditor::isInterestedInFileDrag (const juce::StringArray& files)
{
    return files.size() == 1 && juce::File (files[0]).hasFileExtension ("wav;aif;aiff;flac;mp3");
}

void CantorAudioProcessorEditor::filesDropped (const juce::StringArray& files, int, int)
{
    audioProcessor.loadAudioFile (juce::File (files[0]));
}
