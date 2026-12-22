#include "PluginEditor.h"

namespace
{
    constexpr int toolbarHeight = 72;
    constexpr int playheadRefreshHz = 30;

    void setupSlider (juce::Slider& s, double min, double max, double value, const juce::String& suffix)
    {
        s.setSliderStyle (juce::Slider::LinearHorizontal);
        s.setTextBoxStyle (juce::Slider::TextBoxRight, false, 48, 20);
        s.setRange (min, max, 1.0);
        s.setValue (value, juce::dontSendNotification);
        s.setTextValueSuffix (suffix);
    }

    /** Editor preferences shared by all instances (not project state). */
    std::unique_ptr<juce::PropertiesFile> openSettings()
    {
        juce::PropertiesFile::Options o;
        o.applicationName = "Editor";
        o.folderName = "Cantor";
        o.filenameSuffix = ".settings";
        o.osxLibrarySubFolder = "Application Support";
        return std::make_unique<juce::PropertiesFile> (o);
    }
    // "Recording" submenu of the Export menu.
    enum RecordingItem { keepInProject = 10, locateMissing, showFolder, removeUnused };
    constexpr int unusedDays = 90;
    constexpr const char* loadFolderKey = "loadFolder";
    constexpr const char* midiFolderKey = "midiFolder";
    constexpr const char* audioFolderKey = "audioFolder";
    constexpr juce::uint32 messageMs = 6000; // how long an export result stays in the status line

    /** `file` with `extension` added unless it already has it: "Song v1.2" -> "Song v1.2.wav", not "Song v1.wav". */
    juce::File withExtension (const juce::File& file, const char* extension)
    {
        return file.hasFileExtension (extension) ? file : juce::File (file.getFullPathName() + "." + extension);
    }
}

namespace
{
    /** Drag this into the DAW to drop the notes as a MIDI clip. */
    class MidiDragHandle : public juce::Component, public juce::SettableTooltipClient
    {
    public:
        explicit MidiDragHandle (std::function<juce::File()> makeFile) : make (std::move (makeFile))
        {
            setTooltip ("Drag into a MIDI track to drop the notes as a clip (MIDI mode as chosen on the left).");
            setMouseCursor (juce::MouseCursor::DraggingHandCursor);
        }
        void paint (juce::Graphics& g) override
        {
            g.setColour (juce::Colour (0xff3a4050));
            g.fillRoundedRectangle (getLocalBounds().toFloat().reduced (0.5f), 4.0f);
            g.setColour (juce::Colour (0xffb8bcc6));
            g.drawText ("Drag MIDI", getLocalBounds(), juce::Justification::centred);
        }
        void mouseDrag (const juce::MouseEvent& e) override
        {
            if (dragging || e.getDistanceFromDragStart() < 4)
                return;
            const auto file = make();
            if (! file.existsAsFile())
                return;
            dragging = true;
            juce::DragAndDropContainer::performExternalDragDropOfFiles ({ file.getFullPathName() }, false, this, [this] { dragging = false; });
        }
        void mouseUp (const juce::MouseEvent&) override { dragging = false; }

    private:
        std::function<juce::File()> make;
        bool dragging = false;
    };
}

void CantorAudioProcessorEditor::exportMidiToChosenFile()
{
    chooser = std::make_unique<juce::FileChooser> ("Export MIDI", (openSettings()->getValue (midiFolderKey).isNotEmpty() ? juce::File (openSettings()->getValue (midiFolderKey))
                                                               : juce::File::getSpecialLocation (juce::File::userMusicDirectory)).getChildFile ("Cantor vocal.mid"), "*.mid");
    chooser->launchAsync (juce::FileBrowserComponent::saveMode | juce::FileBrowserComponent::warnAboutOverwriting,
                          [this] (const juce::FileChooser& fc)
                          {
                              auto file = fc.getResult();
                              if (file == juce::File())
                                  return;
                              file = withExtension (file, "mid");
                              openSettings()->setValue (midiFolderKey, file.getParentDirectory().getFullPathName());
                              if (writeMidi (file))
                                  showMessage ("MIDI saved: " + file.getFileName());
                          });
}

