// Third QA pass: what the round-2 fixes changed. Uses qa_audit2's helpers.
// QA_FILES=<folder>: every WAV/AIFF in it must be read as whole.
#define main qa_audit2_main
#include "qa_audit2.cpp"
#undef main
#line 20005 "qa_audit4.cpp"

static const size_t firstCase = cantor_test::registry().size(); // qa_audit2's own cases come before ours

namespace
{
void prepare (Proc& p, double rate) { p.setRateAndBufferSizeDetails (rate, 512); p.prepareToPlay (rate, 512); }
/** Records a 220 Hz tone; `from` in samples at `rate`. */
void record (Proc& p, Head& h, double rate, int64_t from, int blocks, bool pumping = true)
{
    juce::MidiBuffer midi;
    for (int k = 0; k < blocks; ++k)
    {
        juce::AudioBuffer<float> b (2, 512);
        for (int i = 0; i < 512; ++i)
            for (int ch = 0; ch < 2; ++ch) b.setSample (ch, i, 0.5f * (float) std::sin (2 * M_PI * 220.0 * (double) (from + k * 512 + i) / rate));
        h.playing = true;
        h.pos = from + k * 512;
        p.processBlock (b, midi);
        if (pumping) pump (3); else juce::Thread::sleep (2);
    }
}
void stopHost (Proc& p, Head& h)
{
    juce::MidiBuffer midi;
    juce::AudioBuffer<float> b (2, 512);
    b.clear();
    h.playing = false;
    p.processBlock (b, midi);
}
void checkTone (const TakeData* t, int64_t start, double seconds, double rate, const char* what)
{
    CHECK_MSG (t != nullptr, "%s: no take", what);
    if (t == nullptr) return;
    double worst = 0.0;
    for (size_t i = 200; i + 200 < t->audio.size(); ++i)
        worst = std::max (worst, std::abs (t->audio[i] - 0.5 * std::sin (2 * M_PI * 220.0 * (double) (t->timelineStart + (int64_t) i) / rate)));
    CHECK_MSG (t->sampleRate == rate && std::abs (t->timelineStart - start) <= 1 && std::abs ((double) t->audio.size() / rate - seconds) < 0.001 && worst < 0.001,
               "%s: %.0f Hz, start %lld (want %lld), %.3f s (want %.3f), off by %.4f", what, t->sampleRate, (long long) t->timelineStart, (long long) start,
               (double) t->audio.size() / rate, seconds, worst);
}
}

TEST ("4: a rate change ends the recording: whole, in place, in tune; worker idle or busy, on or off the message thread")
{
    for (const bool busy : { false, true })
        for (const bool offThread : { false, true })
        {
            Folder folder (juce::String ("4 rate ") + (busy ? "b" : "i") + (offThread ? "o" : "m"));
            Head h;
            Proc p;
            setup (p, h);
            if (busy)
            {
                const auto one = voice (5.0);
                std::vector<float> x;
                for (int i = 0; i < 60; ++i) x.insert (x.end(), one.begin(), one.end());
                p.loadAudioFile (wavOf ({ x, {} }, "4 busy.wav"));
                pump (60);
            }
            const auto* before = p.getTake();
            p.setTransferArmed (true);
            record (p, h, sr, 44100, 150, ! busy);
            const auto t0 = std::chrono::steady_clock::now();
            if (offThread) std::thread ([&] { prepare (p, 48000.0); }).join(); else prepare (p, 48000.0);
            const double ms = std::chrono::duration<double, std::milli> (std::chrono::steady_clock::now() - t0).count();
            CHECK_MSG (ms < 300.0 || cantor_test::sanitized, "prepareToPlay took %.0f ms", ms);
            CHECK (! p.isCapturing() && ! p.isTransferArmed());
            record (p, h, 48000.0, 48000 * 4, 20);
            for (int i = 0; i < 3000 && (p.getTake() == before || p.isEngineBusy()); ++i) pump (10);
            CHECK (settle (p));
            checkTone (p.getTake(), 48000, 150 * 512 / sr, 48000.0, busy ? "busy" : "idle");
        }
}

