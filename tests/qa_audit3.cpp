// Second QA pass: probes of the code that fixed the qa_audit2 findings. Uses qa_audit2's helpers.
#define main qa_audit2_main
#include "qa_audit2.cpp"
#undef main
#line 10005 "qa_audit3.cpp"

static const size_t firstCase = cantor_test::registry().size(); // qa_audit2's own cases come before ours

namespace
{
std::vector<float> longVoice (double seconds)
{
    const auto one = voice (5.0);
    std::vector<float> x;
    while ((double) x.size() < seconds * sr) x.insert (x.end(), one.begin(), one.end());
    return x;
}
void prepare (Proc& p, double rate) { p.setRateAndBufferSizeDetails (rate, 512); p.prepareToPlay (rate, 512); }
void waitFor (Proc& p, const char* status)
{
    for (int i = 0; i < 4000 && p.getStatus() != status; ++i) juce::Thread::sleep (1);
}
double heardError (Proc& p, Head& h)
{
    play (p, h, 0, 1024);
    const auto want = renderOf (*p.getTake(), p.getNotes());
    const auto got = play (p, h, 0, (int64_t) want.size());
    return maxDiff (got, want, 1024, want.size() - 1024);
}
}

TEST ("3: an edit during a rate change that goes there and back is in the bounce")
{
    Folder folder ("3 back");
    Head h;
    Proc p;
    setup (p, h);
    p.loadAudioFile (wavOf ({ longVoice (120), {} }, "3 back.wav"));
    CHECK (settle (p));
    prepare (p, 48000.0);
    waitFor (p, "Analysing...");
    p.applyEdit ([] (NoteList& n) { for (auto& v : n) v.muted = true; return true; });
    prepare (p, sr);
    p.setNonRealtime (true);
    const auto out = play (p, h, 44100, 44100);
    CHECK_MSG (signals::rms (out, 0, out.size()) < 0.001, "the edit is missing: rms %.3f", signals::rms (out, 0, out.size()));
    p.setNonRealtime (false);
    CHECK (settle (p));
    CHECK_MSG (heardError (p, h) < 1e-6, "afterwards: %g", heardError (p, h));
}

TEST ("3: source switched there and back with an edit and a new rate: what is heard is what is shown")
{
    Folder folder ("3 source");
    Head h;
    Proc p;
    setup (p, h);
    p.loadAudioFile (wavOf ({ longVoice (120), {} }, "3 source.wav"));
    CHECK (settle (p));
    p.setSoundSource (SoundSource::whistle);
    waitFor (p, "Analysing...");
    shiftAll (p, 5.0);
    p.setSoundSource (SoundSource::voice);
    prepare (p, 48000.0);
    CHECK (settle (p));
    CHECK_MSG (heardError (p, h) < 1e-6, "differs by %g; the notes shown have shift %.1f", heardError (p, h), p.getNotes()[0].pitchShift);
}

static void randomEdits (bool sources, unsigned seed)
{
    Folder folder ("3 random");
    std::mt19937 rng (seed);
    Head h;
    Proc p;
    setup (p, h);
    p.loadAudioFile (wavOf ({ longVoice (15), {} }, "3 random.wav"));
    CHECK (settle (p));
    int wrong = 0;
    for (int k = 0; k < 40; ++k)
    {
        juce::String log;
        for (int j = 0; j < 6; ++j)
        {
            const auto what = rng() % (sources ? 8 : 7);
            log << (int) what << " ";
            switch (what)
            {
                case 0: case 1: case 2: shiftAll (p, (double) (rng() % 13) - 6.0); break;
                case 3: p.undo(); break;
                case 4: p.redo(); break;
                case 5: case 6: prepare (p, std::array { 44100.0, 48000.0, 96000.0 }[rng() % 3]); break;
                case 7: if (rng() % 3 == 0) p.setSoundSource (rng() % 2 ? SoundSource::whistle : SoundSource::voice); break;
            }
            if (rng() % 2) { const int ms = (int) (rng() % 90); log << "(" << ms << " ms) "; pump (ms); }
        }
        p.setSoundSource (SoundSource::voice);
        CHECK (settle (p));
        pump (300); // a slow machine may show the converted take late; what counts is where it ends
        CHECK (settle (p));
        if (heardError (p, h) > 1e-6) { ++wrong; std::printf ("    round %d: %s\n", k, log.toRawUTF8()); }
    }
    CHECK_MSG (wrong == 0, "%d of 40 rounds end with other audio than the notes shown", wrong);
}

TEST ("3: random edits, undo and rate changes always end with the notes shown")
{
    for (unsigned seed = 1; seed < 4; ++seed) randomEdits (false, seed);
}