void CantorAudioProcessorEditor::exportAudioToChosenFile()
{
    chooser = std::make_unique<juce::FileChooser> ("Export audio", (openSettings()->getValue (audioFolderKey).isNotEmpty() ? juce::File (openSettings()->getValue (audioFolderKey))
                                                                : juce::File::getSpecialLocation (juce::File::userMusicDirectory)).getChildFile ("Cantor vocal.wav"), "*.wav");
    chooser->launchAsync (juce::FileBrowserComponent::saveMode | juce::FileBrowserComponent::warnAboutOverwriting,
                          [this] (const juce::FileChooser& fc)
                          {
                              auto file = fc.getResult();
                              if (file == juce::File())
                                  return;
                              file = withExtension (file, "wav");
                              openSettings()->setValue (audioFolderKey, file.getParentDirectory().getFullPathName());
                              // (A named SafePointer, not an init-capture of `this` in a nested lambda: MSVC rejects that.)
                              const juce::Component::SafePointer<CantorAudioProcessorEditor> safe { this };
                              audioProcessor.exportAudio (file, [safe, file] (const juce::String& error)
                              {
                                  if (safe != nullptr)
                                      safe->showMessage (error.isEmpty() ? "Audio saved: " + file.getFileName() : "Audio not saved: " + error);
                              });
                          });
}

juce::PopupMenu CantorAudioProcessorEditor::recordingMenu()
{
    juce::PopupMenu menu;
    menu.addItem (keepInProject, "Keep the recording inside this project (bigger project file)", true, audioProcessor.isAudioKeptInProject());
    menu.addItem (locateMissing, "Locate the missing recording...", audioProcessor.isRecordingMissing());
    menu.addSeparator();
    menu.addItem (showFolder, "Show the recordings folder");
    menu.addItem (removeUnused, "Move old unused recordings to the Trash...");
    return menu;
}

void CantorAudioProcessorEditor::recordingMenuChosen (int item)
{
    if (item == keepInProject)
    {
        const bool keep = ! audioProcessor.isAudioKeptInProject();
        audioProcessor.setKeepAudioInProject (keep);
        showMessage (keep ? "The recording is saved inside the project from the next save on" : "The recording stays in the recordings folder only");
    }
    if (item == locateMissing) locateRecording();
    if (item == removeUnused) removeUnusedRecordings();
    if (item == showFolder)
    {
        TakeEngine::takesFolder().createDirectory();
        TakeEngine::takesFolder().revealToUser();
    }
}

void CantorAudioProcessorEditor::locateRecording()
{
    chooser = std::make_unique<juce::FileChooser> ("Locate the recording this project uses", juce::File(), "*.wav");
    chooser->launchAsync (juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
                          [this] (const juce::FileChooser& fc)
                          {
                              if (fc.getResult().existsAsFile())
                                  audioProcessor.locateRecording (fc.getResult());
                          });
}

void CantorAudioProcessorEditor::removeUnusedRecordings()
{
    auto files = TakeEngine::unusedFiles (unusedDays);
    if (const auto* take = audioProcessor.getTake())
        files.removeIf ([&] (const juce::File& f) { return f.getFileName().startsWith (take->file.getFileNameWithoutExtension()); });
    juce::int64 bytes = 0;
    int recordings = 0;
    for (const auto& f : files)
    {
        bytes += f.getSize();
        recordings += f.hasFileExtension ("wav") ? 1 : 0;
    }
    if (files.isEmpty())
        return showMessage ("No recordings unused for " + juce::String (unusedDays) + " days");

    const juce::Component::SafePointer<CantorAudioProcessorEditor> safe { this };
    juce::AlertWindow::showOkCancelBox (juce::MessageBoxIconType::WarningIcon, "Move old recordings to the Trash?",
        juce::String (recordings) + " recordings (" + juce::File::descriptionOfSizeInBytes (bytes) + ") have not been opened or saved with a project for "
            + juce::String (unusedDays) + " days.\n\nA project that still uses one of them will open without its vocal, unless you put the file back.",
        "Move to Trash", "Cancel", this, juce::ModalCallbackFunction::create ([safe, files] (int result)
        {
            if (result == 0)
                return;
            int failed = 0;
            for (const auto& f : files)
                failed += f.moveToTrash() ? 0 : 1;
            if (safe != nullptr)
                safe->showMessage (failed == 0 ? juce::String ("Old recordings moved to the Trash") : juce::String (failed) + " files could not be moved to the Trash");
        }));
}

