#include "PluginEditor.h"

namespace
{
    constexpr int headerHeight = 62, sidebarWidth = 204, statusHeight = 44;
    constexpr int playheadRefreshHz = 30;

    void setupSlider (juce::Slider& s, double min, double max, double value, const juce::String& suffix)
    {
        s.setSliderStyle (juce::Slider::LinearHorizontal);
        s.setTextBoxStyle (juce::Slider::TextBoxRight, false, 54, 28);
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
    constexpr const char* waveformKey = "waveformView";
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
            setTooltip ("Drag into a MIDI track to drop the notes as a clip (MIDI mode as chosen in the sidebar).");
            setMouseCursor (juce::MouseCursor::DraggingHandCursor);
        }
        void paint (juce::Graphics& g) override
        {
            const auto r = getLocalBounds().toFloat().reduced (1.0f);
            g.setColour (isMouseOver() ? Theme::controlHover : Theme::control);
            g.fillRoundedRectangle (r, 9.0f);
            g.setColour (Theme::outline);
            const float dashes[] = { 3.0f, 3.0f };
            juce::Path outline, dashed;
            outline.addRoundedRectangle (r, 9.0f);
            juce::PathStrokeType (1.0f).createDashedStroke (dashed, outline, dashes, 2); // dashed: something to pick up
            g.fillPath (dashed);
            g.setColour (Theme::text);
            g.setFont (Theme::font (13.0f));
            g.drawText ("Drag MIDI", getLocalBounds(), juce::Justification::centred);
        }
        void mouseEnter (const juce::MouseEvent&) override { repaint(); }
        void mouseExit (const juce::MouseEvent&) override { repaint(); }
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

void CantorAudioProcessorEditor::addRecordingItems (juce::PopupMenu& menu)
{
    menu.addSectionHeader ("Recording");
    menu.addItem (keepInProject, "Keep the recording inside this project (bigger project file)", true, audioProcessor.isAudioKeptInProject());
    menu.addItem (locateMissing, "Locate the missing recording...", audioProcessor.isRecordingMissing());
    menu.addItem (showFolder, "Show the recordings folder");
    menu.addItem (removeUnused, "Move old unused recordings to the Trash...");
}

void CantorAudioProcessorEditor::showSettingsMenu()
{
    juce::PopupMenu menu;
    menu.setLookAndFeel (&theme);
    addRecordingItems (menu);
    const juce::Component::SafePointer<CantorAudioProcessorEditor> safe { this };
    menu.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (settingsButton),
                        [safe] (int choice) { if (safe != nullptr) safe->recordingMenuChosen (choice); });
}

void CantorAudioProcessorEditor::correctNotes (const std::vector<uint32_t>& ids, double strength)
{
    audioProcessor.applyEdit ([&] (cantor::NoteList& notes)
    {
        for (auto& n : notes)
            if (std::find (ids.begin(), ids.end(), n.id) != ids.end())
                n.pitchShift = cantor::NoteOps::centreCorrectionShift (n, strength, audioProcessor.getScale());
        return true;
    });
}

