// Editor interaction tests: mouse and key events are delivered to whatever component of the
// real editor lies under the pointer. Built into qa_plugin_integration.
// Set CANTOR_UI_SNAPSHOTS=<folder> to save a PNG of the editor after each step.

#include <JuceHeader.h>

#include "PluginEditor.h"

#include "Signals.h"
#include "TestHarness.h"

namespace
{
using juce::ModifierKeys;

void pumpMs (int ms) { juce::MessageManager::getInstance()->runDispatchLoopUntil (ms); }

struct Rig
{
    CantorAudioProcessor p;
    std::unique_ptr<juce::AudioProcessorEditor> editor;
    NoteEditor* roll = nullptr;
    juce::File file;

    explicit Rig (const char* realVocal = nullptr)
    {
        p.prepareToPlay (44100.0, 512);
        if (realVocal != nullptr)
        {
            p.loadAudioFile (juce::File (realVocal));
        }
        else
        {
            // 220, 262, 196, 247 Hz, 0.5 s each with short rests.
            const auto x = signals::voice (44100.0, 2.4, [] (double t)
            {
                const double f[] = { 220.0, 261.63, 196.0, 246.94 };
                const int i = (int) (t / 0.6);
                return t - i * 0.6 < 0.5 ? f[std::min (i, 3)] * std::exp2 (0.2 / 12.0 * std::sin (2 * M_PI * 5.5 * t)) : 0.0;
            });
            file = juce::File::createTempFile (".wav");
            juce::WavAudioFormat format;
            std::unique_ptr<juce::AudioFormatWriter> w (format.createWriterFor (new juce::FileOutputStream (file), 44100.0, 1, 24, {}, 0));
            const float* ch[] = { x.data() };
            w->writeFromFloatArrays (ch, 1, (int) x.size());
            w.reset();
            p.loadAudioFile (file);
        }
        for (int waited = 0; waited < 15000 && p.getTake() == nullptr; waited += 20)
            pumpMs (20);
        editor.reset (p.createEditor());
        editor->setVisible (true);
        for (auto* c : editor->getChildren())
            if (auto* r = dynamic_cast<NoteEditor*> (c))
                roll = r;
        pumpMs (60);
    }

    ~Rig()
    {
        editor.reset();
        if (file != juce::File())
        {
            if (p.getTake() != nullptr) p.getTake()->file.deleteFile();
            file.deleteFile();
        }
    }

    juce::MouseEvent event (juce::Component* c, juce::Point<float> at, juce::Point<float> downAt, ModifierKeys mods, int clicks, bool dragged)
    {
        const auto local = c->getLocalPoint (editor.get(), at), localDown = c->getLocalPoint (editor.get(), downAt);
        const auto now = juce::Time::getCurrentTime();
        return { juce::Desktop::getInstance().getMainMouseSource(), local, mods.withFlags (ModifierKeys::leftButtonModifier), 1.0f,
                 0.0f, 0.0f, 0.0f, 0.0f, c, c, now, localDown, now, clicks, dragged };
    }

    void drag (juce::Point<float> from, juce::Point<float> to, ModifierKeys mods = {})
    {
        auto* c = editor->getComponentAt (from);
        c->mouseDown (event (c, from, from, mods, 1, false));
        if (from != to)
            for (int i = 1; i <= 8; ++i)
                c->mouseDrag (event (c, from + (to - from) * ((float) i / 8.0f), from, mods, 1, true));
        c->mouseUp (event (c, to, from, mods, 1, from != to));
        pumpMs (60);
    }
    void click (juce::Point<float> at, ModifierKeys mods = {}) { drag (at, at, mods); }
    void doubleClick (juce::Point<float> at)
    {
        click (at);
        auto* c = editor->getComponentAt (at);
        c->mouseDoubleClick (event (c, at, at, {}, 2, false));
        pumpMs (60);
    }
    /** The slider under the label with this text. */
    juce::Slider* slider (const juce::String& label)
    {
        juce::Slider* best = nullptr;
        for (auto* c : editor->getChildren())
            if (auto* l = dynamic_cast<juce::Label*> (c); l != nullptr && l->getText() == label)
                for (auto* o : editor->getChildren())
                    if (auto* sl = dynamic_cast<juce::Slider*> (o))
                        if (sl->getY() >= l->getBottom() && (best == nullptr || sl->getY() < best->getY()))
                            best = sl;
        CHECK_MSG (best != nullptr, "no slider '%s'", label.toRawUTF8());
        return best;
    }
    void wheel (juce::Point<float> at, float dx, float dy, ModifierKeys mods = {})
    {
        juce::MouseWheelDetails w { dx, dy, false, true, false };
        auto* c = editor->getComponentAt (at);
        c->mouseWheelMove (event (c, at, at, mods, 0, false), w);
    }
    void press (juce::KeyPress k) { roll->keyPressed (k); pumpMs (60); }