TEST ("3: random edits, undo, rate and source changes always end with the notes shown")
{
    randomEdits (true, 21);
}

TEST ("3: a cut-off recording on disk is replaced by the copy inside the project")
{
    Folder folder ("3 cut");
    Head h;
    Proc p;
    setup (p, h);
    p.loadAudioFile (wavOf (stereoVoice (2.0), "3 cut.wav"));
    CHECK (settle (p));
    p.setKeepAudioInProject (true);
    const auto saved = treeOf (p);
    const auto whole = p.getTake()->audio;
    juce::MemoryBlock bytes;
    p.getTake()->file.loadFileAsData (bytes);
    bytes.setSize (bytes.getSize() / 2);
    p.getTake()->file.replaceWithData (bytes.getData(), bytes.getSize());
    Head h2;
    Proc q;
    setup (q, h2);
    restore (q, saved);
    CHECK (settle (q, 5000));
    if (q.getTake() == nullptr) return;
    CHECK_MSG (q.getTake()->audio.size() == whole.size() && maxDiff (q.getTake()->audio, whole, 0, whole.size()) < 1e-5,
               "%d samples of %d, off by %.2f, no warning: '%s'", (int) q.getTake()->audio.size(), (int) whole.size(), maxDiff (q.getTake()->audio, whole, 0, whole.size()), q.getWarning().toRawUTF8());
}

TEST ("3: damaged file with a copy inside: the damaged one stays, the next save names the new one, and opening again adds no files")
{
    Folder folder ("3 beside");
    Head h;
    Proc p;
    setup (p, h);
    p.loadAudioFile (wavOf (stereoVoice (1.5), "3 beside.wav"));
    CHECK (settle (p) && shiftAll (p, 2.0) && settle (p));
    p.setKeepAudioInProject (true);
    const auto saved = treeOf (p);
    const auto file = p.getTake()->file;
    file.replaceWithText ("x");
    juce::ValueTree next;
    for (int k = 0; k < 4; ++k)
    {
        Head h2;
        Proc q;
        setup (q, h2);
        restore (q, saved);
        CHECK (settle (q));
        CHECK (file.loadFileAsString() == "x" && q.getTake()->file != file && q.getTake()->file.existsAsFile());
        CHECK (q.getNotes() == p.getNotes() && heardError (q, h2) < 1e-6 && q.getTake()->analysisId == p.getTake()->analysisId);
        next = treeOf (q);
        CHECK (next["takeFile"].toString() == q.getTake()->file.getFullPathName() && next.hasProperty ("audio"));
    }
    Head h3;
    Proc r;
    setup (r, h3);
    restore (r, next);
    CHECK (settle (r) && r.getTake()->file.getFullPathName() == next["takeFile"].toString());
    const int files = TakeEngine::takesFolder().getNumberOfChildFiles (juce::File::findFiles, "*.wav");
    CHECK_MSG (files <= 2, "%d WAV files after opening one project 4 times without saving it", files);
}

TEST ("3: embedded limits: silence, over full scale, NaN and infinite gain, a length that lies in both places")
{
    double rate = 0.0;
    EmbeddedTake e;
    AudioFiles::encodeFlac ({ std::vector<float> (60 * 44100, 0.0f), std::vector<float> (60 * 44100, 0.0f) }, sr, e);
    CHECK_MSG (AudioFiles::decodeFlac (e, rate).size() == 60 * 44100, "a silent minute is refused (%d bytes)", (int) e.audio.getSize());
    auto loud = stereoVoice (1.0);
    for (auto& v : loud.left) v *= 300.0f;
    AudioFiles::encodeFlac (loud, sr, e);
    auto back = AudioFiles::decodeFlac (e, rate);
    CHECK (back.isStereo() && maxDiff (back.left, loud.left, 0, loud.size()) < 1e-3);
    for (const double g : { std::nan (""), (double) INFINITY, -5.0, 0.0, 1e30 })
    {
        e.gain = g;
        for (const float v : AudioFiles::decodeFlac (e, rate).left) if (! (std::abs (v) <= 1.01f)) { CHECK (false); break; }
    }
    e.length = 60000000;
    auto* d = static_cast<uint8_t*> (e.audio.getData());
    for (int i = 0; i < 4; ++i) d[22 + i] = (uint8_t) (e.length >> (24 - 8 * i));
    const auto out = AudioFiles::decodeFlac (e, rate);
    CHECK_MSG (out.size() <= e.audio.getSize() * 1000, "%d samples from %d bytes", (int) out.size(), (int) e.audio.getSize());
}