void CantorAudioProcessorEditor::showCorrectMenu()
{
    enum { correctAll = 1, gentle, medium, full, original };
    const bool some = ! noteEditor.getSelection().empty(), any = audioProcessor.getTake() != nullptr;
    const juce::String what = some ? "selected notes" : "all notes";
    juce::PopupMenu menu;
    menu.setLookAndFeel (&theme);
    menu.addSectionHeader ("Correct " + what);
    menu.addItem (gentle, "Gently (50 %)", any);
    menu.addItem (medium, "Mostly (75 %)", any);
    menu.addItem (full, "Fully (100 %)", any);
    menu.addSeparator();
    if (some)
        menu.addItem (correctAll, "Correct all notes at the Strength set", any);
    menu.addItem (original, "Back to the sung pitch (" + what + ")", any);
    // The notes the menu names, whatever happens to the selection while it is open.
    std::vector<uint32_t> everything;
    for (const auto& n : audioProcessor.getNotes()) everything.push_back (n.id);
    const auto ids = noteEditor.targetIds();
    const juce::Component::SafePointer<CantorAudioProcessorEditor> safe { this };
    menu.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (correctMenuButton), [safe, ids, everything] (int choice)
    {
        if (safe == nullptr) return;
        if (choice == correctAll) safe->correctNotes (everything, safe->correctStrength.getValue() / 100.0);
        if (choice == gentle) safe->correctNotes (ids, 0.5);
        if (choice == medium) safe->correctNotes (ids, 0.75);
        if (choice == full) safe->correctNotes (ids, 1.0);
        if (choice == original)
        {
            safe->audioProcessor.applyEdit ([&] (cantor::NoteList& notes)
            {
                for (auto& n : notes)
                    if (std::find (ids.begin(), ids.end(), n.id) != ids.end())
                        n.pitchShift = 0.0;
                return true;
            });
        }
    });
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
    setLookAndFeel (&theme);
    for (auto* c : std::initializer_list<juce::Component*> { &transferButton, &loadButton, &playButton, &undoButton, &redoButton,
                                                              &mergeButton, &muteButton, &correctButton, &correctStrength,
                                                              &keyLabel, &keyBox, &scaleBox, &strengthLabel, &driftLabel, &driftSlider, &modulationLabel, &modulationSlider,
                                                              &scaleLabel, &instrumentLabel, &bendLabel, &midiModeLabel, &viewLabel, &waveformLabel, &waveformSwitch, &zoomLabel,
                                                              &zoomOutButton, &zoomInButton, &fitButton, &meter, &settingsButton, &correctMenuButton,
                                                              &statusLabel, &noteEditor, &midiModeBox, &exportMidiButton, &hearMidiButton, &bendRangeBox, &instrumentBox, &sourceBox })
        addAndMakeVisible (c);

    // ---- Hum-to-MIDI export ----------------------------------------------------------------
    midiModeBox.addItemList ({ "Faithful", "Musical" }, 1);
    midiModeBox.setSelectedId (1, juce::dontSendNotification);
    midiModeBox.setTooltip ("MIDI export. Faithful: keys nearest the sung pitch, pitch bend keeps every nuance (range: Bend). "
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
    instrumentBox.addItemList ({ "As Sung", "Hum-to-Bass" }, 1);
    instrumentBox.setTooltip ("What the MIDI plays. As sung: the melody where you sang it, with pitch bend. "
                              "Hum-to-Bass: moved down by octaves into the bass range (E1-G3, centred on E2), "
                              "no pitch bend, short blips dropped, small gaps closed.");
    instrumentBox.onChange = [this]
    {
        audioProcessor.setMidiInstrument (instrumentBox.getSelectedId() == 2 ? cantor::MidiInstrument::bass : cantor::MidiInstrument::asSung);
        bendRangeBox.setEnabled (instrumentBox.getSelectedId() != 2); // no bends for bass
    };
    bendRangeBox.addItemList ({ "2 st", "12 st", "24 st" }, 1);
    bendRangeBox.setSelectedId (audioProcessor.getMidiBendRange() == 24 ? 3 : audioProcessor.getMidiBendRange() == 12 ? 2 : 1, juce::dontSendNotification);
    bendRangeBox.setTooltip ("Pitch-bend range of the exported MIDI. Set your synth to the same range. 2 st suits most synths; "
                             "12 or 24 st keeps wide scoops and slides that 2 st cuts off.");
    bendRangeBox.onChange = [this] { audioProcessor.setMidiBendRange (bendRangeBox.getSelectedId() == 3 ? 24 : bendRangeBox.getSelectedId() == 2 ? 12 : 2); };
    exportMidiButton.setTooltip ("Export: save the edited vocal as audio (WAV), or the notes as MIDI. MIDI notes sit at their song position, "
                                 "so the file lines up when placed at the start of the song.");
    exportMidiButton.onClick = [this]
    {
        juce::PopupMenu menu;
        menu.setLookAndFeel (&theme);
        menu.addItem (1, "Audio (WAV)...", audioProcessor.getTake() != nullptr && ! audioProcessor.isExportingAudio());
        menu.addItem (2, "MIDI...", audioProcessor.getTake() != nullptr);
        const juce::Component::SafePointer<CantorAudioProcessorEditor> safe { this };
        menu.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (exportMidiButton),
                            [safe] (int choice)
                            {
                                if (safe == nullptr) return;
                                if (choice == 1) safe->exportAudioToChosenFile();
                                if (choice == 2) safe->exportMidiToChosenFile();
                            });
    };
    midiDragHandle = std::make_unique<MidiDragHandle> ([this]
    {
        const auto file = juce::File::getSpecialLocation (juce::File::tempDirectory).getChildFile ("Cantor MIDI").getChildFile ("Cantor vocal.mid");
        return file.getParentDirectory().createDirectory() && writeMidi (file) ? file : juce::File();
    });
    addAndMakeVisible (*midiDragHandle);

    transferButton.setClickingTogglesState (false);
    transferButton.setColour (juce::TextButton::buttonOnColourId, Theme::record);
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

    setupSlider (correctStrength, 0.0, 100.0, 100.0, " %");
    correctButton.onClick = [this] { correctNotes (noteEditor.targetIds(), correctStrength.getValue() / 100.0); };
    correctButton.setTooltip ("Moves the selected notes (or all of them) to the nearest note of the scale, by the Strength below.");
    correctMenuButton.setTooltip ("Correct at a set strength, or go back to the sung pitch.");
    correctMenuButton.onClick = [this] { showCorrectMenu(); };
    settingsButton.setTooltip ("Settings: where recordings are kept.");
    settingsButton.onClick = [this] { showSettingsMenu(); };

    setupSlider (driftSlider, 0.0, 100.0, 0.0, " %");
    setupSlider (modulationSlider, 0.0, 200.0, 100.0, " %");
    driftSlider.onDragStart = modulationSlider.onDragStart = [this] { sliderDragging = true; audioProcessor.beginGesture(); };
    driftSlider.onDragEnd = modulationSlider.onDragEnd = [this] { sliderDragging = false; };
    driftSlider.onValueChange = [this] { editTargets ([v = driftSlider.getValue() / 100.0] (cantor::Note& n) { n.driftCorrection = v; }); };
    modulationSlider.onValueChange = [this] { editTargets ([v = modulationSlider.getValue() / 100.0] (cantor::Note& n) { n.modulationScale = v; }); };

    // ---- look ------------------------------------------------------------------------------
    using Theme::Icon;
    Theme::setPrimary (transferButton);
    transferButton.setTooltip ("Record from the track: press, then play the part in the host.");
    Theme::setIcon (playButton, Icon::play);
    Theme::setIcon (undoButton, Icon::undo);
    Theme::setIcon (redoButton, Icon::redo);
    undoButton.setTooltip ("Undo");
    redoButton.setTooltip ("Redo");
    playButton.setTooltip ("Play / stop (space) while the host is stopped.");
    undoButton.setConnectedEdges (juce::Button::ConnectedOnRight);
    redoButton.setConnectedEdges (juce::Button::ConnectedOnLeft);
    Theme::setMenu (correctMenuButton);
    Theme::setIcon (settingsButton, Icon::gear);
    Theme::setIcon (exportMidiButton, Icon::waveform);
    Theme::setPlain (exportMidiButton);
    Theme::setIcon (hearMidiButton, Icon::headphones);
    Theme::setPlain (hearMidiButton);
    Theme::setIcon (correctButton, Icon::wand, true);
    Theme::setIcon (zoomOutButton, Icon::minus);
    Theme::setIcon (zoomInButton, Icon::plus);
    Theme::setRaised (zoomInButton);
    Theme::setRaised (fitButton);
    Theme::setRaised (correctButton);
    zoomOutButton.setTooltip ("Zoom out in time (or Cmd + scroll)");
    zoomInButton.setTooltip ("Zoom in in time (or Cmd + scroll)");
    fitButton.setTooltip ("Show the whole take");
    zoomOutButton.onClick = [this] { noteEditor.zoomTime (1.0 / 1.4); };
    zoomInButton.onClick = [this] { noteEditor.zoomTime (1.4); };
    fitButton.onClick = [this] { noteEditor.zoomToFit(); };
    waveformSwitch.setTitle ("Waveform");
    waveformSwitch.setTooltip ("Shapes each note like the loudness of the voice in it. Off: plain bars.");
    waveformSwitch.setToggleState (openSettings()->getBoolValue (waveformKey, true), juce::dontSendNotification);
    noteEditor.setWaveformShown (waveformSwitch.getToggleState());
    waveformSwitch.onClick = [this]
    {
        noteEditor.setWaveformShown (waveformSwitch.getToggleState());
        openSettings()->setValue (waveformKey, waveformSwitch.getToggleState());
    };
    for (auto* l : { &keyLabel, &scaleLabel, &strengthLabel, &driftLabel, &modulationLabel, &instrumentLabel, &bendLabel, &midiModeLabel, &viewLabel, &waveformLabel, &zoomLabel })
    {
        l->setFont (Theme::font (13.5f));
        l->setColour (juce::Label::textColourId, Theme::text.withAlpha (0.88f));
        l->setBorderSize ({});
        l->setInterceptsMouseClicks (false, false);
    }

    noteEditor.onSelectionChanged = [this] { syncExpressionSliders(); describeSelection(); updateButtons(); };

    statusLabel.setJustificationType (juce::Justification::centredLeft);
    statusLabel.setFont (Theme::font (14.0f));

    // Clicking a control leaves the keyboard with the notes: space, Delete and Cmd+Z keep working.
    const std::function<void (juce::Component&)> leaveFocus = [&] (juce::Component& c)
    {
        c.setMouseClickGrabsKeyboardFocus (false);
        for (auto* child : c.getChildren()) leaveFocus (*child);
    };
    for (auto* c : getChildren())
        if (c != &noteEditor)
            leaveFocus (*c);
    audioProcessor.takeOutputPeak(); // what played before the editor opened

    audioProcessor.addChangeListener (this);
    setOpaque (true); // paint() covers everything, so the host window behind is never redrawn
    setResizable (true, true);
    setResizeLimits (900, 610, 3000, 2000);
    setSize (1200, 652);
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
    setLookAndFeel (nullptr);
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
    if (const juce::String now = audioProcessor.isPreviewPlaying() ? "Stop" : "Play"; now != playButton.getButtonText())
    {
        playButton.setButtonText (now);
        Theme::setIcon (playButton, audioProcessor.isPreviewPlaying() ? Theme::Icon::stop : Theme::Icon::play);
    }
    playButton.setEnabled (hasTake);
    undoButton.setEnabled (audioProcessor.canUndo());
    redoButton.setEnabled (audioProcessor.canRedo());
    mergeButton.setEnabled (noteEditor.getSelection().size() >= 2);
    muteButton.setEnabled (! noteEditor.getSelection().empty());
    for (auto* c : std::initializer_list<juce::Component*> { &correctButton, &correctMenuButton, &fitButton, &correctStrength, &driftSlider, &modulationSlider })
        c->setEnabled (hasTake);
    const bool busy = audioProcessor.isTransferArmed() || audioProcessor.isCapturing();
    juce::String text = busy || selectionText.isEmpty() ? audioProcessor.getStatus() + takeSummary() : selectionText;
    if (audioProcessor.isExportingAudio())
        text = "Exporting audio...";
    else if (message.isNotEmpty() && juce::Time::getMillisecondCounter() - messageAt < messageMs)
        text = message;
    if (const auto warning = audioProcessor.getWarning(); warning.isNotEmpty())
        text = warning; // a recording that may be lost comes before anything else
    if (const bool warn = audioProcessor.getWarning().isNotEmpty(); warn != warningShown)
    {
        warningShown = warn;
        repaint (infoIcon);
    }
    statusLabel.setTooltip (text); // in full, should it not fit
    statusLabel.setColour (juce::Label::textColourId, warningShown ? Theme::warning : Theme::text.withAlpha (0.9f));
    statusLabel.setText (text, juce::dontSendNotification);
}