    template <typename T> T* button (const juce::String& text)
    {
        for (auto* c : editor->getChildren())
            if (auto* b = dynamic_cast<T*> (c))
                if (b->getButtonText() == text)
                    return b;
        CHECK_MSG (false, "no button '%s'", text.toRawUTF8());
        return nullptr;
    }
    void pressButton (const juce::String& text)
    {
        auto* b = button<juce::TextButton> (text);
        CHECK_MSG (b->isEnabled(), "button '%s' is disabled", text.toRawUTF8());
        CHECK_MSG (editor->getComponentAt (b->getBounds().getCentre()) == b, "button '%s' is covered", text.toRawUTF8());
        if (b->onClick) b->onClick();
        pumpMs (60);
    }
    bool enabled (const juce::String& text) { return button<juce::TextButton> (text)->isEnabled(); }

    const cantor::Note& note (size_t i) { return p.getNotes()[i]; }
    juce::Point<float> at (size_t i, float proportion = 0.5f)
    {
        const auto r = roll->noteBounds (note (i));
        return editor->getLocalPoint (roll, juce::Point<float> (r.getX() + r.getWidth() * proportion, r.getCentreY()));
    }

    void snapshot (const juce::String& name)
    {
        const auto dir = juce::SystemStats::getEnvironmentVariable ("CANTOR_UI_SNAPSHOTS", {});
        if (dir.isEmpty())
            return;
        const auto out = juce::File (dir).getChildFile (name + ".png");
        out.deleteFile();
        juce::FileOutputStream s (out);
        juce::PNGImageFormat().writeImageToStream (editor->createComponentSnapshot (editor->getLocalBounds()), s);
    }
};

constexpr float semitonePx = 14.0f; // default zoom
} // namespace

TEST ("ui: drag notes with snap, fine drag, scale snap, undo and redo")
{
    Rig r;
    CHECK_MSG (r.p.getNotes().size() == 4, "%zu notes", r.p.getNotes().size());
    if (r.p.getNotes().size() != 4) return;
    const double before = r.note (0).pitch();
    for (size_t i = 0; i < 4; ++i) // a newly opened editor shows the notes around mid-height
        CHECK_MSG (std::abs (r.at (i).y - 370.0f) < 150.0f, "note %zu at y %.0f", i, r.at (i).y);

    r.drag (r.at (0), r.at (0) - juce::Point<float> (0, 2 * semitonePx));
    CHECK_MSG (r.note (0).pitch() == 59.0, "dragged to %.3f", r.note (0).pitch());
    CHECK (r.roll->getSelection().size() == 1 && r.enabled ("Undo") && ! r.enabled ("Redo"));
    r.snapshot ("drag");

    r.pressButton ("Undo");
    CHECK (r.note (0).pitch() == before && ! r.enabled ("Undo"));
    r.press (juce::KeyPress ('z', ModifierKeys::commandModifier | ModifierKeys::shiftModifier, 0));
    CHECK (r.note (0).pitch() == 59.0);
    r.press (juce::KeyPress ('z', ModifierKeys::commandModifier, 0));
    CHECK (r.note (0).pitch() == before);

    r.drag (r.at (1), r.at (1) - juce::Point<float> (0, 0.5f * semitonePx), ModifierKeys::altModifier);
    CHECK_MSG (std::abs (r.note (1).pitchShift - 0.5) < 1e-6, "fine drag shifted %.3f", r.note (1).pitchShift);
    r.pressButton ("Undo");

    // A drag that returns no change must not leave an empty undo step.
    r.click (r.at (2));
    CHECK (! r.enabled ("Undo"));
    r.drag (r.at (2), r.at (2) + juce::Point<float> (2.0f, 4.0f)); // a third of a semitone snaps back
    CHECK (r.note (2).pitch() == 55.0 || r.note (2).pitchShift == 0.0);
    if (r.note (2).pitchShift == 0.0)
        CHECK (! r.enabled ("Undo"));
    else
        r.pressButton ("Undo");

    r.p.setScale ({ cantor::Scale::Type::major, 0 });
    r.drag (r.at (0), r.at (0) - juce::Point<float> (0, 1.2f * semitonePx)); // 57 + 1.2 -> B (59), not A#
    CHECK_MSG (r.note (0).pitch() == 59.0, "scale drag to %.3f", r.note (0).pitch());
    r.snapshot ("scale");
}

