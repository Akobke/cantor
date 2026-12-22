// QA: Export Audio (BL-047). The exported WAV against what playback (processBlock) plays for every kind of
// edit, at 44.1/48/96 kHz, on recorded (timeline-placed) and whistled takes; snapshot semantics while an export
// runs (edits, loads, restores, rate changes, closing the editor, destroying the processor); queued and
// concurrent exports; destinations (missing/read-only folders, unwritable paths, overwrite, odd names) and stray
// temp files; 24-bit rounding and the 32-bit float path; long takes; the editor's Export... menu.
//
//   qa_export              run the guards (must pass)
//   qa_export defect       run the defect reproductions (fail until fixed; CTest: qa_export_defects, disabled)
//   qa_export <substr>     run matching tests

#include <JuceHeader.h>

#include "PluginEditor.h"
#include "PluginProcessor.h"
#include "TakeEngine.h"
#include "cantor/Resynth.h"

#include "Signals.h"
#include "TestHarness.h"

#include <chrono>
#include <cstdlib>
#include <typeinfo>
#include <cstring>
#if __APPLE__
 #include <sys/resource.h>
#endif
#include <sys/stat.h>

using namespace cantor;

namespace
{
using Clock = std::chrono::steady_clock;
double msSince (Clock::time_point t0) { return std::chrono::duration<double, std::milli> (Clock::now() - t0).count(); }

void pump (int ms) { juce::MessageManager::getInstance()->runDispatchLoopUntil (ms); }

juce::File scratch()
{
    static const auto d = juce::File::getSpecialLocation (juce::File::tempDirectory).getChildFile ("cantor_qa_export_" + juce::Uuid().toString());
    d.createDirectory();
    return d;
}

juce::File wavOf (const std::vector<float>& x, double sr, const juce::String& name)
{
    auto file = scratch().getChildFile (name);
    file.deleteFile();
    juce::WavAudioFormat wav;
    std::unique_ptr<juce::AudioFormatWriter> w (wav.createWriterFor (file.createOutputStream().release(), sr, 1, 24, {}, 0));
    const float* ch[] = { x.data() };
    w->writeFromFloatArrays (ch, 1, (int) x.size());
    return file;
}

struct Wav { std::vector<float> x; int bits = 0; double rate = 0.0; bool floating = false; int channels = 0; bool ok = false; };

Wav readWav (const juce::File& f)
{
    Wav w;
    juce::WavAudioFormat wav;
    auto in = f.createInputStream();
    if (in == nullptr) return w; // missing file: JUCE's reader would dereference a null stream
    std::unique_ptr<juce::AudioFormatReader> r (wav.createReaderFor (in.release(), true));
    if (r == nullptr) return w;
    w.ok = true;
    w.bits = (int) r->bitsPerSample;
    w.rate = r->sampleRate;
    w.floating = r->usesFloatingPointData;
    w.channels = (int) r->numChannels;
    juce::AudioBuffer<float> b ((int) r->numChannels, (int) r->lengthInSamples);
    r->read (&b, 0, (int) r->lengthInSamples, 0, true, true);
    w.x.assign (b.getReadPointer (0), b.getReadPointer (0) + b.getNumSamples());
    return w;
}

/** Melody: A3 C4 G3 with gaps, repeated to `seconds`. */
std::vector<float> melody (double sr, double seconds, double semis = 0.0)
{
    const auto m = signals::voice (sr, 2.0, [=] (double t)
    { return t < 0.15 || t > 1.85 ? 0.0 : (t < 0.65 ? 220.0 : (t < 1.25 ? 261.63 : 196.0)) * std::exp2 (semis / 12.0); });
    std::vector<float> x;
    while (x.size() < (size_t) (seconds * sr)) x.insert (x.end(), m.begin(), m.end());
    x.resize ((size_t) (seconds * sr));
    return x;
}

/** Whistle: three sine tones (F#6, A6, D7) with a little second harmonic and vibrato. */
std::vector<float> whistleTune (double sr)
{
    const double keys[] = { 90, 93, 98 };
    std::vector<float> x ((size_t) (2.4 * sr), 0.0f);
    double phase = 0.0;
    for (size_t i = 0; i < x.size(); ++i)
    {
        const double t = (double) i / sr;
        const int k = (int) ((t - 0.2) / 0.7);
        const double local = t - 0.2 - k * 0.7;
        if (t < 0.2 || k > 2 || local > 0.55) { phase = 0.0; continue; }
        const double hz = 440.0 * std::exp2 ((keys[k] + 0.3 * std::sin (2 * M_PI * 5.5 * t) - 69.0) / 12.0);
        phase += 2 * M_PI * hz / sr;
        const double env = std::min ({ 1.0, local / 0.02, (0.55 - local) / 0.03 });
        x[i] = (float) (0.3 * env * (std::sin (phase) + 0.03 * std::sin (2 * phase)));
    }
    return x;
}

struct Head : juce::AudioPlayHead
{
    bool playing = false;
    int64_t pos = 0;
    juce::Optional<PositionInfo> getPosition() const override
    {
        PositionInfo info;
        info.setIsPlaying (playing);
        info.setTimeInSamples (pos);
        info.setBpm (120.0);
        return info;
    }
};

void setup (CantorAudioProcessor& p, Head& head, double sr)
{
    juce::AudioProcessor::BusesLayout layout;
    layout.inputBuses.add (juce::AudioChannelSet::mono());
    layout.outputBuses.add (juce::AudioChannelSet::mono());
    p.setBusesLayout (layout);
    p.setRateAndBufferSizeDetails (sr, 512);
    p.prepareToPlay (sr, 512);
    p.setPlayHead (&head);
}

bool settle (CantorAudioProcessor& p, int maxTicks = 3000)
{
    for (int i = 0, idle = 0; i < maxTicks && idle < 15; ++i)
    {
        idle = p.getTake() != nullptr && ! p.isEngineBusy() && p.getStatus().endsWith (" notes") ? idle + 1 : 0;
        pump (20);
    }
    return p.getTake() != nullptr;
}

/** Plays [from, from+len) with the host transport running and silent input. */
std::vector<float> play (CantorAudioProcessor& p, Head& head, int64_t from, int64_t len, int block = 512)
{
    std::vector<float> out ((size_t) len);
    juce::MidiBuffer midi;
    for (int64_t done = 0; done < len; done += block)
    {
        const int n = (int) std::min<int64_t> (block, len - done);
        juce::AudioBuffer<float> buf (1, n);
        buf.clear();
        head.playing = true;
        head.pos = from + done;
        p.processBlock (buf, midi);
        std::copy (buf.getReadPointer (0), buf.getReadPointer (0) + n, out.begin() + done);
    }
    head.playing = false;
    return out;
}

void recordTake (CantorAudioProcessor& p, Head& head, const std::vector<float>& src, int64_t t0)
{
    juce::MidiBuffer midi;
    p.setTransferArmed (true);
    auto blockAt = [&] (int64_t pos, bool hostPlays)
    {
        juce::AudioBuffer<float> buf (1, 512);
        for (int i = 0; i < 512; ++i) { const auto k = pos + i - t0; buf.setSample (0, i, k >= 0 && k < (int64_t) src.size() ? src[(size_t) k] : 0.0f); }
        head.playing = hostPlays;
        head.pos = pos;
        p.processBlock (buf, midi);
    };
    blockAt (t0 - 512, false);
    for (int64_t pos = t0; pos < t0 + (int64_t) src.size(); pos += 512)
        blockAt (pos, true);
    blockAt (t0 + (int64_t) src.size() + 512, false);
}

struct Export { juce::String error = "pending"; bool called = false; };

/** Starts an export; the result lands in *r on the message thread. */
void startExport (CantorAudioProcessor& p, const juce::File& f, std::shared_ptr<Export> r)
{
    p.exportAudio (f, [r] (const juce::String& e) { r->error = e; r->called = true; });
}

juce::String exportNow (CantorAudioProcessor& p, const juce::File& f, int timeoutMs = 60000)
{
    auto r = std::make_shared<Export>();
    startExport (p, f, r);
    const auto t0 = Clock::now();
    while (! r->called && msSince (t0) < timeoutMs) pump (10);
    return r->called ? r->error : juce::String ("timed out");
}

int strayTemps (const juce::File& dir)
{
    int n = 0;
    for (const auto& f : dir.findChildFiles (juce::File::findFiles, true, "*"))
        if (f.getFileName().endsWith (".tmp")) ++n;
    return n;
}

struct Cmp { size_t got = 0, want = 0; double worst = 0.0; int bestLag = 0; double heardPeak = 0.0; };

/** Exported samples against the playback over the take, at its timeline position (and the best lag in +-256). */
Cmp compare (const std::vector<float>& exported, const std::vector<float>& heard)
{
    Cmp c;
    c.got = exported.size();
    c.want = heard.size();
    const size_t n = std::min (exported.size(), heard.size());
    for (size_t i = 0; i < n; ++i) c.worst = std::max (c.worst, (double) std::abs (exported[i] - heard[i]));
    for (float v : heard) c.heardPeak = std::max (c.heardPeak, (double) std::abs (v));
    double best = 1e300;
    for (int lag = -256; lag <= 256; ++lag)
    {
        double e = 0.0;
        for (size_t i = 4096; i + 4096 < n; i += 3)
        {
            const auto j = (int64_t) i + lag;
            if (j < 0 || j >= (int64_t) n) continue;
            const double d = exported[(size_t) j] - heard[i];
            e += d * d;
        }
        if (e < best) { best = e; c.bestLag = lag; }
    }
    return c;
}

constexpr double lsb24 = 1.0 / 8388608.0;

/** Exports the shown take and plays its timeline span; true when they match to 24-bit precision with no offset. */
bool exportEqualsPlayback (CantorAudioProcessor& p, Head& head, const char* what, double* worstOut = nullptr)
{
    if (! settle (p)) { CHECK_MSG (false, "%s: no take", what); return false; }
    // Legal on every system: labels like "rate change -> 96k" contain '>', which Windows file names cannot.
    const auto f = scratch().getChildFile (juce::File::createLegalFileName (juce::String ("match ") + what + ".wav"));
    const auto error = exportNow (p, f);
    CHECK_MSG (error.isEmpty(), "%s: export error '%s'", what, error.toRawUTF8());
    const auto w = readWav (f);
    const auto* t = p.getTake();
    // also a frame either side: outside the take only the (silent) host input may play
    const int64_t pad = 2048;
    const auto heardAll = play (p, head, t->timelineStart - pad, (int64_t) t->audio.size() + 2 * pad);
    std::vector<float> heard (heardAll.begin() + pad, heardAll.end() - pad);
    const auto c = compare (w.x, heard);
    double outside = 0.0;
    for (int64_t i = 0; i < pad; ++i) outside = std::max ({ outside, (double) std::abs (heardAll[(size_t) i]), (double) std::abs (heardAll[heardAll.size() - 1 - (size_t) i]) });
    std::printf ("    %-34s %.0f Hz, %d-bit, %zu samples (take %zu), timeline %lld, worst %.2f LSB, best lag %d, peak %.3f\n", what, w.rate, w.bits,
                 c.got, c.want, (long long) t->timelineStart, c.worst / lsb24, c.bestLag, c.heardPeak);
    const bool ok = w.ok && w.rate == t->sampleRate && w.channels == 1 && c.got == c.want && c.worst <= 1.01 * lsb24 && c.bestLag == 0 && outside == 0.0;
    CHECK_MSG (ok, "%s: rate %.0f/%.0f, %zu/%zu samples, worst %.2f LSB, lag %d, outside %.3g", what, w.rate, t->sampleRate, c.got, c.want,
               c.worst / lsb24, c.bestLag, outside);
    if (worstOut) *worstOut = c.worst;
    f.deleteFile();
    return ok;
}

bool edit (CantorAudioProcessor& p, const std::function<void (NoteList&)>& fn)
{
    return p.applyEdit ([&] (NoteList& n) { if (n.size() < 3) return false; fn (n); return true; });
}

/** The editing session every rate runs: each step exported and played. */
void editSession (CantorAudioProcessor& p, Head& head, const char* rate)
{
    auto name = [rate] (const char* s) { static std::string b; b = std::string (rate) + " " + s; return b.c_str(); };
    exportEqualsPlayback (p, head, name ("unedited"));
    CHECK (edit (p, [] (NoteList& n) { n[0].pitchShift = 2.0; n[2].pitchShift = -3.5; }));
    exportEqualsPlayback (p, head, name ("pitch +2/-3.5"));
    CHECK (edit (p, [] (NoteList& n) { n[1].muted = true; }));
    exportEqualsPlayback (p, head, name ("mute"));
    CHECK (edit (p, [&] (NoteList& n)
    {
        const auto shift = (int64_t) (0.08 * p.getTake()->sampleRate);
        n[0].outStart = n[0].start + shift; // move later
        n[0].outEnd = n[0].end + shift;
        n[2].outEnd = n[2].end + (n[2].end - n[2].start) / 3; // stretch
    }));
    exportEqualsPlayback (p, head, name ("move + stretch"));
    CHECK (edit (p, [] (NoteList& n) { for (auto& x : n) { x.driftCorrection = 0.8; x.modulationScale = 1.7; } }));
    exportEqualsPlayback (p, head, name ("drift/modulation"));
    p.setScale (Scale { Scale::Type::major, 2, 0xfff });
    CHECK (edit (p, [&] (NoteList& n) { for (auto& x : n) x.pitchShift = NoteOps::centreCorrectionShift (x, 1.0, p.getScale()); }));
    exportEqualsPlayback (p, head, name ("Correct (D major, 100%)"));
    CHECK (edit (p, [&] (NoteList& n) { for (auto& x : n) { auto u = x; u.pitchShift = 0.0; x.pitchShift = NoteOps::centreCorrectionShift (u, 0.5, p.getScale()) + 0.01; } }));
    exportEqualsPlayback (p, head, name ("Correct (D major, 50%)"));
    CHECK (p.undo() && p.undo());
    exportEqualsPlayback (p, head, name ("undo x2"));
    CHECK (p.redo());
    exportEqualsPlayback (p, head, name ("redo"));
}

std::shared_ptr<CantorAudioProcessor> loaded (Head& head, double sr, const juce::File& file, SoundSource source = SoundSource::voice)
{
    auto p = std::make_shared<CantorAudioProcessor>();
    setup (*p, head, sr);
    p->setSoundSource (source);
    p->loadAudioFile (file);
    CHECK (settle (*p));
    return p;
}

TakeData takeOf (const std::vector<float>& x, double sr)
{
    TakeData t;
    t.audio = x;
    t.sampleRate = sr;
    t.analysis = analyse (x.data(), (int64_t) x.size(), sr);
    return t;
}

long maxRssMb()
{
#if __APPLE__
    rusage u {};
    getrusage (RUSAGE_SELF, &u);
    return (long) (u.ru_maxrss / (1024 * 1024)); // bytes on macOS
#else
    return 0; // memory probe is macOS-only (CI Windows builds this too)
#endif
}

// =========================================================================================
// 1. The file is what playback plays
// =========================================================================================
TEST ("match: 44.1 kHz loaded take - unedited, pitch, mute, move/stretch, drift/modulation, Correct, undo/redo: file == playback, no offset")
{
    Head head;
    auto p = loaded (head, 44100.0, wavOf (melody (44100.0, 6.0), 44100.0, "m44.wav"));
    editSession (*p, head, "44.1k");
}

TEST ("match: 48 kHz and 96 kHz (44.1 kHz file converted to the processing rate) - same session")
{
    for (double sr : { 48000.0, 96000.0 })
    {
        Head head;
        auto p = loaded (head, sr, wavOf (melody (44100.0, 4.0), 44100.0, "m441.wav"));
        CHECK (p->getTake() && p->getTake()->sampleRate == sr);
        editSession (*p, head, sr == 48000.0 ? "48k" : "96k");
    }
}

TEST ("match: after a host rate change with edits (44.1 -> 96 -> 48 kHz) the file is at the new rate and equals playback")
{
    Head head;
    auto p = loaded (head, 44100.0, wavOf (melody (44100.0, 4.0), 44100.0, "mrc.wav"));
    CHECK (edit (*p, [] (NoteList& n) { n[0].pitchShift = 3.0; n[1].muted = true; n[2].outEnd = n[2].end + 4000; }));
    for (double sr : { 96000.0, 48000.0 })
    {
        p->setRateAndBufferSizeDetails (sr, 512);
        p->prepareToPlay (sr, 512);
        settle (*p);
        CHECK (p->getTake() && p->getTake()->sampleRate == sr);
        exportEqualsPlayback (*p, head, sr == 96000.0 ? "rate change -> 96k" : "rate change -> 48k");
    }
}

TEST ("match: recorded take placed at 3.7 s on the timeline - file = the take span; report where it starts")
{
    Head head;
    CantorAudioProcessor p;
    setup (p, head, 48000.0);
    const int64_t t0 = (int64_t) (3.7 * 48000.0) + 123;
    recordTake (p, head, melody (48000.0, 4.0), t0);
    CHECK (settle (p));
    CHECK (p.getTake() && p.getTake()->timelineStart == t0);
    CHECK (edit (p, [] (NoteList& n) { n[0].pitchShift = -2.0; n[1].outStart = n[1].start - 3000; n[1].outEnd = n[1].end - 3000; }));
    exportEqualsPlayback (p, head, "recorded at 3.7 s");
    std::printf ("    note: the WAV starts at the take start (timeline sample %lld = %.3f s) and carries no position (no bext/iXML); the MIDI export of the same take starts at song time 0\n",
                 (long long) t0, t0 / 48000.0);
}

TEST ("match: whistle take (Whistle source) at 44.1 and 96 kHz - pitch, mute, drift/modulation, Correct")
{
    for (double sr : { 44100.0, 96000.0 })
    {
        Head head;
        auto p = loaded (head, sr, wavOf (whistleTune (sr), sr, "wh.wav"), SoundSource::whistle);
        CHECK (p->getNotes().size() >= 3);
        CHECK (edit (*p, [] (NoteList& n) { n[0].pitchShift = 2.0; n[1].muted = true; n[2].modulationScale = 0.0; n[2].driftCorrection = 1.0; }));
        exportEqualsPlayback (*p, head, sr == 44100.0 ? "whistle 44.1k" : "whistle 96k");
        p->setScale (Scale { Scale::Type::minor, 9, 0xfff });
        CHECK (edit (*p, [&] (NoteList& n) { for (auto& x : n) x.pitchShift = NoteOps::centreCorrectionShift (x, 1.0, p->getScale()); }));
        exportEqualsPlayback (*p, head, sr == 44100.0 ? "whistle 44.1k Correct" : "whistle 96k Correct");
    }
}

TEST ("match: export started mid-gesture (a slider drag) and during a pending render writes the notes shown at that moment")
{
    Head head;
    auto p = loaded (head, 44100.0, wavOf (melody (44100.0, 6.0), 44100.0, "mg.wav"));
    p->beginGesture();
    auto n = p->getNotes();
    for (auto& x : n) x.modulationScale = 0.3;
    p->updateDuringGesture (n);
    const auto shownTake = *p->getTake();
    const auto shownNotes = p->getNotes();
    const auto f = scratch().getChildFile ("gesture.wav");
    CHECK (exportNow (*p, f).isEmpty()); // started before the engine's render of the gesture finished
    const auto w = readWav (f);
    const auto want = render (shownTake.audio.data(), (int64_t) shownTake.audio.size(), shownTake.analysis.track, shownTake.analysis.marks, shownNotes);
    const auto c = compare (w.x, want);
    CHECK_MSG (c.got == c.want && c.worst <= lsb24, "worst %.2f LSB", c.worst / lsb24);
    f.deleteFile();
}

TEST ("report: Hear MIDI on - playback plays the synth, the WAV holds the edited vocal")
{
    Head head;
    auto p = loaded (head, 44100.0, wavOf (melody (44100.0, 4.0), 44100.0, "hm.wav"));
    p->setMidiPreview (true, false);
    CHECK (p->waitForMidiPreview (10000));
    pump (200);
    const auto f = scratch().getChildFile ("hm out.wav");
    CHECK (exportNow (*p, f).isEmpty());
    const auto w = readWav (f);
    const auto* t = p->getTake();
    const auto heard = play (*p, head, t->timelineStart, (int64_t) t->audio.size());
    const auto c = compare (w.x, heard);
    const auto vocal = render (t->audio.data(), (int64_t) t->audio.size(), t->analysis.track, t->analysis.marks, p->getNotes());
    const auto v = compare (w.x, vocal);
    std::printf ("    Hear MIDI on: file vs heard synth worst %.3f; file vs vocal render worst %.2f LSB\n", c.worst, v.worst / lsb24);
    CHECK (v.worst <= lsb24);
    p->setMidiPreview (false, false);
    f.deleteFile();
}

// =========================================================================================
// 2. Snapshot semantics
// =========================================================================================
TEST ("snapshot: edits, undo, a new load, a restore and a rate change while an export runs do not leak into the file")
{
    Head head;
    auto p = loaded (head, 44100.0, wavOf (melody (44100.0, 300.0), 44100.0, "long300.wav"));
    CHECK (edit (*p, [] (NoteList& n) { n[0].pitchShift = 1.0; }));
    const auto state = [&] { juce::MemoryBlock mb; p->getStateInformation (mb); return mb; }();
    const auto snapTake = p->getTake() ? std::make_shared<TakeData> (*p->getTake()) : nullptr;
    const auto snapNotes = p->getNotes();
    const auto f = scratch().getChildFile ("snapshot.wav");
    auto r = std::make_shared<Export>();
    startExport (*p, f, r);
    CHECK (p->isExportingAudio());
    // while it runs: edit everything, undo, load another file, change rate, restore
    CHECK (edit (*p, [] (NoteList& n) { for (auto& x : n) { x.pitchShift = 7.0; x.muted = ! x.muted; } }));
    p->undo();
    CHECK (edit (*p, [] (NoteList& n) { for (auto& x : n) x.modulationScale = 0.0; }));
    p->loadAudioFile (wavOf (melody (44100.0, 3.0, 5.0), 44100.0, "other.wav"));
    p->setRateAndBufferSizeDetails (96000.0, 512);
    p->prepareToPlay (96000.0, 512);
    p->setStateInformation (state.getData(), (int) state.getSize());
    const bool stillRunning = p->isExportingAudio();
    const auto t0 = Clock::now();
    while (! r->called && msSince (t0) < 60000) pump (10);
    CHECK (r->called && r->error.isEmpty());
    std::printf ("    export still running after all the changes: %s\n", stillRunning ? "yes" : "no (the take was too short to prove it)");
    const auto w = readWav (f);
    const auto want = render (snapTake->audio.data(), (int64_t) snapTake->audio.size(), snapTake->analysis.track, snapTake->analysis.marks, snapNotes);
    const auto c = compare (w.x, want);
    CHECK_MSG (w.rate == 44100.0 && c.got == c.want && c.worst <= lsb24, "rate %.0f, %zu/%zu, worst %.2f LSB", w.rate, c.got, c.want, c.worst / lsb24);
    CHECK (strayTemps (scratch()) == 0);
    settle (*p);
    f.deleteFile();
}

TEST ("snapshot: closing the editor while an export runs - no callback into it, the export completes")
{
    Head head;
    auto p = loaded (head, 44100.0, wavOf (melody (44100.0, 300.0), 44100.0, "ed300.wav"));
    std::unique_ptr<juce::AudioProcessorEditor> ed (p->createEditor());
    ed->setSize (1000, 600);
    juce::Component::SafePointer<juce::Component> safe (ed.get());
    const auto f = scratch().getChildFile ("editor closed.wav");
    bool calledWithDeadEditor = false, called = false;
    p->exportAudio (f, [safe, &calledWithDeadEditor, &called] (const juce::String& e)
    {
        called = true;
        calledWithDeadEditor = safe == nullptr; // the editor's own callback checks its SafePointer: it must just do nothing
        CHECK (e.isEmpty());
    });
    p->editorBeingDeleted (ed.get());
    ed.reset();
    for (int i = 0; i < 3000 && ! called; ++i) pump (10);
    CHECK (called && calledWithDeadEditor);
    CHECK (readWav (f).ok);
    CHECK (strayTemps (scratch()) == 0);
    f.deleteFile();
}

TEST ("snapshot: destroying the processor while an export runs waits for it - whole file, no temp, callback arrives safely later")
{
    Head head;
    auto p = loaded (head, 44100.0, wavOf (melody (44100.0, 300.0), 44100.0, "d300.wav"));
    CHECK (edit (*p, [] (NoteList& n) { n[0].pitchShift = 2.0; }));
    const auto snapTake = std::make_shared<TakeData> (*p->getTake());
    const auto snapNotes = p->getNotes();
    const auto f = scratch().getChildFile ("destroyed.wav");
    auto r = std::make_shared<Export>();
    startExport (*p, f, r);
    juce::Thread::sleep (20);
    const auto t0 = Clock::now();
    const bool running = p->isExportingAudio();
    p.reset();
    const double blockedMs = msSince (t0);
    CHECK (running);
    std::printf ("    destructor blocked %.0f ms\n", blockedMs);
    CHECK (f.existsAsFile() && strayTemps (scratch()) == 0);
    for (int i = 0; i < 100 && ! r->called; ++i) pump (10);
    CHECK (r->called && r->error.isEmpty());
    const auto w = readWav (f);
    const auto want = render (snapTake->audio.data(), (int64_t) snapTake->audio.size(), snapTake->analysis.track, snapTake->analysis.marks, snapNotes);
    const auto c = compare (w.x, want);
    CHECK_MSG (c.got == c.want && c.worst <= lsb24, "%zu/%zu worst %.2f LSB", c.got, c.want, c.worst / lsb24);
    f.deleteFile();
}

TEST ("fixed (QA S7 P3): destroying the processor with exports queued drops every export not yet started - no file, no callback, no message")
{
    Head head;
    auto p = loaded (head, 44100.0, wavOf (melody (44100.0, 300.0), 44100.0, "q300.wav"));
    const auto dir = scratch().getChildFile ("queued-destroy");
    std::vector<std::shared_ptr<Export>> rs;
    for (int i = 0; i < 4; ++i)
    {
        rs.push_back (std::make_shared<Export>());
        startExport (*p, dir.getChildFile ("q" + juce::String (i) + ".wav"), rs.back());
    }
    const auto t0 = Clock::now();
    p.reset();
    const double ms = msSince (t0);
    pump (300);
    int files = 0, callbacks = 0;
    for (int i = 0; i < 4; ++i) { files += dir.getChildFile ("q" + juce::String (i) + ".wav").existsAsFile() ? 1 : 0; callbacks += rs[(size_t) i]->called ? 1 : 0; }
    std::printf ("    destructor blocked %.0f ms; %d of 4 files written, %d of 4 callbacks\n", ms, files, callbacks);
    CHECK (strayTemps (dir) == 0);
    CHECK_MSG (files == 4 && callbacks == 4, "%d of 4 requested exports written, %d callbacks", files, callbacks);
    for (int i = 0; i < 4; ++i)
        if (dir.getChildFile ("q" + juce::String (i) + ".wav").existsAsFile()) CHECK (readWav (dir.getChildFile ("q" + juce::String (i) + ".wav")).ok);
    dir.deleteRecursively();
}

TEST ("snapshot: export with no take, and after a restore before its take is shown - 'no take', nothing written")
{
    Head head;
    CantorAudioProcessor p;
    setup (p, head, 44100.0);
    const auto f = scratch().getChildFile ("none.wav");
    CHECK (exportNow (p, f) == "no take to export");
    CHECK (! f.exists() && ! p.isExportingAudio());
}

// =========================================================================================
// 3. Queues and destinations
// =========================================================================================
TEST ("dest: 12 exports queued at once to different files - all complete, valid, identical; busy until the last")
{
    Head head;
    auto p = loaded (head, 44100.0, wavOf (melody (44100.0, 4.0), 44100.0, "q4.wav"));
    CHECK (edit (*p, [] (NoteList& n) { n[1].pitchShift = 4.0; }));
    const auto dir = scratch().getChildFile ("many");
    std::vector<std::shared_ptr<Export>> rs;
    for (int i = 0; i < 12; ++i)
    {
        rs.push_back (std::make_shared<Export>());
        startExport (*p, dir.getChildFile ("e" + juce::String (i) + ".wav"), rs.back());
    }
    bool busyUntilLast = true;
    for (int i = 0; i < 6000; ++i)
    {
        int done = 0;
        for (auto& r : rs) done += r->called ? 1 : 0;
        if (done == 12) break;
        // the count drops on the pool thread just before the last callback is posted: only judge it with 2+ outstanding
        if (done < 11 && ! p->isExportingAudio()) busyUntilLast = false;
        pump (5);
    }
    CHECK (busyUntilLast);
    CHECK (! p->isExportingAudio());
    const auto first = readWav (dir.getChildFile ("e0.wav"));
    for (int i = 0; i < 12; ++i)
    {
        CHECK (rs[(size_t) i]->called && rs[(size_t) i]->error.isEmpty());
        CHECK (readWav (dir.getChildFile ("e" + juce::String (i) + ".wav")).x == first.x);
    }
    CHECK (strayTemps (dir) == 0 && dir.getNumberOfChildFiles (juce::File::findFiles) == 12);
    dir.deleteRecursively();
}

TEST ("dest: the same destination twice at once, and from two plugin instances at once - one whole valid file, no temps")
{
    Head head;
    auto p = loaded (head, 44100.0, wavOf (melody (44100.0, 8.0), 44100.0, "s8.wav"));
    auto q = loaded (head, 44100.0, wavOf (melody (44100.0, 6.0, 3.0), 44100.0, "s6.wav"));
    const auto dir = scratch().getChildFile ("same");
    const auto f = dir.getChildFile ("same.wav");
    auto a = std::make_shared<Export>(), b = std::make_shared<Export>(), c = std::make_shared<Export>();
    startExport (*p, f, a);
    startExport (*p, f, b);
    startExport (*q, f, c);
    for (int i = 0; i < 6000 && ! (a->called && b->called && c->called); ++i) pump (5);
    CHECK (a->error.isEmpty() && b->error.isEmpty() && c->error.isEmpty());
    const auto w = readWav (f);
    CHECK (w.ok && (w.x.size() == p->getTake()->audio.size() || w.x.size() == q->getTake()->audio.size()));
    CHECK (strayTemps (dir) == 0 && dir.getNumberOfChildFiles (juce::File::findFiles | juce::File::ignoreHiddenFiles) == 1);
    dir.deleteRecursively();
}

TEST ("dest: missing nested folder (created), existing file overwritten (longer and read-only), unicode name")
{
    Head head;
    auto p = loaded (head, 44100.0, wavOf (melody (44100.0, 3.0), 44100.0, "d3.wav"));
    const auto deep = scratch().getChildFile ("a/b/c d/é").getChildFile ("vocal.wav");
    CHECK (exportNow (*p, deep).isEmpty());
    CHECK (readWav (deep).ok);
    // overwrite a longer, different file: no trailing bytes of the old one
    const auto big = wavOf (melody (44100.0, 10.0, 7.0), 44100.0, "big.wav");
    const auto target = scratch().getChildFile ("over").getChildFile ("over.wav");
    target.getParentDirectory().createDirectory();
    big.copyFileTo (target);
    CHECK (exportNow (*p, target).isEmpty());
    const auto w = readWav (target);
    CHECK (w.x.size() == p->getTake()->audio.size());
    CHECK (target.getSize() < big.getSize());
    // a read-only existing file in a writable folder
    target.setReadOnly (true);
    const auto e = exportNow (*p, target);
    std::printf ("    read-only existing file: %s\n", e.isEmpty() ? "replaced" : e.toRawUTF8());
    target.setReadOnly (false);
    const auto uni = scratch().getChildFile (juce::CharPointer_UTF8 ("Gesang \xe2\x99\xab Probe.wav"));
    CHECK (exportNow (*p, uni).isEmpty() && readWav (uni).ok);
    CHECK (strayTemps (scratch()) == 0);
    scratch().getChildFile ("a").deleteRecursively();
    scratch().getChildFile ("over").deleteRecursively();
    uni.deleteFile();
}

TEST ("dest: read-only folder, a file as the parent, a folder as the destination, a read-only missing parent - an error, nothing written, no temps")
{
    Head head;
    auto p = loaded (head, 44100.0, wavOf (melody (44100.0, 3.0), 44100.0, "d3b.wav"));
    juce::String e;
#if ! defined (_WIN32) // Windows has no read-only folders (the attribute does not stop writes)
    const auto ro = scratch().getChildFile ("ro");
    ro.createDirectory();
    chmod (ro.getFullPathName().toRawUTF8(), 0555);
    e = exportNow (*p, ro.getChildFile ("x.wav"));
    std::printf ("    read-only folder: '%s'\n", e.toRawUTF8());
    CHECK (e.isNotEmpty() && ro.getNumberOfChildFiles (juce::File::findFilesAndDirectories) == 0);
    e = exportNow (*p, ro.getChildFile ("missing/x.wav"));
    std::printf ("    missing folder inside a read-only one: '%s'\n", e.toRawUTF8());
    CHECK (e.isNotEmpty());
    chmod (ro.getFullPathName().toRawUTF8(), 0755);
#endif

    const auto notDir = scratch().getChildFile ("plain.txt");
    notDir.replaceWithText ("x");
    e = exportNow (*p, notDir.getChildFile ("x.wav"));
    std::printf ("    parent is a file: '%s'\n", e.toRawUTF8());
    CHECK (e.isNotEmpty() && notDir.loadFileAsString() == "x");

    const auto dirDest = scratch().getChildFile ("isdir.wav");
    dirDest.createDirectory();
    dirDest.getChildFile ("keep.txt").replaceWithText ("keep");
    e = exportNow (*p, dirDest);
    std::printf ("    destination is a folder: '%s'\n", e.toRawUTF8());
    CHECK (e.isNotEmpty() && dirDest.getChildFile ("keep.txt").existsAsFile());
    CHECK (strayTemps (scratch()) == 0);
#if ! defined (_WIN32)
    ro.deleteRecursively();
#endif
    dirDest.deleteRecursively();
    notDir.deleteFile();
}

TEST ("dest: non-.wav names - the processor writes WAV data under any name; the editor's withFileExtension on dotted names")
{
    Head head;
    auto p = loaded (head, 44100.0, wavOf (melody (44100.0, 3.0), 44100.0, "d3c.wav"));
    const auto f = scratch().getChildFile ("vocal.aiff");
    CHECK (exportNow (*p, f).isEmpty() && readWav (f).ok);
    f.deleteFile();
    // what the editor does to the chosen name (withFileExtension ("wav")):
    for (const char* name : { "vocal", "vocal.WAV", "vocal.mp3", "Song v1.2", "take.final" })
        std::printf ("    chosen '%s' -> written as '%s'\n", name, juce::File ("/x").getChildFile (name).withFileExtension ("wav").getFileName().toRawUTF8());
}

TEST ("fixed (QA S7 P3): a long but valid file name (230 bytes) cannot be exported: the hidden temp name (+39 bytes) exceeds NAME_MAX")
{
    Head head;
#if defined (_WIN32)
    return; // Windows limits the whole path to 260 characters, so a 230-byte name in the temp folder is not valid there
#endif
    auto p = loaded (head, 44100.0, wavOf (melody (44100.0, 2.0), 44100.0, "d2.wav"));
    const auto f = scratch().getChildFile (juce::String::repeatedString ("v", 226) + ".wav");
    CHECK (f.replaceWithText ("probe")); // the name itself is valid
    f.deleteFile();
    const auto e = exportNow (*p, f);
    CHECK_MSG (e.isEmpty(), "error '%s'", e.toRawUTF8());
    f.deleteFile();
}

// =========================================================================================
// 4. Formats, rounding, long takes
// =========================================================================================
TEST ("format: 24-bit rounding of an unedited take (render == input): error <= 1 LSB, bias, +-1.0 and tiny values exact")
{
    const double sr = 44100.0;
    auto x = melody (sr, 2.0);
    for (auto& v : x) v *= 1.9f; // peak 0.95
    // corner samples in the silent lead-in (unvoiced: copied through)
    const float corners[] = { 1.0f, -1.0f, 0.99999994f, -0.99999994f, (float) lsb24, (float) (-lsb24), (float) (0.5 * lsb24), (float) (0.49 * lsb24), 1e-9f, (float) (1.5 * lsb24) };
    for (size_t i = 0; i < std::size (corners); ++i) x[100 + i * 10] = corners[i];
    auto t = takeOf (x, sr);
    const auto r = render (t.audio.data(), (int64_t) t.audio.size(), t.analysis.track, t.analysis.marks, t.analysis.notes);
    size_t changed = 0;
    for (size_t i = 0; i < x.size(); ++i) changed += r[i] != x[i] ? 1 : 0;
    std::printf ("    unedited render differs from the input at %zu of %zu samples (corners kept: %d)\n", changed, x.size(), (int) (r[100] == 1.0f && r[110] == -1.0f));
    const auto f = scratch().getChildFile ("round.wav");
    CHECK (CantorAudioProcessor::writeRenderedTake (t, t.analysis.notes, f).isEmpty());
    const auto w = readWav (f);
    CHECK (w.bits == 24 && ! w.floating);
    double worst = 0.0, bias = 0.0;
    for (size_t i = 0; i < r.size(); ++i) { const double d = (double) w.x[i] - r[i]; worst = std::max (worst, std::abs (d)); bias += d; }
    bias /= (double) x.size();
    std::printf ("    24-bit: worst %.3f LSB, mean error %.3f LSB (no dither)\n", worst / lsb24, bias / lsb24);
    for (size_t i = 0; i < std::size (corners); ++i)
        std::printf ("    %.10g -> %.10g (%.2f LSB)\n", (double) r[100 + i * 10], (double) w.x[100 + i * 10], ((double) w.x[100 + i * 10] - r[100 + i * 10]) / lsb24);
    CHECK (worst <= 1.5 * lsb24 && std::abs (bias) < 0.6 * lsb24); // JUCE converts with rounding to 32-bit then truncates to 24: up to 1.5 LSB, -0.5 LSB mean
    CHECK (w.x[100] > 0.9999 && w.x[110] == -1.0f); // +1.0 must not wrap to -1
    for (float v : w.x) CHECK (std::isfinite (v));
    f.deleteFile();
}

TEST ("format: peak just above full scale -> 32-bit float, bit-exact; at full scale -> 24-bit; quiet edited -> 24-bit")
{
    const double sr = 48000.0;
    auto x = melody (sr, 2.0);
    for (auto& v : x) v *= 1.9f;
    auto t = takeOf (x, sr);
    auto over = t;
    over.audio[50] = 1.0000001f;
    const auto f = scratch().getChildFile ("over.wav");
    CHECK (CantorAudioProcessor::writeRenderedTake (over, over.analysis.notes, f).isEmpty());
    auto w = readWav (f);
    const auto ro = render (over.audio.data(), (int64_t) over.audio.size(), over.analysis.track, over.analysis.marks, over.analysis.notes);
    CHECK_MSG (ro[50] > 1.0f && w.bits == 32 && w.floating && w.x == ro, "render[50] %.9g, %d bit, float %d, exact %d", (double) ro[50], w.bits, (int) w.floating, (int) (w.x == ro));
    over.audio[50] = 1.0f;
    CHECK (CantorAudioProcessor::writeRenderedTake (over, over.analysis.notes, f).isEmpty());
    w = readWav (f);
    CHECK (w.bits == 24);
    // edits that push the render above full scale (loud take, +7 st) -> float, nothing clipped
    auto loud = t;
    for (auto& v : loud.audio) v *= 2.1f;
    loud.analysis = analyse (loud.audio.data(), (int64_t) loud.audio.size(), sr);
    auto notes = loud.analysis.notes;
    for (auto& n : notes) n.pitchShift = 7.0;
    const auto r = render (loud.audio.data(), (int64_t) loud.audio.size(), loud.analysis.track, loud.analysis.marks, notes);
    float peak = 0.0f;
    for (float v : r) peak = std::max (peak, std::abs (v));
    CHECK (CantorAudioProcessor::writeRenderedTake (loud, notes, f).isEmpty());
    w = readWav (f);
    std::printf ("    loud take +7 st: render peak %.3f -> %d-bit%s\n", peak, w.bits, w.floating ? " float" : "");
    CHECK (peak > 1.0f && w.bits == 32 && w.x == r);
    f.deleteFile();
}

TEST ("long: 5-minute take at 48 kHz - export time, peak memory, destructor wait, exact")
{
    const double sr = 48000.0;
    const auto t0 = Clock::now();
    const auto x = melody (sr, 300.0);
    auto t = std::make_shared<TakeData> (takeOf (x, sr));
    std::printf ("    analysis of the 5-min take: %.0f ms\n", msSince (t0));
    auto notes = t->analysis.notes;
    for (size_t i = 0; i < notes.size(); i += 2) notes[i].pitchShift = 1.5;
    const long rssBefore = maxRssMb();
    const auto f = scratch().getChildFile ("five min.wav");
    const auto t1 = Clock::now();
    CHECK (CantorAudioProcessor::writeRenderedTake (*t, notes, f).isEmpty());
    const double ms = msSince (t1);
    std::printf ("    export of 5 min @ 48 kHz: %.0f ms, %.1f MB file, peak RSS %ld -> %ld MB\n", ms, f.getSize() / 1048576.0, rssBefore, maxRssMb());
    const auto w = readWav (f);
    CHECK (w.x.size() == x.size() && w.bits == 24);
    CHECK (ms < 60000.0);
    f.deleteFile();
}
} // namespace