TEST ("3: writeWav: every length and format is accepted, and replaces an existing file whole")
{
    const auto f = scratch().getChildFile ("3 lengths.wav");
    for (const int n : { 1, 2, 3, 5, 4095, 4096, 65536, 65537 })
        for (const int bits : { 16, 24, 32 })
            for (const bool stereo : { false, true })
            {
                std::vector<float> x ((size_t) n, 0.25f);
                CHECK (AudioFiles::writeWav (f, { x, stereo ? std::vector<float> ((size_t) n, 0.5f) : std::vector<float>() }, sr, bits).isEmpty());
                double rate = 0.0;
                const auto y = AudioFiles::read (f, rate);
                CHECK (y.left == x && y.isStereo() == stereo);
            }
}

TEST ("3: locate after the source was switched: notes are detected for that source, not left from the other")
{
    Folder folder ("3 locate");
    Head h;
    Proc p;
    setup (p, h);
    p.loadAudioFile (wavOf ({ voice (1.0), {} }, "3 locate.wav")); // 220 Hz: nothing a whistle detector finds
    CHECK (settle (p) && p.getNotes().size() == 1);
    const auto saved = treeOf (p);
    const auto moved = scratch().getChildFile ("3 located.wav");
    CHECK (p.getTake()->file.moveFileTo (moved));
    Head h2;
    Proc q, fresh;
    setup (q, h2);
    restore (q, saved);
    for (int i = 0; i < 300 && ! q.isRecordingMissing(); ++i) pump (10);
    q.setSoundSource (SoundSource::whistle);
    pump (100);
    CHECK (q.locateRecording (moved) && settle (q));
    setup (fresh, h);
    fresh.setSoundSource (SoundSource::whistle);
    fresh.loadAudioFile (moved);
    CHECK (settle (fresh));
    CHECK_MSG (q.getNotes().size() == fresh.getNotes().size() && (q.getNotes().empty() || q.getNotes()[0].originalPitch == fresh.getNotes()[0].originalPitch),
               "%d notes from the voice analysis on a whistle take (detection gives %d)", (int) q.getNotes().size(), (int) fresh.getNotes().size());
}

TEST ("3: strips equal the whole view at every zoom, shaped, plain, retimed, off grid")
{
    Folder folder ("3 strips");
    Head h;
    Proc p;
    setup (p, h);
    p.loadAudioFile (wavOf ({ song (40.0), {} }, "3 strips.wav"));
    CHECK (settle (p));
    p.applyEdit ([] (NoteList& n)
    {
        for (size_t i = 0; i < n.size(); ++i)
        {
            n[i].muted = i % 5 == 2; n[i].pitchShift = (double) (i % 3);
            if (i % 4 == 1) { n[i].outStart = n[i].start; n[i].outEnd = n[i].start + (n[i].end - n[i].start) * 2 / 3; }
        }
        return true;
    });
    CHECK (settle (p));
    std::mt19937 rng (8);
    for (const bool wave : { true, false })
    {
        NoteEditor v (p);
        v.setSize (900, 460);
        v.setWaveformShown (wave);
        v.zoomTime (1e-6);
        for (int z = 0; z < 24; ++z)
        {
            if (z == 12) v.keyPressed (juce::KeyPress ('A', juce::ModifierKeys::commandModifier, 0));
            auto image = v.createComponentSnapshot (v.getLocalBounds(), true, 1.0f);
            const auto whole = image.createCopy();
            for (int k = 0; k < 25; ++k)
            {
                juce::Graphics g (image);
                g.reduceClipRegion (60 + (int) (rng() % 830), 0, 17, 460);
                v.paint (g);
            }
            const int off = differing (image, whole, 0.03f);
            CHECK_MSG (off < 20, "%s, zoom step %d: %d pixels differ", wave ? "shaped" : "plain", z, off);
            v.zoomTime (1.43);
        }
    }
}