TEST ("ui: selection, multi-drag, split, merge, mute")
{
    Rig r;
    if (r.p.getNotes().size() != 4) { CHECK (false); return; }

    r.click (r.at (0));
    r.click (r.at (1), ModifierKeys::shiftModifier);
    CHECK (r.roll->getSelection().size() == 2);
    const double p0 = r.note (0).pitch(), p1 = r.note (1).pitch();
    r.drag (r.at (0), r.at (0) + juce::Point<float> (0, 3 * semitonePx));
    CHECK (std::abs ((r.note (0).pitch() - p0) - (r.note (1).pitch() - p1)) < 1e-9 && r.note (0).pitch() == 54.0);
    CHECK (r.roll->getSelection().size() == 2);
    r.click (r.at (1)); // a plain click narrows the selection
    CHECK (r.roll->getSelection().size() == 1);

    r.doubleClick (r.at (2, 0.4f));
    CHECK_MSG (r.p.getNotes().size() == 5 && r.note (2).end == r.note (3).start, "split gave %zu notes", r.p.getNotes().size());
    r.snapshot ("split");
    r.click (r.at (2));
    r.click (r.at (3), ModifierKeys::shiftModifier);
    r.pressButton ("Merge");
    CHECK (r.p.getNotes().size() == 4);

    r.click (r.at (3));
    r.press (juce::KeyPress (juce::KeyPress::backspaceKey));
    CHECK (r.note (3).muted);
    r.snapshot ("mute");
    r.pressButton ("Mute");
    CHECK (! r.note (3).muted);

    r.press (juce::KeyPress ('a', ModifierKeys::commandModifier, 0));
    CHECK (r.roll->getSelection().size() == 4);
    r.click ({ 600.0f, 120.0f }); // empty space
    CHECK (r.roll->getSelection().empty());
}