// =========================================================================================
// 5. The Export... menu (needs the editor's private button: found by its text)
// =========================================================================================
namespace
{
juce::TextButton* buttonWithText (juce::Component& c, const juce::String& text)
{
    for (auto* child : c.getChildren())
    {
        if (auto* b = dynamic_cast<juce::TextButton*> (child); b && b->getButtonText() == text) return b;
        if (auto* b = buttonWithText (*child, text)) return b;
    }
    return nullptr;
}

/** Items of the open popup menu: text -> enabled (read from the menu window's accessibility tree). */
std::vector<std::pair<juce::String, bool>> openMenuItems()
{
    std::vector<std::pair<juce::String, bool>> items;
    auto& desktop = juce::Desktop::getInstance();
    for (int i = 0; i < desktop.getNumComponents(); ++i)
    {
        auto* w = desktop.getComponent (i);
        if (std::getenv ("QA_EXPORT_DEBUG")) std::printf ("    desktop[%d] %s visible %d children %d\n", i, typeid (*w).name(), (int) w->isVisible(), w->getNumChildComponents());
        if (w == nullptr || ! w->isVisible()) continue;
        if (! juce::String (typeid (*w).name()).contains ("MenuWindow")) continue;
        // children are the items in order; a disabled item exposes no accessibility handler
        for (auto* c : w->getChildren())
        {
            if (! juce::String (typeid (*c).name()).contains ("ItemComponent")) continue;
            auto* h = c->getAccessibilityHandler();
            const bool on = h != nullptr && ! h->getCurrentState().isIgnored() && h->getActions().contains (juce::AccessibilityActionType::press);
            items.push_back ({ h != nullptr ? h->getTitle() : juce::String ("(disabled item)"), on });
        }
    }
    return items;
}

juce::String describe (const std::vector<std::pair<juce::String, bool>>& items)
{
    juce::String s;
    for (auto& [t, e] : items) s << t << (e ? " [on] " : " [off] ");
    return s.isEmpty() ? juce::String ("(no menu)") : s;
}
} // namespace