TEST ("4: armed but not recording: a rate change keeps it armed and records at the new rate")
{
    Folder folder ("4 armed");
    Head h;
    Proc p;
    setup (p, h);
    p.setTransferArmed (true);
    pump (50);
    prepare (p, 96000.0);
    pump (50);
    CHECK (p.isTransferArmed() && ! p.isCapturing());
    record (p, h, 96000.0, 9600, 300);
    LiveCapture live;
    CHECK (p.updateLiveCapture (live));
    float midi = 0.0f;
    for (const float f : live.finalFrames) midi = std::max (midi, f);
    CHECK_MSG (live.sampleRate == 96000.0 && std::abs (midi - 57.0f) < 0.5f, "live view at %.0f Hz shows %.2f", live.sampleRate, midi);
    stopHost (p, h);
    CHECK (settle (p));
    checkTone (p.getTake(), 9600, 300 * 512 / 96000.0, 96000.0, "armed");
}

TEST ("4: a re-prepare at the same rate in the middle of a recording loses nothing")
{
    Folder folder ("4 same");
    Head h;
    Proc p;
    setup (p, h);
    p.setTransferArmed (true);
    for (int k = 0; k < 10; ++k)
    {
        record (p, h, sr, k * 20 * 512, 20);
        prepare (p, sr);
        CHECK (p.isCapturing());
    }
    stopHost (p, h);
    CHECK (settle (p));
    checkTone (p.getTake(), 0, 200 * 512 / sr, sr, "same rate");
}

TEST ("4: recordings set aside or orphaned while the worker is busy are saved at the rate each was made at")
{
    Folder folder ("4 aside");
    Head h;
    Proc p;
    setup (p, h);
    const auto one = voice (5.0);
    std::vector<float> x;
    for (int i = 0; i < 60; ++i) x.insert (x.end(), one.begin(), one.end());
    p.loadAudioFile (wavOf ({ x, {} }, "4 aside.wav"));
    pump (60);
    const double rates[] = { sr, 48000.0, 96000.0, 48000.0 };
    for (int k = 0; k < 4; ++k)
    {
        if (k > 0) prepare (p, rates[k]); // ends the one before
        p.setTransferArmed (true);
        record (p, h, rates[k], 0, 60 + 10 * k, false);
    }
    stopHost (p, h);
    pump (100);
    for (int i = 0; i < 6000 && (p.isEngineBusy() || p.getTake() == nullptr || p.getTake()->audio.size() > 200000); ++i) pump (10);
    CHECK (settle (p));
    checkTone (p.getTake(), 0, 90 * 512 / 48000.0, 48000.0, "last");
    juce::StringArray got;
    for (const auto& f : TakeEngine::takesFolder().findChildFiles (juce::File::findFiles, false, "*.wav"))
    {
        double rate = 0.0;
        const auto a = AudioFiles::read (f, rate);
        if (a.size() > 1000000) continue; // the loaded file
        double worst = 0.0;
        for (size_t i = 200; i + 200 < a.size(); ++i) worst = std::max (worst, std::abs (a.left[i] - 0.5 * std::sin (2 * M_PI * 220.0 * (double) i / rate)));
        CHECK_MSG (worst < 0.001, "%d samples at %.0f Hz: off by %.3f", (int) a.size(), rate, worst);
        got.add (juce::String (juce::roundToInt (rate)) + ":" + juce::String (juce::roundToInt ((double) a.size() / 512.0)));
    }
    got.sort (false);
    CHECK_MSG (got.size() == 4, "on disk: %s", got.joinIntoString (" ").toRawUTF8());
}