TEST ("ui: move notes in time, stretch by an edge, split a moved note, save and reload")
{
    Rig r;
    if (r.p.getNotes().size() != 4) { CHECK (false); return; }
    const auto original = r.p.getNotes();

    // Sideways drag on the body: later in time, same audio, same pitch, one undo step.
    r.drag (r.at (1), r.at (1) + juce::Point<float> (6.0f, 1.0f));
    CHECK_MSG (r.note (1).outputStart() > original[1].start, "not moved: %lld", (long long) r.note (1).outputStart());
    CHECK (r.note (1).outputEnd() - r.note (1).outputStart() == original[1].end - original[1].start);
    CHECK (r.note (1).start == original[1].start && r.note (1).pitch() == original[1].pitch());
    CHECK (! r.note (0).isRetimed());
    r.snapshot ("moved");
    CHECK (r.p.undo());
    CHECK (r.p.getNotes() == original);
    CHECK (r.p.redo());

    // Mostly-vertical drag still changes pitch only.
    const double pitch3 = r.note (3).pitch();
    r.drag (r.at (3), r.at (3) + juce::Point<float> (1.0f, -semitonePx));
    CHECK_MSG (! r.note (3).isRetimed() && r.note (3).pitch() == std::round (pitch3) + 1.0, "pitch %.3f", r.note (3).pitch());

    // Grab the end edge of note 2: it stretches; its start and the audio it reads stay.
    const auto rect = r.roll->noteBounds (r.note (2));
    const auto edge = r.editor->getLocalPoint (r.roll, juce::Point<float> (rect.getRight() - 1.0f, rect.getCentreY()));
    r.drag (edge, edge + juce::Point<float> (8.0f, 0.0f));
    CHECK_MSG (r.note (2).outputEnd() > original[2].end, "not stretched: %lld", (long long) r.note (2).outputEnd());
    CHECK (r.note (2).outputStart() == original[2].start && r.note (2).start == original[2].start && r.note (2).end == original[2].end);
    CHECK (r.roll->getSelection() == std::set<uint32_t> { r.note (2).id });
    r.snapshot ("stretched");

    // Splitting the stretched note keeps where both halves sound.
    const auto stretchedEnd = r.note (2).outputEnd();
    r.doubleClick (r.at (2, 0.5f));
    CHECK_MSG (r.p.getNotes().size() == 5, "split gave %zu notes", r.p.getNotes().size());
    if (r.p.getNotes().size() != 5) return;
    CHECK (r.note (2).outputStart() == original[2].start && r.note (3).outputEnd() == stretchedEnd);
    CHECK (r.note (2).outputEnd() == r.note (3).outputStart());

    // Save and reload: timing comes back exactly; then at 48 kHz it is converted.
    juce::MemoryBlock state;
    r.p.getStateInformation (state);
    CantorAudioProcessor q;
    q.prepareToPlay (44100.0, 512);
    q.setStateInformation (state.getData(), (int) state.getSize());
    for (int waited = 0; waited < 15000 && (q.getTake() == nullptr || q.getNotes().size() != 5); waited += 20)
        pumpMs (20);
    CHECK (q.getNotes().size() == 5);
    for (size_t i = 0; i < std::min<size_t> (5, q.getNotes().size()); ++i)
        CHECK_MSG (q.getNotes()[i].outputStart() == r.note (i).outputStart() && q.getNotes()[i].outputEnd() == r.note (i).outputEnd()
                       && q.getNotes()[i].isRetimed() == r.note (i).isRetimed(), "note %zu timing differs after reload", i);
    q.prepareToPlay (48000.0, 512);
    for (int waited = 0; waited < 15000 && (q.getTake() == nullptr || q.getTake()->sampleRate != 48000.0); waited += 20)
        pumpMs (20);
    pumpMs (100);
    const double ratio = 48000.0 / 44100.0;
    for (size_t i = 0; i < std::min<size_t> (5, q.getNotes().size()); ++i)
        CHECK_MSG (std::abs ((double) q.getNotes()[i].outputEnd() - (double) r.note (i).outputEnd() * ratio) <= 1.0,
                   "note %zu end not converted to 48 kHz", i);
}

TEST ("ui: correct pitch, custom scale keys, zoom, scroll, playhead")
{
    Rig r;
    if (r.p.getNotes().size() != 4) { CHECK (false); return; }

    r.p.setScale ({ cantor::Scale::Type::custom, 0, 0xfff });
    pumpMs (60);
    // Switch off G (note 2 is G3, 55) by clicking its piano key: it must then go to F# or G#.
    const auto key = juce::Point<float> ((float) r.roll->getX() + 50.0f, r.at (2).y - (float) ((55.0 - r.note (2).pitch()) * semitonePx));
    r.click (key);
    CHECK_MSG (r.p.getScale().customMask == (0xfff & ~(1 << 7)), "mask %03x", r.p.getScale().customMask);
    r.pressButton ("Correct Pitch");
    for (size_t i = 0; i < 4; ++i)
        CHECK_MSG (r.p.getScale().contains ((int) std::lround (r.note (i).pitch())) && std::abs (r.note (i).pitch() - std::round (r.note (i).pitch())) < 1e-9,
                   "note %zu corrected to %.3f", i, r.note (i).pitch());
    r.snapshot ("custom");

    // Zoom keeps the time under the pointer in place.
    const auto target = r.at (2, 0.0f);
    r.wheel (target, 0.0f, 0.5f, ModifierKeys::commandModifier);
    CHECK_MSG (std::abs (r.at (2, 0.0f).x - target.x) < 1.0f, "zoom moved anchor by %.1f px", r.at (2, 0.0f).x - target.x);
    const auto y = r.at (2).y;
    r.wheel (target, 0.0f, 0.25f);
    CHECK (r.at (2).y > y);

    // Ruler click moves the playhead while stopped; Play after the end starts over.
    r.click (r.roll->getPosition().toFloat() + juce::Point<float> (150.0f, 20.0f));
    const auto position = r.p.getPlayheadPosition();
    CHECK (position > 0);
    r.p.setPreviewPosition ((int64_t) r.p.getTake()->audio.size() + 10);
    r.pressButton ("Play");
    juce::AudioBuffer<float> b (2, 512);
    juce::MidiBuffer m;
    r.p.processBlock (b, m);
    CHECK (r.p.getPlayheadPosition() == 0 && r.p.isPreviewPlaying());
}