void CantorAudioProcessorEditor::showMessage (const juce::String& text)
{
    message = text;
    messageAt = juce::Time::getMillisecondCounter();
    statusLabel.setText (text, juce::dontSendNotification);
}

bool CantorAudioProcessorEditor::writeMidi (const juce::File& file)
{
    const auto bytes = audioProcessor.exportMidi (midiModeBox.getSelectedId() == 2);
    const auto& notes = audioProcessor.getNotes();
    if (bytes.empty() || std::none_of (notes.begin(), notes.end(), [] (const cantor::Note& n) { return ! n.muted; }))
    {
        showMessage ("No notes to export");
        return false;
    }
    if (! file.replaceWithData (bytes.data(), bytes.size()))
    {
        showMessage ("Cannot write " + file.getFullPathName());
        return false;
    }
    return true;
}

CantorAudioProcessorEditor::CantorAudioProcessorEditor (CantorAudioProcessor& p)
    : AudioProcessorEditor (&p), audioProcessor (p), noteEditor (p)
{
    for (auto* c : std::initializer_list<juce::Component*> { &transferButton, &loadButton, &playButton, &undoButton, &redoButton,
                                                              &mergeButton, &muteButton, &correctButton, &correctStrength,
                                                              &keyLabel, &keyBox, &scaleBox, &strengthLabel, &driftLabel, &driftSlider, &modulationLabel, &modulationSlider,
                                                              &statusLabel, &noteEditor, &midiModeBox, &exportMidiButton, &hearMidiButton, &bendRangeBox, &instrumentBox, &sourceBox })
        addAndMakeVisible (c);

    // ---- Hum-to-MIDI export ----------------------------------------------------------------
    midiModeBox.addItemList ({ "Faithful", "Musical" }, 1);
    midiModeBox.setSelectedId (1, juce::dontSendNotification);
    midiModeBox.setTooltip ("MIDI export. Faithful: keys nearest the sung pitch, pitch bend keeps every nuance (bend range as set next to Modulation). "
                            "Musical: keys snapped to the Key/Scale, timing quantised to 1/16 at the host tempo, bend keeps only vibrato and slides.");
    hearMidiButton.setClickingTogglesState (true);
    hearMidiButton.setTooltip ("Play the MIDI on a simple built-in synth instead of the vocal (with the host or Play), to check the export by ear.");
    hearMidiButton.onClick = midiModeBox.onChange = [this] { audioProcessor.setMidiPreview (hearMidiButton.getToggleState(), midiModeBox.getSelectedId() == 2); };
    hearMidiButton.setToggleState (audioProcessor.isMidiPreview(), juce::dontSendNotification);
    midiModeBox.setSelectedId (audioProcessor.isMidiPreviewMusical() ? 2 : 1, juce::dontSendNotification);
    sourceBox.addItemList ({ "Voice", "Whistle" }, 1);
    sourceBox.setTooltip ("What you recorded. Voice: singing or humming (60-1100 Hz). Whistle: whistling (350-4200 Hz). "
                          "Changing it detects the take's notes again; edits to this take are replaced.");
    sourceBox.onChange = [this]
    {
        audioProcessor.setSoundSource (sourceBox.getSelectedId() == 2 ? cantor::SoundSource::whistle : cantor::SoundSource::voice);
    };
    instrumentBox.addItemList ({ "As sung", "Hum-to-Bass" }, 1);
    instrumentBox.setTooltip ("What the MIDI plays. As sung: the melody where you sang it, with pitch bend. "
                              "Hum-to-Bass: moved down by octaves into the bass range (E1-G3, centred on E2), "
                              "no pitch bend, short blips dropped, small gaps closed.");
    instrumentBox.onChange = [this]
    {
        audioProcessor.setMidiInstrument (instrumentBox.getSelectedId() == 2 ? cantor::MidiInstrument::bass : cantor::MidiInstrument::asSung);
        bendRangeBox.setEnabled (instrumentBox.getSelectedId() != 2); // no bends for bass
    };
    bendRangeBox.addItemList ({ "Bend 2 st", "Bend 12 st", "Bend 24 st" }, 1);
    bendRangeBox.setSelectedId (audioProcessor.getMidiBendRange() == 24 ? 3 : audioProcessor.getMidiBendRange() == 12 ? 2 : 1, juce::dontSendNotification);
    bendRangeBox.setTooltip ("Pitch-bend range of the exported MIDI. Set your synth to the same range. 2 st suits most synths; "
                             "12 or 24 st keeps wide scoops and slides that 2 st cuts off.");
    bendRangeBox.onChange = [this] { audioProcessor.setMidiBendRange (bendRangeBox.getSelectedId() == 3 ? 24 : bendRangeBox.getSelectedId() == 2 ? 12 : 2); };
    exportMidiButton.setTooltip ("Save the edited vocal as audio (WAV), or the notes as MIDI. MIDI notes sit at their song position, "
                                 "so the file lines up when placed at the start of the song.");
    exportMidiButton.onClick = [this]
    {
        juce::PopupMenu menu;
        menu.addItem (1, "Audio (WAV)...", audioProcessor.getTake() != nullptr && ! audioProcessor.isExportingAudio());
        menu.addItem (2, "MIDI...", audioProcessor.getTake() != nullptr);
        menu.addSubMenu ("Recording", recordingMenu());
        const juce::Component::SafePointer<CantorAudioProcessorEditor> safe { this };
        menu.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (exportMidiButton),
                            [safe] (int choice)
                            {
                                if (safe == nullptr) return;
                                if (choice == 1) safe->exportAudioToChosenFile();
                                if (choice == 2) safe->exportMidiToChosenFile();
                                safe->recordingMenuChosen (choice);
                            });
    };
    midiDragHandle = std::make_unique<MidiDragHandle> ([this]
    {
        const auto file = juce::File::getSpecialLocation (juce::File::tempDirectory).getChildFile ("Cantor MIDI").getChildFile ("Cantor vocal.mid");
        return file.getParentDirectory().createDirectory() && writeMidi (file) ? file : juce::File();
    });
    addAndMakeVisible (*midiDragHandle);

    transferButton.setClickingTogglesState (false);
    transferButton.setColour (juce::TextButton::buttonOnColourId, juce::Colour (0xffb03030));
    transferButton.onClick = [this] { audioProcessor.setTransferArmed (! audioProcessor.isTransferArmed()); };

    loadButton.onClick = [this]
    {
        chooser = std::make_unique<juce::FileChooser> ("Load vocal", juce::File (openSettings()->getValue (loadFolderKey)), "*.wav;*.aif;*.aiff;*.flac;*.mp3");
        chooser->launchAsync (juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
                              [this] (const juce::FileChooser& fc)
                              {
                                  const auto file = fc.getResult();
                                  if (! file.existsAsFile())
                                      return;
                                  openSettings()->setValue (loadFolderKey, file.getParentDirectory().getFullPathName());
                                  audioProcessor.loadAudioFile (file);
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

    keyBox.addItemList ({ "C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B" }, 1);
    scaleBox.addItemList ({ "Chromatic", "Major", "Minor", "Custom" }, 1);
    scaleBox.setTooltip ("Notes that Correct Pitch and dragging snap to. Custom: click piano keys to choose them.");
    keyBox.onChange = scaleBox.onChange = [this] { scaleChosen(); };
    syncScaleBoxes();

    setupSlider (correctStrength, 0.0, 100.0, 100.0, "%");
    correctButton.onClick = [this]
    {
        const auto ids = noteEditor.targetIds();
        const double strength = correctStrength.getValue() / 100.0;
        audioProcessor.applyEdit ([&] (cantor::NoteList& notes)
        {
            for (auto& n : notes)
                if (std::find (ids.begin(), ids.end(), n.id) != ids.end())
                    n.pitchShift = cantor::NoteOps::centreCorrectionShift (n, strength, audioProcessor.getScale());
            return true;
        });
    };

    setupSlider (driftSlider, 0.0, 100.0, 0.0, "%");
    setupSlider (modulationSlider, 0.0, 200.0, 100.0, "%");
    driftSlider.onDragStart = modulationSlider.onDragStart = [this] { sliderDragging = true; audioProcessor.beginGesture(); };
    driftSlider.onDragEnd = modulationSlider.onDragEnd = [this] { sliderDragging = false; };
    driftSlider.onValueChange = [this] { editTargets ([v = driftSlider.getValue() / 100.0] (cantor::Note& n) { n.driftCorrection = v; }); };
    modulationSlider.onValueChange = [this] { editTargets ([v = modulationSlider.getValue() / 100.0] (cantor::Note& n) { n.modulationScale = v; }); };

    noteEditor.onSelectionChanged = [this] { syncExpressionSliders(); describeSelection(); updateButtons(); };

    statusLabel.setJustificationType (juce::Justification::centredRight);
    statusLabel.setColour (juce::Label::textColourId, juce::Colour (0xffb8bcc6));

    audioProcessor.addChangeListener (this);
    setOpaque (true); // paint() covers everything, so the host window behind is never redrawn
    setResizable (true, true);
    setResizeLimits (700, 400, 3000, 2000);
    setSize (1150, 650);
    startTimerHz (playheadRefreshHz);
    updateButtons();

    // Standalone: open the audio file given on the command line.
    if (p.wrapperType == juce::AudioProcessor::wrapperType_Standalone && p.getTake() == nullptr)
    {
        const auto path = juce::JUCEApplicationBase::getCommandLineParameters().trim().unquoted();
        if (juce::File::isAbsolutePath (path) && juce::File (path).existsAsFile())
            p.loadAudioFile (juce::File (path));
    }
}

CantorAudioProcessorEditor::~CantorAudioProcessorEditor()
{
    audioProcessor.removeChangeListener (this);
}

void CantorAudioProcessorEditor::editTargets (const std::function<void (cantor::Note&)>& edit)
{
    // Slider changes by keyboard/text arrive without a drag gesture: make them undoable too.
    if (! sliderDragging)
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

void CantorAudioProcessorEditor::scaleChosen()
{
    auto scale = audioProcessor.getScale();
    const auto type = (cantor::Scale::Type) scaleBox.getSelectedItemIndex();
    if (type == cantor::Scale::Type::custom && scale.type != type)
        scale.customMask = scale.mask(); // start from the scale that was showing
    scale.type = type;
    scale.root = keyBox.getSelectedItemIndex();
    audioProcessor.setScale (scale);
}

void CantorAudioProcessorEditor::syncScaleBoxes()
{
    const auto scale = audioProcessor.getScale();
    keyBox.setSelectedItemIndex (scale.root, juce::dontSendNotification);
    scaleBox.setSelectedItemIndex ((int) scale.type, juce::dontSendNotification);
    keyBox.setEnabled (scale.type == cantor::Scale::Type::major || scale.type == cantor::Scale::Type::minor);
    const int bend = audioProcessor.getMidiBendRange();
    bendRangeBox.setSelectedId (bend == 24 ? 3 : bend == 12 ? 2 : 1, juce::dontSendNotification);
    const bool bass = audioProcessor.getMidiInstrument() == cantor::MidiInstrument::bass;
    instrumentBox.setSelectedId (bass ? 2 : 1, juce::dontSendNotification);
    sourceBox.setSelectedId (audioProcessor.getSoundSource() == cantor::SoundSource::whistle ? 2 : 1, juce::dontSendNotification);
    bendRangeBox.setEnabled (! bass);
}

void CantorAudioProcessorEditor::describeSelection()
{
    selectionText.clear();
    const auto* take = audioProcessor.getTake();
    const auto& selection = noteEditor.getSelection();
    if (take == nullptr || selection.size() != 1)
        return;

    auto pitchName = [] (double midi)
    {
        const int nearest = juce::roundToInt (midi), cents = juce::roundToInt (100.0 * (midi - nearest));
        return juce::MidiMessage::getMidiNoteName (nearest, true, true, 4)
             + (cents == 0 ? juce::String() : (cents > 0 ? " +" : " ") + juce::String (cents) + " ct");
    };
    for (const auto& n : audioProcessor.getNotes())
    {
        if (n.id != *selection.begin())
            continue;
        const auto e = cantor::measureExpression (take->analysis.track, n);
        selectionText = pitchName (n.originalPitch);
        if (n.pitchShift != 0.0)
            selectionText << " > " << pitchName (n.pitch());
        selectionText << "  |  " << (e.vibratoRate > 0.0 ? "vibrato " + juce::String (e.vibratoRate, 1) + " Hz, " + juce::String (juce::roundToInt (e.vibratoDepth)) + " ct"
                                                        : juce::String ("no vibrato"))
                      << "  |  drift " << juce::roundToInt (e.driftCents) << " ct";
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
    const bool busy = audioProcessor.isTransferArmed() || audioProcessor.isCapturing();
    juce::String text = busy || selectionText.isEmpty() ? audioProcessor.getStatus() : selectionText;
    if (audioProcessor.isExportingAudio())
        text = "Exporting audio...";
    else if (message.isNotEmpty() && juce::Time::getMillisecondCounter() - messageAt < messageMs)
        text = message;
    if (const auto warning = audioProcessor.getWarning(); warning.isNotEmpty())
        text = warning; // a recording that may be lost comes before anything else
    statusLabel.setText (text, juce::dontSendNotification);
}

void CantorAudioProcessorEditor::changeListenerCallback (juce::ChangeBroadcaster*)
{
    noteEditor.refresh();
    syncScaleBoxes();
    describeSelection();
    syncExpressionSliders();
    updateButtons();
}

void CantorAudioProcessorEditor::timerCallback()
{
    // Playhead and transport state change on the audio thread.
    noteEditor.updatePlayhead();
    updateButtons();
}

void CantorAudioProcessorEditor::paint (juce::Graphics& g)
{
    g.fillAll (juce::Colour (0xff25282f));
}

void CantorAudioProcessorEditor::resized()
{
    auto area = getLocalBounds();
    auto toolbar = area.removeFromTop (toolbarHeight).reduced (6, 5);
    auto bar = toolbar.removeFromTop (toolbar.getHeight() / 2).reduced (0, 2);

    auto place = [&bar] (juce::Component& c, int width, int gap = 4)
    {
        c.setBounds (bar.removeFromLeft (width));
        bar.removeFromLeft (gap);
    };

    place (transferButton, 80);
    place (loadButton, 64);
    place (sourceBox, 80, 8); // what the take is: belongs with the ways to get one
    place (playButton, 56, 8);
    place (undoButton, 52);
    place (redoButton, 52, 8);
    place (mergeButton, 58);
    place (muteButton, 52, 8);
    place (midiModeBox, 86);
    place (exportMidiButton, 92);
    place (*midiDragHandle, 76);
    place (hearMidiButton, 76, 10);
    statusLabel.setBounds (bar);

    bar = toolbar.reduced (0, 2);
    const int sliderWidth = juce::jlimit (50, 160, (bar.getWidth() - 732) / 3);
    place (keyLabel, 32, 0);
    place (keyBox, 58);
    place (scaleBox, 100, 8);
    place (correctButton, 94, 6);
    place (strengthLabel, 58, 0);
    place (correctStrength, sliderWidth, 8);
    place (driftLabel, 66, 0);
    place (driftSlider, sliderWidth, 8);
    place (modulationLabel, 72, 0);
    place (modulationSlider, sliderWidth, 12);
    place (instrumentBox, 106);
    place (bendRangeBox, 96, 0);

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