/** " • 0:00.000 – 0:07.842" after the note count: where the take starts and ends. */
juce::String CantorAudioProcessorEditor::takeSummary() const
{
    const auto* take = audioProcessor.getTake();
    if (take == nullptr || ! audioProcessor.getStatus().endsWith (" notes"))
        return {};
    auto clock = [] (double seconds)
    {
        const auto ms = (juce::int64) std::llround (seconds * 1000.0);
        return juce::String (ms / 60000) + ":" + juce::String (ms / 1000 % 60).paddedLeft ('0', 2) + "." + juce::String (ms % 1000).paddedLeft ('0', 3);
    };
    return juce::String::fromUTF8 ("  \xe2\x80\xa2  ") + clock (0.0) + juce::String::fromUTF8 (" \xe2\x80\x93 ") + clock ((double) take->audio.size() / take->sampleRate);
}

void CantorAudioProcessorEditor::changeListenerCallback (juce::ChangeBroadcaster*)
{
    noteEditor.refresh();
    syncScaleBoxes();
    describeSelection();
    syncExpressionSliders();
    updateButtons();
}

bool CantorAudioProcessorEditor::keyPressed (const juce::KeyPress& key)
{
    // A value being typed keeps its keys, also those the text box has no use for (redo at the end of its history).
    for (auto* slider : { &correctStrength, &driftSlider, &modulationSlider })
        for (auto* child : slider->getChildren())
            if (auto* box = dynamic_cast<juce::Label*> (child); box != nullptr && box->isBeingEdited())
                return false;
    return noteEditor.keyPressed (key);
}