TEST ("ui: sliders, space bar, horizontal scroll, pitch zoom, keyboard focus, transfer button")
{
    Rig r;
    if (r.p.getNotes().size() != 4) { CHECK (false); return; }
    CHECK (r.roll->getWantsKeyboardFocus());

    // Sliders act on the selection; one drag is one undo step.
    r.click (r.at (1));
    auto* mod = r.slider ("Modulation");
    mod->onDragStart();
    for (double v : { 80.0, 40.0, 0.0 }) mod->setValue (v, juce::sendNotificationSync);
    mod->onDragEnd();
    pumpMs (60);
    CHECK (r.note (1).modulationScale == 0.0 && r.note (0).modulationScale == 1.0);
    r.pressButton ("Undo");
    CHECK (r.note (1).modulationScale == 1.0 && ! r.enabled ("Undo"));
    CHECK_MSG (mod->getValue() == 100.0, "slider shows %.0f after undo", mod->getValue());

    // With nothing selected they act on every note; typed values are undoable too.
    r.click ({ 600.0f, 120.0f });
    r.slider ("Drift Corr.")->setValue (50.0, juce::sendNotificationSync);
    pumpMs (60);
    for (size_t i = 0; i < 4; ++i) CHECK (r.note (i).driftCorrection == 0.5);
    r.pressButton ("Undo");
    for (size_t i = 0; i < 4; ++i) CHECK (r.note (i).driftCorrection == 0.0);

    r.press (juce::KeyPress (juce::KeyPress::spaceKey));
    CHECK (r.p.isPreviewPlaying());
    r.press (juce::KeyPress (juce::KeyPress::spaceKey));
    CHECK (! r.p.isPreviewPlaying());

    auto before = r.at (1);
    r.wheel (before, 0.0f, -0.25f, ModifierKeys::shiftModifier);
    CHECK_MSG (std::abs (r.at (1).x - (before.x - 100.0f)) < 1.0f, "scrolled by %.1f px", r.at (1).x - before.x);
    before = r.at (1);
    const float height = r.roll->noteBounds (r.note (1)).getHeight();
    r.wheel (before, 0.0f, 0.25f, ModifierKeys::altModifier);
    CHECK (r.roll->noteBounds (r.note (1)).getHeight() > 1.3f * height);
    CHECK_MSG (std::abs (r.at (1).y - before.y) < 1.0f, "pitch zoom moved anchor by %.1f px", r.at (1).y - before.y);

    r.pressButton ("Transfer");
    CHECK (r.p.isTransferArmed());
    r.pressButton ("Transfer");
    CHECK (! r.p.isTransferArmed());
}

// Visual check on a recording: CANTOR_UI_VOCAL=<file> with CANTOR_UI_SNAPSHOTS.
TEST ("ui: snapshot of a real vocal (only with CANTOR_UI_VOCAL)")
{
    const auto vocal = juce::SystemStats::getEnvironmentVariable ("CANTOR_UI_VOCAL", {});
    if (vocal.isEmpty())
        return;
    Rig r (vocal.toRawUTF8());
    CHECK (r.p.getTake() != nullptr);
    r.snapshot ("vocal");
    if (r.p.getTake() != nullptr) r.p.getTake()->file.deleteFile();
}