TEST ("4: good files are never called cut off; short ones always are")
{
    const auto v = stereoVoice (0.5);
    double rate = 0.0;
    bool cut = false;
    for (const int bits : { 8, 16, 24, 32 })
        for (const bool stereo : { false, true })
        {
            const auto f = wavOf (v, "4 plain.wav");
            CHECK (AudioFiles::writeWav (f, stereo ? v : ChannelPair { v.left, {} }, sr, bits).isEmpty());
            CHECK (AudioFiles::read (f, rate, &cut).size() == v.size() && ! cut);
            juce::MemoryBlock whole;
            f.loadFileAsData (whole);
            for (const double part : { 0.05, 0.5, 0.9, 0.99 })
            {
                f.replaceWithData (whole.getData(), (size_t) ((double) whole.getSize() * part));
                const auto a = AudioFiles::read (f, rate, &cut);
                CHECK_MSG (cut || a.empty(), "%d bits, %.0f %% of the file: not noticed", bits, part * 100);
                for (const float s : a.left) if (! (std::abs (s) < 1.01f)) { CHECK (false); break; }
            }
        }
    // Chunks before and after the audio, and odd-sized audio with its pad byte.
    for (const int junk : { 0, 28, 4096, 100000 })
        for (const int samples : { 1, 3, 1001 })
        {
            juce::MemoryOutputStream d;
            auto chunk = [&] (const char* id, int size) { d.write (id, 4); d.writeInt (size); };
            d.write ("RIFF", 4); d.writeInt (36 + 8 + junk + samples + (samples & 1) + 8 + 10); d.write ("WAVE", 4);
            chunk ("fmt ", 16); d.writeShort (1); d.writeShort (1); d.writeInt (44100); d.writeInt (44100); d.writeShort (1); d.writeShort (8);
            if (junk > 0) { chunk ("JUNK", junk); d.writeRepeatedByte (0, (size_t) junk); } // (JUCE itself stops at an empty unknown chunk)
            chunk ("data", samples); d.writeRepeatedByte (200, (size_t) (samples + (samples & 1)));
            chunk ("LIST", 10); d.writeRepeatedByte (0, 10);
            const auto f = scratch().getChildFile ("4 chunks.wav");
            f.replaceWithData (d.getData(), d.getDataSize());
            CHECK_MSG ((int) AudioFiles::read (f, rate, &cut).size() == samples && ! cut, "junk %d, %d samples", junk, samples);
        }
    if (const auto* dir = std::getenv ("QA_FILES"))
    {
        int files = 0, unread = 0;
        for (const auto& f : juce::File (dir).findChildFiles (juce::File::findFiles, true, "*.wav;*.aif;*.aiff;*.aifc"))
        {
            if (f.getSize() > 60000000) continue;
            const auto a = AudioFiles::read (f, rate, &cut);
            ++files;
            unread += a.empty();
            CHECK_MSG (! cut, "called cut off: %s", f.getFileName().toRawUTF8());
        }
        std::printf ("    %d files, %d unreadable\n", files, unread);
    }
}

TEST ("4: cut-off file without a copy: the warning shows, and goes with the next take")
{
    Folder folder ("4 warn");
    Head h;
    Proc p;
    setup (p, h);
    p.loadAudioFile (wavOf (stereoVoice (1.0), "4 warn.wav"));
    CHECK (settle (p) && p.getWarning().isEmpty());
    const auto saved = treeOf (p);
    const auto file = p.getTake()->file;
    juce::MemoryBlock whole;
    file.loadFileAsData (whole);
    file.replaceWithData (whole.getData(), whole.getSize() / 2);
    Head h2;
    Proc q;
    setup (q, h2);
    restore (q, saved);
    CHECK (settle (q));
    CHECK_MSG (q.getWarning().contains ("cut off"), "warning: '%s'", q.getWarning().toRawUTF8());
    prepare (q, 48000.0);
    CHECK (settle (q) && q.getWarning().contains ("cut off"));
    q.loadAudioFile (wavOf ({ voice (0.5), {} }, "4 good.wav"));
    pump (100);
    CHECK (settle (q) && q.getWarning().isEmpty());
}

TEST ("4: source switched there and back while the recording is missing keeps the project's edits")
{
    Folder folder ("4 pending");
    Head h;
    Proc p;
    setup (p, h);
    p.loadAudioFile (wavOf ({ voice (1.0), {} }, "4 pending.wav"));
    CHECK (settle (p) && shiftAll (p, 3.0) && settle (p));
    const auto saved = treeOf (p);
    p.getTake()->file.deleteFile();
    Head h2;
    Proc q;
    setup (q, h2);
    restore (q, saved);
    for (int i = 0; i < 300 && ! q.isRecordingMissing(); ++i) pump (10);
    q.setSoundSource (SoundSource::whistle);
    q.setSoundSource (SoundSource::voice);
    CHECK_MSG (treeOf (q).getChildWithName ("Notes").getNumChildren() == 1, "saving now writes a project without its notes");
}

int main (int argc, char** argv)
{
    auto& all = cantor_test::registry();
    all.erase (all.begin(), all.begin() + (ptrdiff_t) firstCase);
    return qa_audit2_main (argc, argv);
}