void CantorAudioProcessorEditor::timerCallback()
{
    // Playhead and transport state change on the audio thread.
    noteEditor.updatePlayhead();
    updateButtons();
    meter.push (audioProcessor.takeOutputPeak());
}

void CantorAudioProcessorEditor::paint (juce::Graphics& g)
{
    const auto all = getLocalBounds().toFloat();
    g.fillAll (Theme::panelBottom);

    // Header and sidebar: lit from the top left.
    const auto header = all.withHeight ((float) headerHeight);
    g.setGradientFill ({ Theme::panelTop, 0.0f, 0.0f, Theme::panelBottom.brighter (0.05f), all.getWidth() * 0.55f, (float) headerHeight, false });
    g.fillRect (header);
    const auto sidebar = all.withTrimmedTop ((float) headerHeight).withWidth ((float) sidebarWidth);
    g.setGradientFill ({ Theme::panelTop.interpolatedWith (Theme::panelBottom, 0.25f), 0.0f, sidebar.getY(), Theme::panelBottom.brighter (0.02f), sidebar.getRight(), sidebar.getBottom(), false });
    g.fillRect (sidebar);

    g.setColour (Theme::outline);
    g.drawHorizontalLine (headerHeight - 1, 0.0f, all.getWidth());
    g.drawVerticalLine (sidebarWidth - 1, (float) headerHeight, all.getHeight());
    g.drawHorizontalLine (getHeight() - statusHeight, (float) sidebarWidth, all.getWidth());
    for (const int y : dividers)
        g.drawHorizontalLine (y, 14.0f, (float) sidebarWidth - 14.0f);

    Theme::drawLogo (g, { 16.0f, 9.0f, 36.0f, 43.0f });
    if (transferButton.getX() > 160)
    {
        g.setColour (Theme::text);
        g.setFont (Theme::font (24.0f));
        g.drawText ("Cantor", 68, 0, 110, headerHeight - 2, juce::Justification::centredLeft);
    }
    Theme::drawIcon (g, Theme::Icon::waveform, waveformLabel.getBounds().toFloat().withWidth (17.0f).withSizeKeepingCentre (17.0f, 17.0f).translated (-24.0f, 0.0f), Theme::textDim);
    Theme::drawIcon (g, Theme::Icon::info, infoIcon.toFloat(), warningShown ? Theme::warning : Theme::text.withAlpha (0.85f));
}