namespace
{
struct LiveHead : juce::AudioPlayHead
{
    bool playing = false;
    juce::int64 pos = 0;
    juce::Optional<PositionInfo> getPosition() const override
    {
        PositionInfo info;
        info.setIsPlaying (playing);
        info.setTimeInSamples (pos);
        return info;
    }
};

/** Plays `x` (from `from` to `to`) into the processor in 512-sample blocks, pumping the message loop
    in real time so the worker, the editor timer and painting run as in a host. */
void playInto (CantorAudioProcessor& p, LiveHead& head, const std::vector<float>& x, size_t from, size_t to)
{
    const int block = 512;
    juce::AudioBuffer<float> buffer (2, block);
    juce::MidiBuffer midi;
    const auto t0 = juce::Time::getMillisecondCounterHiRes();
    for (size_t i = from; i < to; i += block)
    {
        const int n = (int) std::min<size_t> (block, to - i);
        buffer.setSize (2, n, false, false, true);
        for (int c = 0; c < 2; ++c)
            for (int k = 0; k < n; ++k)
                buffer.setSample (c, k, x[i + (size_t) k]);
        head.playing = true;
        head.pos = (juce::int64) i;
        p.processBlock (buffer, midi);
        // Keep pace with real time (the live view is meant to follow the voice).
        const double due = t0 + 1000.0 * (double) (i + (size_t) n - from) / 44100.0;
        const double wait = due - juce::Time::getMillisecondCounterHiRes();
        if (wait > 1.0)
            pumpMs ((int) wait);
    }
}
}

TEST ("ui: live pitch while Transfer records, then the analysed take (BL-344)")
{
    Rig r;
    if (r.p.getNotes().size() != 4) { CHECK (false); return; }
    const auto before = r.p.getNotes();
    LiveHead head;
    r.p.setPlayHead (&head);

    // A new recording: 330 Hz (E4) then 392 Hz (G4), 0.6 s each.
    const auto x = signals::voice (44100.0, 1.6, [] (double t) { return t < 0.1 || t > 1.5 ? 0.0 : (t < 0.8 ? 329.63 : 392.0); });
    r.p.setTransferArmed (true);
    playInto (r.p, head, x, 0, (size_t) (0.6 * 44100.0));
    pumpMs (80);
    r.snapshot ("live-1-first-note");
    CHECK_MSG (r.roll->isShowingLive(), "live view not shown while recording");
    CHECK_MSG (r.roll->liveReadout().startsWith ("E4"), "readout while singing E4: '%s'", r.roll->liveReadout().toRawUTF8());

    // Editing is off while recording: a click and Delete change nothing.
    r.click (r.editor->getLocalPoint (r.roll, r.roll->getLocalBounds().getCentre().toFloat()));
    r.roll->keyPressed (juce::KeyPress (juce::KeyPress::deleteKey));
    CHECK (r.p.getNotes() == before);

    playInto (r.p, head, x, (size_t) (0.6 * 44100.0), (size_t) (1.2 * 44100.0));
    pumpMs (80);
    r.snapshot ("live-2-second-note");
    CHECK_MSG (r.roll->liveReadout().startsWith ("G4"), "readout while singing G4: '%s'", r.roll->liveReadout().toRawUTF8());
    LiveCapture view;
    r.p.updateLiveCapture (view);
    CHECK_MSG (view.notes.size() == 2 && std::abs (view.notes[0].midi - 64.0) < 0.2 && std::abs (view.notes[1].midi - 67.0) < 0.2 && view.notes[1].open,
               "live notes: %zu", view.notes.size());
    // The view keeps up with the input: within 30 ms of algorithm latency plus one worker pass and one block.
    const double behind = (double) ((int64_t) (1.2 * 44100.0) - (int64_t) (view.finalFrames.size() + view.provisionalFrames.size()) * view.hop) / 44100.0;
    CHECK_MSG (behind < 0.030 + 0.015 + 512.0 / 44100.0 + 0.08, "live pitch %.0f ms behind the input", 1000.0 * behind);

    playInto (r.p, head, x, (size_t) (1.2 * 44100.0), x.size());
    // Host stops: the recording is analysed and replaces the live view.
    juce::AudioBuffer<float> silence (2, 512);
    silence.clear();
    juce::MidiBuffer midi;
    head.playing = false;
    r.p.processBlock (silence, midi);
    const auto* old = r.p.getTake();
    bool shownWhileAnalysing = true;
    for (int waited = 0; waited < 15000 && r.p.getTake() == old; waited += 10)
    {
        pumpMs (10);
        shownWhileAnalysing = shownWhileAnalysing && (r.p.getTake() != old || r.roll->isShowingLive());
    }
    CHECK_MSG (shownWhileAnalysing, "the old take came back while the recording was analysed");
    CHECK (r.p.getTake() != old && r.p.getTake()->audio.size() >= x.size() - 1024);
    // The editor switches at its next timer tick; a loaded CI runner can be slow to deliver it.
    for (int waited = 0; waited < 3000 && r.roll->isShowingLive(); waited += 20)
        pumpMs (20);
    r.snapshot ("live-3-analysed");
    CHECK (! r.roll->isShowingLive());
    CHECK_MSG (r.p.getNotes().size() == 2, "analysed take has %zu notes", r.p.getNotes().size());
    r.p.setPlayHead (nullptr);
}