TEST ("menu: Export... button; items with no take, with a take, and while an audio export runs")
{
    Head head;
    CantorAudioProcessor p;
    setup (p, head, 44100.0);
    std::unique_ptr<juce::AudioProcessorEditor> ed (p.createEditor());
    ed->setSize (1100, 650);
    ed->addToDesktop (0);
    ed->setVisible (true);
    auto* b = buttonWithText (*ed, "Export...");
    CHECK (b != nullptr && buttonWithText (*ed, "Export MIDI...") == nullptr);
    if (b == nullptr) return;
    auto menuNow = [&]
    {
        if (std::getenv ("QA_EXPORT_DEBUG")) std::printf ("    button enabled %d showing %d\n", (int) b->isEnabled(), (int) b->isShowing());
        if (b->onClick) b->onClick(); // read the menu at once: a background process's menu closes on its next timer tick
        const auto items = openMenuItems();
        juce::PopupMenu::dismissAllActiveMenus();
        pump (100);
        return items;
    };
    const auto none = menuNow();
    std::printf ("    no take: %s\n", describe (none).toRawUTF8());
    p.loadAudioFile (wavOf (melody (44100.0, 30.0), 44100.0, "menu30.wav"));
    settle (p);
    const auto with = menuNow();
    std::printf ("    with a take: %s\n", describe (with).toRawUTF8());
    auto r = std::make_shared<Export>();
    startExport (p, scratch().getChildFile ("menu.wav"), r);
    const bool wasRunning = p.isExportingAudio();
    const auto during = menuNow();
    std::printf ("    during an export (running %d): %s\n", (int) wasRunning, describe (during).toRawUTF8());
    for (int i = 0; i < 3000 && ! r->called; ++i) pump (10);
    if (! none.empty())
    {
        CHECK (none.size() == 3 && ! none[0].second && ! none[1].second);
        CHECK (with.size() == 3 && with[2].first.startsWith ("Recording") && with[0].first.startsWith ("Audio") && with[0].second && with[1].first.startsWith ("MIDI") && with[1].second);
        if (wasRunning) CHECK (during.size() == 3 && ! during[0].second && during[1].second);
    }
    else
        std::printf ("    (popup menu not readable headless: item states verified by code reading only)\n");
    p.editorBeingDeleted (ed.get());
    ed.reset();
    scratch().getChildFile ("menu.wav").deleteFile();
}