void CantorAudioProcessorEditor::resized()
{
    auto area = getLocalBounds();

    // ---- header ------------------------------------------------------------
    auto header = area.removeFromTop (headerHeight).withTrimmedBottom (1).reduced (0, 11);
    const bool roomy = getWidth() >= 1040;
    header.removeFromLeft (roomy ? sidebarWidth + 10 : 66);
    header.removeFromRight (12);
    const int gap = roomy ? 12 : 6;
    auto left = [&] (juce::Component& c, int width, int after) { c.setBounds (header.removeFromLeft (width)); header.removeFromLeft (after); };
    auto right = [&] (juce::Component& c, int width, int after) { c.setBounds (header.removeFromRight (width)); header.removeFromRight (after); };
    left (transferButton, 86, gap);
    left (loadButton, 74, gap);
    left (playButton, 56, gap);
    left (undoButton, 42, 0);
    left (redoButton, 42, gap);
    left (mergeButton, 70, gap / 2);
    left (muteButton, 62, gap);
    left (correctMenuButton, 128, gap);
    right (exportMidiButton, 38, 4);
    right (settingsButton, 40, 8);
    right (sourceBox, 96, 0);

    // ---- sidebar -----------------------------------------------------------
    auto side = area.removeFromLeft (sidebarWidth).withTrimmedRight (1).reduced (13, 0);
    side.removeFromTop (18);
    dividers.clear();
    auto labels = side.removeFromTop (24);
    keyLabel.setBounds (labels.removeFromLeft (80).withTrimmedLeft (3));
    scaleLabel.setBounds (labels.withTrimmedLeft (15));
    auto boxes = side.removeFromTop (36);
    keyBox.setBounds (boxes.removeFromLeft (72));
    boxes.removeFromLeft (12);
    scaleBox.setBounds (boxes);
    side.removeFromTop (12);
    correctButton.setBounds (side.removeFromTop (42));
    side.removeFromTop (16);
    for (const auto& [label, slider] : { std::pair { &strengthLabel, &correctStrength }, std::pair { &driftLabel, &driftSlider }, std::pair { &modulationLabel, &modulationSlider } })
    {
        label->setBounds (side.removeFromTop (18).withTrimmedLeft (3));
        slider->setBounds (side.removeFromTop (30));
        side.removeFromTop (4);
    }
    auto divider = [&] { side.removeFromTop (7); dividers.push_back (side.getY()); side.removeFromTop (8); };
    divider();
    for (const auto& [label, box] : { std::pair { &instrumentLabel, &instrumentBox }, std::pair { &bendLabel, &bendRangeBox }, std::pair { &midiModeLabel, &midiModeBox } })
    {
        auto row = side.removeFromTop (32);
        label->setBounds (row.removeFromLeft (76).withTrimmedLeft (3));
        box->setBounds (row);
    }
    divider();
    viewLabel.setBounds (side.removeFromTop (18).withTrimmedLeft (3));
    auto row = side.removeFromTop (28);
    waveformSwitch.setBounds (row.removeFromRight (40).withSizeKeepingCentre (38, 21));
    waveformLabel.setBounds (row.withTrimmedLeft (28));
    side.removeFromTop (4);
    row = side.removeFromTop (32);
    fitButton.setBounds (row.removeFromRight (40));
    zoomInButton.setBounds (row.removeFromRight (34));
    zoomOutButton.setBounds (row.removeFromRight (34));
    zoomLabel.setBounds (row.withTrimmedLeft (3));

    // ---- status bar --------------------------------------------------------
    auto status = area.removeFromBottom (statusHeight).withTrimmedTop (1).withTrimmedLeft (14).withTrimmedRight (24);
    infoIcon = status.removeFromLeft (52).withTrimmedLeft (16).withSizeKeepingCentre (20, 20);
    hearMidiButton.setBounds (status.removeFromRight (36).withSizeKeepingCentre (36, 34));
    status.removeFromRight (10);
    meter.setBounds (status.removeFromRight (140).withSizeKeepingCentre (140, 22));
    status.removeFromRight (12);
    midiDragHandle->setBounds (status.removeFromRight (80).withSizeKeepingCentre (80, 26));
    status.removeFromRight (8);
    statusLabel.setBounds (status);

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