TEST ("3: keys typed in a slider's box never reach the notes")
{
    Folder folder ("3 keys");
    Head h;
    Proc p;
    setup (p, h);
    p.loadAudioFile (wavOf ({ voice (1.0, 226.0), {} }, "3 keys.wav"));
    CHECK (settle (p));
    std::unique_ptr<juce::AudioProcessorEditor> e (p.createEditor());
    auto* slider = find<juce::Slider> (*e, [] (juce::Slider&) { return true; });
    auto* label = find<juce::Label> (*slider, [] (juce::Label&) { return true; });
    using K = juce::KeyPress;
    const auto cmd = juce::ModifierKeys::commandModifier, shift = juce::ModifierKeys::shiftModifier;
    juce::StringArray leaked;
    for (const auto& [name, key] : { std::pair { "Delete", K (K::deleteKey) }, { "Backspace", K (K::backspaceKey) }, { "space", K (K::spaceKey, 0, ' ') },
                                     { "Cmd+Z", K ('z', cmd, 0) }, { "Shift+Cmd+Z", K ('z', cmd | shift, 0) }, { "Cmd+A", K ('a', cmd, 0) } })
    {
        shiftAll (p, 0.0);
        shiftAll (p, 1.0);
        shiftAll (p, 2.0);
        if (juce::String (name).startsWith ("Shift")) p.undo();
        roll (*e)->keyPressed (K ('A', cmd, 0));
        if (juce::String (name) == "Cmd+A") roll (*e)->refresh();
        label->showEditor();
        auto* box = label->getCurrentTextEditor();
        CHECK (box != nullptr);
        if (box == nullptr) return;
        const auto before = p.getNotes();
        for (int times = 0; times < 6; ++times) // past the end of the text too
            for (juce::Component* c = box; c != nullptr; c = c->getParentComponent())
                if (c->keyPressed (key)) break; // as ComponentPeer::handleKeyPress passes it up
        if (p.getNotes() != before || p.isPreviewPlaying()) leaked.add (name);
        p.setPreviewPlaying (false);
        label->hideEditor (true);
        for (auto& n : p.getNotes()) if (n.muted) { p.undo(); break; }
    }
    CHECK_MSG (leaked.isEmpty(), "%s in the Strength box changed the notes", leaked.joinIntoString (", ").toRawUTF8());
}

TEST ("3: a replaced take is let go of")
{
    Folder folder ("3 held");
    Head h;
    Proc p;
    setup (p, h);
    p.loadAudioFile (wavOf ({ voice (1.0), {} }, "3 held a.wav"));
    CHECK (settle (p));
    NoteEditor v (p);
    v.setSize (900, 400);
    v.refresh();
    const std::weak_ptr<const TakeData> first = p.getTake()->weak_from_this();
    p.loadAudioFile (wavOf ({ voice (1.1), {} }, "3 held b.wav"));
    for (int i = 0; i < 300 && p.getTake() == first.lock().get(); ++i) pump (10);
    CHECK (settle (p));
    v.updatePlayhead();
    CHECK_MSG (first.expired(), "%d still hold it", (int) first.use_count());
}

TEST ("3: a sample rate change in the middle of a recording, at a realistic pace")
{
    Folder folder ("3 mid recording");
    Head h;
    Proc p;
    setup (p, h);
    p.setTransferArmed (true);
    juce::MidiBuffer midi;
    auto record = [&] (double rate, int64_t from, int blocks)
    {
        for (int k = 0; k < blocks; ++k)
        {
            juce::AudioBuffer<float> b (2, 512);
            for (int i = 0; i < 512; ++i)
                for (int ch = 0; ch < 2; ++ch) b.setSample (ch, i, 0.5f * (float) std::sin (2 * M_PI * 220.0 * (double) (from + k * 512 + i) / rate));
            h.playing = true;
            h.pos = from + k * 512;
            p.processBlock (b, midi);
            pump (5);
        }
    };
    record (sr, 0, 172);
    prepare (p, 88200.0);
    record (88200.0, 172 * 512, 344);
    h.playing = false;
    juce::AudioBuffer<float> b (2, 512);
    b.clear();
    p.processBlock (b, midi);
    CHECK (settle (p));
    for (const auto& n : p.getNotes())
        CHECK_MSG (std::abs (n.originalPitch - 57.0) < 0.5, "a 220 Hz input became a note at %.2f (57 is right)", n.originalPitch);
}

TEST ("3: picture of quiet and loud notes")
{
    const auto* dir = std::getenv ("CANTOR_UI_SNAPSHOTS");
    if (dir == nullptr) return;
    Folder folder ("3 picture");
    Head h;
    Proc p;
    setup (p, h);
    p.loadAudioFile (wavOf ({ song (6.0), {} }, "3 picture.wav"));
    CHECK (settle (p));
    std::unique_ptr<juce::AudioProcessorEditor> e (p.createEditor());
    button (*e, "Fit")->onClick();
    const auto f = juce::File (dir).getChildFile ("qa3.png");
    f.deleteFile();
    juce::FileOutputStream out (f);
    juce::PNGImageFormat().writeImageToStream (e->createComponentSnapshot (e->getLocalBounds()), out);
}

int main (int argc, char** argv)
{
    auto& all = cantor_test::registry();
    all.erase (all.begin(), all.begin() + (ptrdiff_t) firstCase);
    return qa_audit2_main (argc, argv);
}