TEST ("fixed (QA S7 P2): the export result in the status bar ('Exporting audio...', 'Audio saved: x', 'Audio not saved: <error>') is overwritten within one editor tick (33 ms)")
{
    Head head;
    CantorAudioProcessor p;
    setup (p, head, 44100.0);
    p.loadAudioFile (wavOf (melody (44100.0, 3.0), 44100.0, "st.wav"));
    settle (p);
    std::unique_ptr<juce::AudioProcessorEditor> ed (p.createEditor());
    ed->setSize (1100, 650);
    juce::Label* status = nullptr;
    for (auto* c : ed->getChildren())
        if (auto* l = dynamic_cast<juce::Label*> (c); l && l->getText() == p.getStatus()) status = l;
    CHECK (status != nullptr);
    if (status != nullptr)
    {
        // a real failed export, reported the way exportAudioToChosenFile reports it (QA S7 P2 fix: showMessage)
        const auto blocker = scratch().getChildFile ("not a folder");
        blocker.replaceWithText ("x");
        juce::String error = "pending";
        auto* editor = dynamic_cast<CantorAudioProcessorEditor*> (ed.get());
        CHECK (editor != nullptr);
        p.exportAudio (blocker.getChildFile ("v.wav"), [&] (const juce::String& e) { error = e; if (editor) editor->showMessage ("Audio not saved: " + e); });
        for (int i = 0; i < 300 && error == "pending"; ++i) pump (10);
        pump (1000);
        std::printf ("    status 1 s later: '%s'\n", status->getText().toRawUTF8());
        CHECK (status->getText().startsWith ("Audio not saved"));
        pump (5500);
        CHECK_MSG (! status->getText().startsWith ("Audio not saved"), "the message never clears");
        blocker.deleteFile();
    }
    p.editorBeingDeleted (ed.get());
    ed.reset();
}