TEST ("ui: every control is on screen and none overlap, from the smallest size up")
{
    Rig r;
    for (const auto& [w, h] : { std::pair { 900, 610 }, { 1039, 610 }, { 1040, 700 }, { 1200, 652 }, { 2400, 1400 } })
    {
        r.editor->setSize (w, h);
        std::vector<juce::Component*> shown;
        for (auto* c : r.editor->getChildren())
            if (c->isVisible() && dynamic_cast<juce::TooltipWindow*> (c) == nullptr && dynamic_cast<juce::ResizableCornerComponent*> (c) == nullptr)
                shown.push_back (c);
        CHECK_MSG (shown.size() > 30, "%zu components", shown.size());
        for (size_t i = 0; i < shown.size(); ++i)
        {
            const auto a = shown[i]->getBounds();
            CHECK_MSG (! a.isEmpty() && r.editor->getLocalBounds().contains (a), "%d x %d: '%s' at %s", w, h, shown[i]->getTitle().toRawUTF8(), a.toString().toRawUTF8());
            for (size_t j = i + 1; j < shown.size(); ++j)
                CHECK_MSG (! a.intersects (shown[j]->getBounds()), "%d x %d: %s overlaps %s", w, h, a.toString().toRawUTF8(), shown[j]->getBounds().toString().toRawUTF8());
        }
    }
}

TEST ("ui: zoom buttons, fit and the waveform view")
{
    Rig r;
    if (r.p.getNotes().size() != 4) { CHECK (false); return; }
    const auto width = [&] { return r.roll->noteBounds (r.note (1)).getWidth(); };
    const float before = width();
    r.pressButton ("Zoom in");
    CHECK_MSG (std::abs (width() / before - 1.4f) < 0.02f, "zoomed by %.2f", width() / before);
    r.pressButton ("Zoom out");
    CHECK (std::abs (width() / before - 1.0f) < 0.02f);
    r.pressButton ("Fit");
    const auto first = r.roll->noteBounds (r.note (0)), last = r.roll->noteBounds (r.note (3));
    CHECK_MSG (first.getX() > 72.0f && last.getRight() < (float) r.roll->getWidth() && last.getRight() - first.getX() > 0.7f * (float) r.roll->getWidth(),
               "fit shows %.0f..%.0f of %d", first.getX(), last.getRight(), r.roll->getWidth());
    for (size_t i = 0; i < 4; ++i)
        CHECK (r.roll->getLocalBounds().toFloat().contains (r.roll->noteBounds (r.note (i))));

    const auto picture = [&] { return r.roll->createComponentSnapshot (r.roll->getLocalBounds()); };
    const auto differ = [] (const juce::Image& a, const juce::Image& b)
    {
        int n = 0;
        for (int y = 0; y < a.getHeight(); y += 2)
            for (int x = 0; x < a.getWidth(); x += 2) n += a.getPixelAt (x, y) != b.getPixelAt (x, y);
        return n;
    };
    r.roll->setWaveformShown (true);
    const auto shaped = picture();
    r.roll->setWaveformShown (false);
    CHECK (differ (shaped, picture()) > 50);
    r.roll->setWaveformShown (true);
    CHECK (differ (shaped, picture()) == 0);
}

TEST ("ui: the level meter follows the output")
{
    Rig r;
    r.p.takeOutputPeak();
    juce::AudioBuffer<float> b (2, 512);
    juce::MidiBuffer m;
    b.clear();
    b.setSample (1, 100, -0.7f);
    r.p.processBlock (b, m);
    CHECK (std::abs (r.p.takeOutputPeak() - 0.7f) < 1e-6f);
    CHECK (r.p.takeOutputPeak() == 0.0f);
}