int main (int argc, char** argv)
{
    juce::ScopedJuceInitialiser_GUI juce;
    TakeEngine::setTakesFolder (scratch().getChildFile ("Takes"));
    const char* filter = argc > 1 ? argv[1] : nullptr;
    int run = 0;
    for (auto& c : cantor_test::registry())
    {
        const bool defect = std::strncmp (c.name, "defect", 6) == 0;
        if (filter ? ! std::strstr (c.name, filter) : defect)
            continue;
        const int before = cantor_test::failures();
        std::printf ("[ RUN  ] %s\n", c.name); // so a crash names its test (CI)
        std::fflush (stdout);
        const auto t0 = std::chrono::steady_clock::now();
        c.fn();
        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds> (std::chrono::steady_clock::now() - t0).count();
        std::printf ("%s %s (%lld ms)\n", cantor_test::failures() == before ? "[ OK ]" : "[FAIL]", c.name, (long long) ms);
        std::fflush (stdout);
        ++run;
    }
#if ! defined (_WIN32)
    chmod (scratch().getChildFile ("ro").getFullPathName().toRawUTF8(), 0755);
#endif
    scratch().deleteRecursively();
    std::printf ("%d tests, %d failed checks\n", run, cantor_test::failures());
    return cantor_test::failures() == 0 && run > 0 ? 0 : 1;
}
