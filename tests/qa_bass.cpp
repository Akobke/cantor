// QA: Hum-to-Bass MIDI preset (BL-348). Core shaping checked on hand-built pitch tracks (exact
// keys and times, no analysis noise) and through a strict byte-level SMF reader; plugin checked
// through CantorAudioProcessor (export, Hear MIDI preview, project state) and its editor.
//
//   qa_bass              run the guards (must pass)
//   qa_bass defect       run the defect reproductions (fail until fixed; CTest: qa_bass_defects, disabled)
//   qa_bass <substr>     run matching tests

#include <JuceHeader.h>

#include "PluginProcessor.h"
#include "TakeEngine.h"
#include "cantor/MidiExport.h"

#include "Signals.h"
#include "TestHarness.h"

#include <cstring>
#include <map>
#include <random>

using namespace cantor;

namespace
{
// ---- strict SMF reader (format 0, one track) -----------------------------------------------
struct Smf
{
    std::string error;
    struct N { uint64_t on, off; int key, vel; };
    std::vector<N> notes;
    int bends = 0, rpnCcs = 0, maxPoly = 0, division = 0;
    uint32_t usPerQuarter = 0;
    double seconds (uint64_t tick) const { return (double) tick * (usPerQuarter * 1e-6 / division); }
};

Smf readSmf (const std::vector<uint8_t>& f)
{
    Smf s;
    auto u32 = [&] (size_t i) { return (uint32_t) f[i] << 24 | (uint32_t) f[i + 1] << 16 | (uint32_t) f[i + 2] << 8 | f[i + 3]; };
    if (f.size() < 22 || std::memcmp (f.data(), "MThd", 4) != 0 || std::memcmp (f.data() + 14, "MTrk", 4) != 0) { s.error = "header"; return s; }
    s.division = f[12] << 8 | f[13];
    const size_t end = 22 + (size_t) u32 (18);
    if (end != f.size()) { s.error = "track length"; return s; }
    size_t i = 22;
    uint64_t tick = 0;
    std::vector<int64_t> open (128, -1), vel (128, 0);
    int sounding = 0;
    bool ended = false;
    while (i < end)
    {
        if (ended) { s.error = "event after EOT"; return s; }
        uint32_t d = 0;
        do d = d << 7 | (f[i] & 0x7f); while (f[i++] & 0x80);
        tick += d;
        const uint8_t st = f[i++];
        if (st < 0x80) { s.error = "running status"; return s; }
        if (st == 0xff)
        {
            const uint8_t type = f[i++];
            const uint32_t l = f[i++];
            if (type == 0x51) s.usPerQuarter = (uint32_t) f[i] << 16 | (uint32_t) f[i + 1] << 8 | f[i + 2];
            if (type == 0x2f) ended = true;
            i += l;
            continue;
        }
        const int hi = st & 0xf0;
        const int a = f[i], b = (hi == 0xc0 || hi == 0xd0) ? 0 : f[i + 1];
        i += (hi == 0xc0 || hi == 0xd0) ? 1 : 2;
        if (hi == 0x90 && b > 0)
        {
            if (open[(size_t) a] >= 0) { s.error = "note-on for sounding key " + std::to_string (a); return s; }
            open[(size_t) a] = (int64_t) tick; vel[(size_t) a] = b;
            s.maxPoly = std::max (s.maxPoly, ++sounding);
        }
        else if (hi == 0x80 || hi == 0x90)
        {
            if (open[(size_t) a] < 0) { s.error = "note-off without note-on"; return s; }
            s.notes.push_back ({ (uint64_t) open[(size_t) a], tick, a, (int) vel[(size_t) a] });
            open[(size_t) a] = -1; --sounding;
        }
        else if (hi == 0xe0) ++s.bends;
        else if (hi == 0xb0 && (a == 101 || a == 100 || a == 6 || a == 38)) ++s.rpnCcs;
    }
    if (! ended) s.error = "no EOT";
    else if (sounding) s.error = "stuck notes";
    std::sort (s.notes.begin(), s.notes.end(), [] (auto& l, auto& r) { return l.on < r.on; });
    return s;
}

// ---- hand-built takes: exact pitches and times --------------------------------------------
struct N { double start, dur, midi; float level = 0.1f; };
struct Take { PitchTrack track; NoteList notes; int64_t len = 0; };

Take takeOf (std::vector<N> ns, double sr = 44100.0)
{
    std::sort (ns.begin(), ns.end(), [] (auto& l, auto& r) { return l.start < r.start; });
    Take t;
    t.track.sampleRate = sr;
    t.track.hop = 256;
    double total = 0.5;
    for (auto& n : ns) total = std::max (total, n.start + n.dur + 0.5);
    t.len = (int64_t) (total * sr);
    t.track.frames.resize ((size_t) (t.len / 256 + 1));
    uint32_t id = 1;
    for (auto& n : ns)
    {
        Note note;
        note.id = id++;
        note.start = (int64_t) std::lround (n.start * sr);
        note.end = (int64_t) std::lround ((n.start + n.dur) * sr);
        note.originalPitch = n.midi;
        for (int64_t fr = (note.start + 255) / 256; fr * 256 < note.end; ++fr)
            t.track.frames[(size_t) fr] = { midiToHz (n.midi), 1.0f, n.level };
        t.notes.push_back (note);
    }
    return t;
}

MidiExportOptions bassOf (MidiExportOptions o = {}) { applyInstrument (o, MidiInstrument::bass); return o; }
std::vector<MidiNote> midiOf (const Take& t, const MidiExportOptions& o = {}) { return notesToMidi (t.track, t.notes, t.len, o); }

/** A melody of 7 notes whose median key is `median` (offsets -7 -5 -2 0 0 +3 +7), 0.3 s each, 0.2 s gaps. */
Take melodyAround (int median, double cents = 0.0)
{
    std::vector<N> ns;
    const int offs[] = { 0, 3, -2, 7, 0, -5, -7 };
    for (int k = 0; k < 7; ++k) ns.push_back ({ 0.2 + 0.5 * k, 0.3, median + offs[k] + cents / 100.0 });
    return takeOf (ns);
}

/** Key of the octave of `median` nearest E2 (40); both when it is a tie. */
std::vector<int> nearestOctaves (int median)
{
    int best = 1000;
    for (int k = -10; k <= 10; ++k) best = std::min (best, std::abs (median + 12 * k - 40));
    std::vector<int> r;
    for (int k = -10; k <= 10; ++k) if (std::abs (median + 12 * k - 40) == best) r.push_back (median + 12 * k);
    return r;
}


// ---- plugin helpers -----------------------------------------------------------------------
void pump (int ms) { juce::MessageManager::getInstance()->runDispatchLoopUntil (ms); }

juce::File scratch()
{
    static const auto d = juce::File::getSpecialLocation (juce::File::tempDirectory).getChildFile ("cantor_qa_bass_" + juce::Uuid().toString());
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

double hzOf (double midi) { return 440.0 * std::exp2 ((midi - 69.0) / 12.0); }

/** Five sung notes, keys 57 60 64 62 55, 0.4 s each with 0.2 s gaps; a little vibrato so as-sung has bends. */
const int fiveKeys[] = { 57, 60, 64, 62, 55 };
std::vector<float> five (double sr)
{
    std::vector<float> x ((size_t) (3.4 * sr), 0.0f);
    for (int k = 0; k < 5; ++k)
    {
        const auto v = signals::voice (sr, 0.4, [k] (double t) { return hzOf (fiveKeys[k] + 0.3 * std::sin (2 * M_PI * 5.5 * t)); });
        const auto at = (size_t) ((0.25 + 0.6 * k) * sr);
        for (size_t i = 0; i < v.size() && at + i < x.size(); ++i)
            x[at + i] += (float) (0.3 * std::min (1.0, (double) std::min (i, v.size() - i) / (0.005 * sr)) * v[i]);
    }
    return x;
}

struct Head : juce::AudioPlayHead
{
    bool playing = false;
    int64_t pos = 0;
    double bpm = 120.0;
    juce::Optional<PositionInfo> getPosition() const override
    {
        PositionInfo info;
        info.setIsPlaying (playing);
        info.setTimeInSamples (pos);
        info.setBpm (bpm);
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

/** Waits for the take (loaded or restored) to be analysed. */
bool settle (CantorAudioProcessor& p)
{
    for (int i = 0, idle = 0; i < 1500 && idle < 15; ++i)
    {
        idle = p.getTake() != nullptr && p.getStatus().endsWith (" notes") ? idle + 1 : 0;
        pump (20);
    }
    return p.getTake() != nullptr && ! p.getNotes().empty();
}

bool ready (CantorAudioProcessor& p, Head& head, const juce::File* f, double sr)
{
    setup (p, head, sr);
    if (f != nullptr)
        p.loadAudioFile (*f);
    return settle (p);
}

std::vector<float> play (CantorAudioProcessor& p, Head& head, int64_t len)
{
    std::vector<float> out ((size_t) len);
    juce::MidiBuffer midi;
    for (int64_t done = 0; done < len; done += 512)
    {
        const int n = (int) std::min<int64_t> (512, len - done);
        juce::AudioBuffer<float> buf (1, n);
        buf.clear();
        head.playing = true;
        head.pos = done;
        p.processBlock (buf, midi);
        std::copy (buf.getReadPointer (0), buf.getReadPointer (0) + n, out.begin() + done);
    }
    return out;
}

std::vector<MidiNote> processorNotes (const CantorAudioProcessor& p, MidiInstrument inst, bool musical, double bpm = 120.0)
{
    const auto* t = p.getTake();
    MidiExportOptions o;
    o.mode = musical ? MidiExportOptions::Mode::musical : MidiExportOptions::Mode::faithful;
    o.bpm = bpm;
    o.offsetSeconds = (double) t->timelineStart / t->sampleRate;
    o.scale = p.getScale();
    o.bendRangeSemitones = p.getMidiBendRange();
    applyInstrument (o, inst);
    return notesToMidi (t->analysis.track, p.getNotes(), (int64_t) t->audio.size(), o);
}

std::vector<float> expectedSynth (const CantorAudioProcessor& p, MidiInstrument inst, bool musical)
{
    const auto* t = p.getTake();
    return renderMidiPreview (processorNotes (p, inst, musical), t->sampleRate, (double) t->timelineStart / t->sampleRate,
                              (int64_t) t->audio.size() + (int64_t) t->sampleRate);
}

float maxDiff (const std::vector<float>& a, const std::vector<float>& b, size_t n)
{
    float m = 0;
    for (size_t i = 0; i < std::min ({ n, a.size(), b.size() }); ++i) m = std::max (m, std::abs (a[i] - b[i]));
    return m;
}

juce::MemoryBlock withProperty (const juce::MemoryBlock& state, const char* name, const juce::var* value)
{
    auto xml = juce::AudioProcessor::getXmlFromBinary (state.getData(), (int) state.getSize());
    juce::MemoryBlock out;
    if (xml == nullptr) return out;
    if (value == nullptr) xml->removeAttribute (name);
    else xml->setAttribute (name, value->toString());
    juce::AudioProcessor::copyXmlToBinary (*xml, out);
    return out;
}

juce::ComboBox* comboStarting (juce::Component& ed, const juce::String& firstItem)
{
    for (auto* c : ed.getChildren())
        if (auto* b = dynamic_cast<juce::ComboBox*> (c); b && b->getItemText (0) == firstItem)
            return b;
    return nullptr;
}
} // namespace

// =========================================================================================
// 1. Octave mapping and folding
// =========================================================================================
TEST ("octave: median 24..108 - median goes to the octave nearest E2, every key a whole-octave shift, all in E1-G3")
{
    for (int median = 24; median <= 108; ++median)
    {
        const auto t = melodyAround (median, 20.0); // +20 cents: keys round to the sung semitone
        const auto sung = midiOf (t);
        const auto bass = midiOf (t, bassOf());
        if (sung.size() != 7 || bass.size() != 7) { CHECK_MSG (false, "median %d: %zu / %zu notes", median, sung.size(), bass.size()); continue; }
        std::vector<int> keys;
        for (size_t i = 0; i < 7; ++i)
        {
            CHECK_MSG ((sung[i].key - bass[i].key) % 12 == 0, "median %d note %zu: %d -> %d", median, i, sung[i].key, bass[i].key);
            CHECK_MSG (bass[i].key >= 28 && bass[i].key <= 55, "median %d note %zu: key %d outside E1-G3", median, i, bass[i].key);
            keys.push_back (bass[i].key);
        }
        // The median note itself (offset 0) is the one at index 0 and 4.
        const auto want = nearestOctaves (median);
        CHECK_MSG (std::find (want.begin(), want.end(), bass[0].key) != want.end(), "median %d -> %d, want %d%s", median, bass[0].key, want[0],
                   want.size() > 1 ? " or the other tie" : "");
    }
}

TEST ("octave: named voices - low male, baritone, alto, high female, whistle-high")
{
    struct Case { const char* who; int median, want; };
    for (auto c : { Case { "low male hum (C3)", 48, 36 }, Case { "bass voice (G2)", 43, 43 }, Case { "baritone (A2)", 45, 45 },
                    Case { "tenor (D4)", 62, 38 }, Case { "alto (G4)", 67, 43 }, Case { "high female (C5)", 72, 36 },
                    Case { "very high (A5)", 81, 45 }, Case { "whistle-high (C7)", 96, 36 } })
    {
        const auto bass = midiOf (melodyAround (c.median), bassOf());
        CHECK_MSG (bass.size() == 7 && bass[0].key == c.want, "%s: median %d -> %d, want %d", c.who, c.median, bass.empty() ? -1 : bass[0].key, c.want);
    }
}

TEST ("octave: ties (median exactly 6 st from E2) are deterministic and the result stays in range")
{
    // Bb2 (46) and Bb1 (34) are both 6 st from E2. Report which one each tie picks.
    std::map<int, int> picked;
    for (int median : { 22, 34, 46, 58, 70, 82, 94 })
    {
        const auto a = midiOf (melodyAround (median), bassOf());
        const auto b = midiOf (melodyAround (median), bassOf());
        CHECK (a.size() == 7 && b.size() == 7);
        if (a.size() != 7 || b.size() != 7) continue;
        CHECK_MSG (a[0].key == b[0].key && (a[0].key == 34 || a[0].key == 46), "tie %d -> %d / %d", median, a[0].key, b[0].key);
        for (auto& m : a) CHECK (m.key >= 28 && m.key <= 55);
        picked[median] = a[0].key;
    }
    std::printf ("    ties:");
    for (auto [m, k] : picked) std::printf (" %d->%d", m, k);
    std::printf ("\n");
    // One semitone either side of a tie is unambiguous.
    CHECK (midiOf (melodyAround (45), bassOf())[0].key == 45);
    CHECK (midiOf (melodyAround (47), bassOf())[0].key == 35);
    CHECK (midiOf (melodyAround (57), bassOf())[0].key == 45);
    CHECK (midiOf (melodyAround (59), bassOf())[0].key == 35);
}

TEST ("octave: transposing the whole take by octaves gives the same bass (octave invariance)")
{
    for (int median : { 40, 47, 53, 60, 65, 71, 79 })
    {
        const auto ref = midiOf (melodyAround (median), bassOf());
        for (int oct : { -12, 12, 24 })
        {
            const auto o = midiOf (melodyAround (median + oct), bassOf());
            bool same = o.size() == ref.size();
            for (size_t i = 0; same && i < o.size(); ++i) same = o[i].key == ref[i].key;
            CHECK_MSG (same, "median %d vs %d: bass differs", median, median + oct);
        }
    }
}

TEST ("fold: outliers far above/below fold by octaves into 28..55; in-range notes keep their interval to the median")
{
    // Median 60 -> shift -24. 96 -> 72 -> 60 -> 48; 24 -> 0 -> 12 -> 24 -> 36; 70 -> 46 in range.
    const auto t = takeOf ({ { 0.2, 0.3, 60 }, { 0.6, 0.3, 96 }, { 1.0, 0.3, 60 }, { 1.4, 0.3, 24 }, { 1.8, 0.3, 70 }, { 2.2, 0.3, 62 }, { 2.6, 0.3, 58 } });
    const auto sung = midiOf (t);
    const auto bass = midiOf (t, bassOf());
    CHECK (bass.size() == 7);
    if (bass.size() != 7) return;
    const int want[] = { 36, 48, 36, 36, 46, 38, 34 };
    for (size_t i = 0; i < 7; ++i)
    {
        CHECK_MSG (bass[i].key == want[i], "note %zu: %d -> %d, want %d", i, sung[i].key, bass[i].key, want[i]);
        CHECK ((sung[i].key - bass[i].key) % 12 == 0);
    }
    // Extremes of MIDI: keys 0 and 127 sung (clamped as sung) still land in range.
    const auto x = midiOf (takeOf ({ { 0.2, 0.3, 0 }, { 0.6, 0.3, 127 }, { 1.0, 0.3, 64 } }), bassOf());
    for (auto& m : x) CHECK_MSG (m.key >= 28 && m.key <= 55, "extreme -> %d", m.key);
}

TEST ("defect (P3): the octave is chosen from the median alone - a melody that fits E1-G3 one octave up is folded (contour inverted)")
{
    // Shape of the real take 91V_NS_110 "wide awake" (keys 50-63, median 58): median 58 is a tie, the
    // lower octave is picked (shift -24) and 50 -> 26 folds up to 38, above the 34s around it.
    // Shift -12 (38..51) needs no fold and keeps the contour.
    const auto t = takeOf ({ { 0.2, 0.3, 58 }, { 0.6, 0.3, 50 }, { 1.0, 0.3, 58 }, { 1.4, 0.3, 60 }, { 1.8, 0.3, 63 }, { 2.2, 0.3, 55 }, { 2.6, 0.3, 58 } });
    const auto sung = midiOf (t);
    const auto bass = midiOf (t, bassOf());
    CHECK (bass.size() == 7);
    if (bass.size() != 7) return;
    int flips = 0;
    for (size_t i = 0; i + 1 < 7; ++i) flips += (sung[i + 1].key - sung[i].key) * (bass[i + 1].key - bass[i].key) < 0;
    CHECK_MSG (flips == 0, "%d contour flips: 58 50 58 -> %d %d %d", flips, bass[0].key, bass[1].key, bass[2].key);
}

// =========================================================================================
// 2. Musical mode and edits
// =========================================================================================
TEST ("musical: bass keys are the musical keys moved by octaves (still in the scale); timing is the quantised timing")
{
    // Detuned singing around A4 in C major: 69.4, 71.6 (-> 72), 66.4 (-> 67 or 65), 64.2, 62.7 ...
    const auto t = takeOf ({ { 0.21, 0.30, 69.4 }, { 0.58, 0.20, 71.6 }, { 0.83, 0.35, 66.4 }, { 1.30, 0.40, 64.2 }, { 1.80, 0.25, 62.7 }, { 2.2, 0.5, 61.4 } });
    MidiExportOptions m;
    m.mode = MidiExportOptions::Mode::musical;
    m.scale = { Scale::Type::major, 0 };
    m.bpm = 120.0;
    const auto sung = midiOf (t, m);
    const auto bass = midiOf (t, bassOf (m));
    CHECK_MSG (sung.size() == bass.size() && ! bass.empty(), "%zu sung, %zu bass", sung.size(), bass.size());
    if (sung.size() != bass.size()) return;
    for (size_t i = 0; i < bass.size(); ++i)
    {
        CHECK_MSG ((sung[i].key - bass[i].key) % 12 == 0 && m.scale.contains (bass[i].key) && bass[i].key >= 28 && bass[i].key <= 55,
                   "note %zu: %d -> %d", i, sung[i].key, bass[i].key);
        CHECK_MSG (std::abs (bass[i].start - sung[i].start) < 1e-9, "note %zu start %.4f vs %.4f", i, bass[i].start, sung[i].start);
        CHECK_MSG (std::abs (std::fmod (bass[i].start + 1e-9, 0.125)) < 1e-6, "note %zu not on the grid: %.4f", i, bass[i].start);
        CHECK (bass[i].bends.empty() && bass[i].velocity == sung[i].velocity);
    }
    const auto f = readSmf (writeMidiFile (bass, bassOf (m)));
    CHECK_MSG (f.error.empty() && f.bends == 0 && f.rpnCcs == 0 && f.maxPoly == 1, "%s bends %d rpn %d poly %d", f.error.c_str(), f.bends, f.rpnCcs, f.maxPoly);
}

TEST ("edits: pitch shift applies before the octave mapping; muted notes stay out (also of the median); moves follow")
{
    auto t = takeOf ({ { 0.2, 0.3, 60 }, { 0.6, 0.3, 64 }, { 1.0, 0.3, 67 }, { 1.4, 0.3, 72 }, { 1.8, 0.3, 84 } });
    const auto ref = midiOf (t, bassOf());
    CHECK (ref.size() == 5);

    auto shifted = t;
    shifted.notes[1].pitchShift = 7.0; // 64 -> 71
    const auto s = midiOf (shifted, bassOf());
    CHECK_MSG (s.size() == 5 && (s[1].key - 71) % 12 == 0 && s[1].key >= 28 && s[1].key <= 55, "shifted note -> %d", s.size() == 5 ? s[1].key : -1);

    auto muted = t;
    muted.notes[0].muted = muted.notes[1].muted = true; // remaining 67 72 84: median 72 -> shift -36
    const auto m = midiOf (muted, bassOf());
    CHECK_MSG (m.size() == 3 && m[0].key == 31 && m[1].key == 36 && m[2].key == 48 && m[0].start > 0.9,
               "muted: %zu notes, first at %.2f key %d", m.size(), m.empty() ? -1.0 : m[0].start, m.empty() ? -1 : m[0].key);
    auto allMuted = t;
    for (auto& n : allMuted.notes) n.muted = true;
    CHECK (midiOf (allMuted, bassOf()).empty());
    const auto empty = readSmf (writeMidiFile (midiOf (allMuted, bassOf()), bassOf()));
    CHECK_MSG (empty.error.empty() && empty.notes.empty() && empty.rpnCcs == 0, "all muted file: %s", empty.error.c_str());

    auto moved = t;
    NoteOps::moveTime (moved.notes, { moved.notes[2].id }, (int64_t) (0.05 * 44100), moved.len, 1024); // 1.0 -> 1.05
    const auto mv = midiOf (moved, bassOf());
    const auto mvSung = midiOf (moved);
    CHECK (mv.size() == 5 && mvSung.size() == 5);
    if (mv.size() == 5 && mvSung.size() == 5)
    {
        CHECK_MSG (std::abs (mv[2].start - mvSung[2].start) < 1e-9 && mvSung[2].start > 1.04, "moved start %.3f / %.3f", mv[2].start, mvSung[2].start);
        // Bass keeps the move; gaps around it are 0.15 / 0.05 s: the 0.05 s one is closed.
        CHECK_MSG (std::abs (mv[2].end - mv[3].start) < 1e-9 || mv[3].start - mvSung[2].end >= 0.08, "gap after moved note: %.3f", mv[3].start - mv[2].end);
    }
}

// =========================================================================================
// 3. Legato, blips
// =========================================================================================
TEST ("legato: random takes - never overlaps, never closes a gap >= 80 ms, closes every gap < 80 ms, starts unchanged")
{
    std::mt19937 rng (348);
    std::uniform_real_distribution<double> gap (0.0, 0.2), dur (0.01, 0.6), pitch (40.0, 80.0);
    int closed = 0, kept = 0;
    for (int run = 0; run < 1500; ++run)
    {
        std::vector<N> ns;
        double t = 0.1;
        const int count = 1 + (int) (rng() % 25);
        for (int k = 0; k < count; ++k)
        {
            const double d = dur (rng);
            ns.push_back ({ t, d, pitch (rng) });
            t += d + std::max (0.012, gap (rng)); // > 2 hops so the notes are distinct
        }
        auto take = takeOf (ns);
        if (run % 3 == 1 && take.notes.size() > 2) // timing edits too
            NoteOps::moveTime (take.notes, { take.notes[1].id }, (int64_t) ((gap (rng) - 0.1) * 44100), take.len, 441);
        auto sung = midiOf (take);
        const auto o = bassOf();
        const auto bass = midiOf (take, o);
        // Oracle (after the QA S6 P2/P3 fixes): keep notes sung >= 60 ms; legato follows the sung gaps. A kept note runs
        // on through every following note (dropped blips included) reached by sung gaps < 80 ms: to the next kept
        // note's start if it reaches it, else to the end of the last blip it reaches.
        std::vector<MidiNote> want;
        for (size_t i = 0; i < sung.size(); ++i)
        {
            if (sung[i].end - sung[i].start < 0.06) continue;
            MidiNote w = sung[i];
            for (size_t j = i + 1; j < sung.size() && sung[j].start - sung[j - 1].end < 0.08; ++j)
            {
                if (sung[j].end - sung[j].start >= 0.06) { w.end = sung[j].start; break; }
                w.end = std::max (w.end, sung[j].end);
            }
            want.push_back (w);
        }
        if (want.size() != bass.size()) { CHECK_MSG (false, "run %d: %zu notes, want %zu", run, bass.size(), want.size()); continue; }
        for (size_t i = 0; i < bass.size(); ++i)
        {
            CHECK (std::abs (bass[i].start - want[i].start) < 1e-12);
            CHECK (bass[i].velocity == want[i].velocity && bass[i].bends.empty());
            CHECK_MSG (std::abs (bass[i].end - want[i].end) < 1e-12, "run %d note %zu: end %.4f, want %.4f", run, i, bass[i].end, want[i].end);
            if (i + 1 < bass.size())
            {
                CHECK_MSG (bass[i].end <= bass[i + 1].start + 1e-12, "run %d: overlap at %zu", run, i);
                const double g = bass[i + 1].start - bass[i].end;
                CHECK_MSG (g <= 0.0 || g >= 0.08 - 1e-12, "run %d: gap %.4f left open at %zu", run, g, i);
                (g <= 0.0 ? closed : kept)++;
            }
        }
        const auto f = readSmf (writeMidiFile (bass, o));
        CHECK_MSG (f.error.empty() && f.maxPoly <= 1 && f.bends == 0 && f.rpnCcs == 0 && f.notes.size() == bass.size(),
                   "run %d: %s poly %d", run, f.error.c_str(), f.maxPoly);
    }
    std::printf ("    %d gaps closed, %d kept\n", closed, kept);
}

TEST ("musical: random takes (QA S6 re-check) - bass is the faithful bass quantised: no blips, legato kept, starts on snapped kept starts")
{
    std::mt19937 rng (3486);
    std::uniform_real_distribution<double> gap (0.0, 0.2), dur (0.01, 0.6), pitch (40.0, 80.0);
    int contiguous = 0;
    for (int run = 0; run < 1200; ++run)
    {
        std::vector<N> ns;
        double t = 0.1;
        const int count = 1 + (int) (rng() % 25);
        for (int k = 0; k < count; ++k)
        {
            const double d = dur (rng);
            ns.push_back ({ t, d, pitch (rng) });
            t += d + std::max (0.012, gap (rng));
        }
        const auto take = takeOf (ns);
        MidiExportOptions m;
        m.mode = MidiExportOptions::Mode::musical; // chromatic: musical keys are the faithful keys
        m.bpm = 90.0 + (run % 5) * 20.0;
        m.quantiseStrength = run % 3 == 0 ? 0.0 : run % 3 == 1 ? 0.5 : 1.0;
        const double grid = m.gridBeats * 60.0 / m.bpm;
        auto snap = [&] (double x) { return x + m.quantiseStrength * (std::round (x / grid) * grid - x); };
        const auto sung = midiOf (take);
        const auto fb = midiOf (take, bassOf());
        const auto mb = midiOf (take, bassOf (m));
        if (m.quantiseStrength == 0.0)
        {
            bool same = fb.size() == mb.size();
            for (size_t i = 0; same && i < mb.size(); ++i) same = fb[i].start == mb[i].start && fb[i].end == mb[i].end && fb[i].key == mb[i].key;
            CHECK_MSG (same, "run %d: strength 0 musical bass differs from faithful bass", run);
            continue;
        }
        CHECK_MSG (mb.size() <= fb.size(), "run %d: %zu musical bass notes > %zu faithful", run, mb.size(), fb.size());
        for (size_t i = 0; i < mb.size(); ++i)
        {
            const MidiNote* src = nullptr; // the faithful bass note it came from
            for (auto& f : fb) if (std::abs (snap (f.start) - mb[i].start) < 1e-9) src = &f; // the last one: quantise drops the earlier of two on one grid point
            CHECK_MSG (src != nullptr, "run %d note %zu: start %.4f is not a snapped kept start", run, i, mb[i].start);
            CHECK (mb[i].key >= 28 && mb[i].key <= 55 && mb[i].bends.empty());
            if (src != nullptr)
            {
                const auto& s = *std::find_if (sung.begin(), sung.end(), [&] (auto& x) { return x.start == src->start; });
                CHECK_MSG (s.end - s.start >= 0.06, "run %d: a sung blip (%.3f s) is exported", run, s.end - s.start);
                CHECK ((mb[i].key - s.key) % 12 == 0);
            }
            if (i + 1 < mb.size())
            {
                CHECK_MSG (mb[i].end <= mb[i + 1].start + 1e-9, "run %d: overlap at %zu", run, i);
                // two faithful-bass neighbours joined by legato stay joined after quantise
                for (size_t k = 0; src != nullptr && k + 1 < fb.size(); ++k)
                    if (&fb[k] == src && fb[k].end == fb[k + 1].start && std::abs (snap (fb[k + 1].start) - mb[i + 1].start) < 1e-9)
                    {
                        CHECK_MSG (std::abs (mb[i].end - mb[i + 1].start) < 1e-9, "run %d: legato pair %zu split by quantise (%.4f)", run, i, mb[i + 1].start - mb[i].end);
                        ++contiguous;
                    }
            }
        }
        const auto f = readSmf (writeMidiFile (mb, bassOf (m)));
        CHECK_MSG (f.error.empty() && f.maxPoly <= 1 && f.bends == 0 && f.notes.size() == mb.size(), "run %d: %s", run, f.error.c_str());
    }
    std::printf ("    %d legato pairs checked after quantise\n", contiguous);
}

TEST ("legato: same key repeated with a closed gap - note-off then note-on at one tick, no stuck or overlapping note")
{
    // 60, 60 (after the shift both are 36) with a 30 ms gap, then 72 -> 48.
    const auto t = takeOf ({ { 0.2, 0.3, 60 }, { 0.53, 0.3, 60 }, { 0.86, 0.3, 72 } });
    const auto o = bassOf();
    const auto bass = midiOf (t, o);
    CHECK (bass.size() == 3 && bass[0].key == 36 && bass[1].key == 36 && bass[2].key == 48);
    const auto f = readSmf (writeMidiFile (bass, o));
    CHECK_MSG (f.error.empty() && f.notes.size() == 3 && f.maxPoly == 1, "%s, %zu notes, poly %d", f.error.c_str(), f.notes.size(), f.maxPoly);
    if (f.notes.size() == 3) CHECK (f.notes[0].off == f.notes[1].on && f.notes[1].off == f.notes[2].on);
    // juce::MidiFile pairs them the same way
    juce::MidiFile mf;
    const auto bytes = writeMidiFile (bass, o);
    juce::MemoryInputStream in (bytes.data(), bytes.size(), false);
    CHECK (mf.readFrom (in));
    auto seq = *mf.getTrack (0);
    seq.updateMatchedPairs();
    int paired = 0;
    for (auto* e : seq) if (e->message.isNoteOn() && e->noteOffObject != nullptr) ++paired;
    CHECK (paired == 3);
}

TEST ("blips: < 60 ms dropped, >= 60 ms kept; only-blip take gives a valid empty file; velocities unchanged")
{
    const auto t = takeOf ({ { 0.2, 0.05, 60 }, { 0.4, 0.059, 62 }, { 0.6, 0.0615, 64, 0.05f }, { 0.9, 0.3, 65 } });
    const auto sung = midiOf (t);
    const auto bass = midiOf (t, bassOf());
    CHECK_MSG (sung.size() == 4 && bass.size() == 2, "%zu sung, %zu bass", sung.size(), bass.size());
    if (bass.size() == 2 && sung.size() == 4)
        CHECK (bass[0].velocity == sung[2].velocity && bass[1].velocity == sung[3].velocity && bass[0].velocity < bass[1].velocity);

    const auto blips = takeOf ({ { 0.2, 0.03, 60 }, { 0.4, 0.04, 62 }, { 0.6, 0.05, 64 } });
    CHECK (midiOf (blips).size() == 3);
    const auto none = midiOf (blips, bassOf());
    CHECK (none.empty());
    const auto f = readSmf (writeMidiFile (none, bassOf()));
    CHECK_MSG (f.error.empty() && f.notes.empty() && f.bends == 0, "only blips: %s", f.error.c_str());
    juce::MidiFile mf;
    const auto bytes = writeMidiFile (none, bassOf());
    juce::MemoryInputStream in (bytes.data(), bytes.size(), false);
    CHECK (mf.readFrom (in) && mf.getNumTracks() == 1);

    // Empty take / no notes
    Take empty = takeOf ({});
    CHECK (midiOf (empty, bassOf()).empty());
}

TEST ("blips: a dropped blip between two legato notes - report the hole left behind")
{
    // A, 30 ms gap, 50 ms blip, 30 ms gap, C: every sung gap is < 80 ms, but after the blip goes the gap is 110 ms.
    const auto t = takeOf ({ { 0.2, 0.40, 57 }, { 0.63, 0.05, 59 }, { 0.71, 0.40, 60 } });
    const auto bass = midiOf (t, bassOf());
    CHECK (bass.size() == 2);
    if (bass.size() == 2)
        std::printf ("    hole after dropped blip: %.0f ms (as sung: 30 + 50 + 30 ms)\n", (bass[1].start - bass[0].end) * 1000.0);
}

TEST ("defect (P3): a blip dropped between two legato notes leaves a rest the legato rule would have closed")
{
    const auto t = takeOf ({ { 0.2, 0.40, 57 }, { 0.63, 0.05, 59 }, { 0.71, 0.40, 60 } });
    const auto bass = midiOf (t, bassOf());
    CHECK_MSG (bass.size() == 2 && std::abs (bass[0].end - bass[1].start) < 1e-9, "rest of %.0f ms where the singer never stopped",
               bass.size() == 2 ? (bass[1].start - bass[0].end) * 1000.0 : -1.0);
}

TEST ("musical: blips in Musical mode - report whether the 60 ms filter still drops them after quantise")
{
    MidiExportOptions m;
    m.mode = MidiExportOptions::Mode::musical;
    m.bpm = 120.0;
    const auto t = takeOf ({ { 0.0, 0.48, 60 }, { 0.52, 0.04, 62 }, { 0.6, 0.4, 64 } });
    const auto bass = midiOf (t, bassOf (m));
    std::printf ("    Musical bass: %zu notes:", bass.size());
    for (auto& n : bass) std::printf (" [%.3f-%.3f k%d]", n.start, n.end, n.key);
    std::printf ("\n");
}

TEST ("defect (P2): in Musical mode quantise stretches a 40 ms blip to a full grid step before the 60 ms filter, so it is exported")
{
    MidiExportOptions m;
    m.mode = MidiExportOptions::Mode::musical;
    m.bpm = 120.0;
    const auto t = takeOf ({ { 0.0, 0.48, 60 }, { 0.52, 0.04, 62 }, { 0.6, 0.4, 64 } });
    const auto faithful = midiOf (t, bassOf());
    const auto musical = midiOf (t, bassOf (m));
    CHECK_MSG (faithful.size() == 2 && musical.size() == 2, "faithful bass %zu notes, musical bass %zu notes (the 40 ms blip survives as a 16th)",
               faithful.size(), musical.size());
}

// =========================================================================================
// 4. Plugin: export, Hear MIDI, state, editor
// =========================================================================================
TEST ("plugin: exportMidi faithful/musical in bass - keys in range, octaves of as-sung, no bends, no RPN, monophonic")
{
    const double sr = 44100.0;
    const auto f = wavOf (five (sr), sr, "five.wav");
    Head head;
    CantorAudioProcessor p;
    if (! ready (p, head, &f, sr)) { CHECK_MSG (false, "no take"); return; }
    p.setScale ({ Scale::Type::major, 0 });
    for (bool musical : { false, true })
    {
        p.setMidiInstrument (MidiInstrument::asSung);
        const auto sung = readSmf (p.exportMidi (musical));
        p.setMidiInstrument (MidiInstrument::bass);
        const auto bass = readSmf (p.exportMidi (musical));
        CHECK_MSG (sung.error.empty() && bass.error.empty() && sung.notes.size() == 5 && bass.notes.size() == 5,
                   "musical %d: %s / %s, %zu / %zu notes", (int) musical, sung.error.c_str(), bass.error.c_str(), sung.notes.size(), bass.notes.size());
        CHECK_MSG (sung.bends > 0 && bass.bends == 0 && bass.rpnCcs == 0 && bass.maxPoly == 1, "musical %d: bends %d / %d, rpn %d", (int) musical, sung.bends, bass.bends, bass.rpnCcs);
        if (bass.notes.size() == 5 && sung.notes.size() == 5)
            for (size_t i = 0; i < 5; ++i)
                CHECK_MSG ((sung.notes[i].key - bass.notes[i].key) == 24 && bass.notes[i].vel == sung.notes[i].vel,
                           "musical %d note %zu: %d -> %d", (int) musical, i, sung.notes[i].key, bass.notes[i].key);
    }
    p.setMidiInstrument (MidiInstrument::asSung);
    p.releaseResources();
}

TEST ("hear midi: switching instrument changes the preview (timer only, no manual update); bass preview is the bend-free bass export")
{
    const double sr = 44100.0;
    const auto f = wavOf (five (sr), sr, "hear.wav");
    Head head;
    CantorAudioProcessor p;
    if (! ready (p, head, &f, sr)) { CHECK_MSG (false, "no take"); return; }
    const auto len = (int64_t) p.getTake()->audio.size() + (int64_t) sr;
    p.setMidiPreview (true, false);
    CHECK (p.waitForMidiPreview (5000));
    const auto sung = play (p, head, len);
    CHECK_MSG (maxDiff (sung, expectedSynth (p, MidiInstrument::asSung, false), (size_t) len) == 0.0f, "as-sung preview is not the as-sung export");

    p.setMidiInstrument (MidiInstrument::bass);
    pump (400); // the processor's timer notices the new key
    CHECK (p.waitForMidiPreview (5000));
    const auto bass = play (p, head, len);
    const auto want = expectedSynth (p, MidiInstrument::bass, false);
    CHECK_MSG (maxDiff (bass, want, (size_t) len) == 0.0f, "bass preview differs from the bass export's synth by %g", maxDiff (bass, want, (size_t) len));
    CHECK_MSG (maxDiff (bass, sung, (size_t) len) > 0.01f, "preview did not change when switching to bass");
    for (auto& n : processorNotes (p, MidiInstrument::bass, false)) CHECK (n.bends.empty() && n.key >= 28 && n.key <= 55);

    // musical + bass, then back to as sung
    p.setMidiPreview (true, true);
    CHECK (p.waitForMidiPreview (5000));
    CHECK_MSG (maxDiff (play (p, head, len), expectedSynth (p, MidiInstrument::bass, true), (size_t) len) == 0.0f, "musical bass preview");
    p.setMidiPreview (true, false);
    p.setMidiInstrument (MidiInstrument::asSung);
    pump (400);
    CHECK (p.waitForMidiPreview (5000));
    CHECK_MSG (maxDiff (play (p, head, len), sung, (size_t) len) == 0.0f, "back to as sung: preview is not the original");
    p.setMidiPreview (false, false);
    p.releaseResources();
}

TEST ("state: bass saved and restored; old projects, garbage values and restoring an old project over bass give as sung")
{
    const double sr = 44100.0;
    const auto f = wavOf (five (sr), sr, "state.wav");
    juce::MemoryBlock bassState;
    {
        Head head;
        CantorAudioProcessor p;
        if (! ready (p, head, &f, sr)) { CHECK_MSG (false, "no take"); return; }
        p.setMidiInstrument (MidiInstrument::bass);
        p.getStateInformation (bassState);
        p.releaseResources();
    }
    auto xml = juce::AudioProcessor::getXmlFromBinary (bassState.getData(), (int) bassState.getSize());
    CHECK (xml != nullptr && xml->getStringAttribute ("midiInstrument") == "bass");

    const juce::var garbage ("Bass"), empty ("");
    const auto old = withProperty (bassState, "midiInstrument", nullptr);
    struct Case { const char* name; juce::MemoryBlock state; MidiInstrument want; };
    for (auto& c : { Case { "bass", bassState, MidiInstrument::bass }, Case { "no property (old project)", old, MidiInstrument::asSung },
                     Case { "\"Bass\"", withProperty (bassState, "midiInstrument", &garbage), MidiInstrument::asSung },
                     Case { "\"\"", withProperty (bassState, "midiInstrument", &empty), MidiInstrument::asSung } })
    {
        Head head;
        CantorAudioProcessor q;
        setup (q, head, sr);
        q.setMidiInstrument (c.want == MidiInstrument::bass ? MidiInstrument::asSung : MidiInstrument::bass); // the opposite first
        q.setStateInformation (c.state.getData(), (int) c.state.getSize());
        CHECK_MSG (q.getMidiInstrument() == c.want, "%s: restored %d", c.name, (int) q.getMidiInstrument());
        // and the restored take exports accordingly
        settle (q);
        if (q.getTake() != nullptr)
            CHECK_MSG ((readSmf (q.exportMidi (false)).bends == 0) == (c.want == MidiInstrument::bass), "%s: export bends do not follow", c.name);
        q.releaseResources();
    }
}

TEST ("editor: instrument box and Bend box follow the state on open, on change, and on a restore with the editor open")
{
    const double sr = 44100.0;
    const auto f = wavOf (five (sr), sr, "editor.wav");
    Head head;
    CantorAudioProcessor p;
    if (! ready (p, head, &f, sr)) { CHECK_MSG (false, "no take"); return; }
    juce::MemoryBlock sungState, bassState;
    p.getStateInformation (sungState);
    p.setMidiInstrument (MidiInstrument::bass);
    p.getStateInformation (bassState);

    std::unique_ptr<juce::AudioProcessorEditor> ed (p.createEditor());
    ed->setSize (1400, 700);
    ed->setVisible (true);
    auto* inst = comboStarting (*ed, "As sung");
    auto* bend = comboStarting (*ed, "Bend 2 st");
    if (inst == nullptr || bend == nullptr) { CHECK_MSG (false, "no instrument or bend box"); return; }
    CHECK_MSG (inst->getSelectedId() == 2 && ! bend->isEnabled(), "open with bass: instrument %d, bend enabled %d", inst->getSelectedId(), (int) bend->isEnabled());
    CHECK (inst->getItemText (1) == "Hum-to-Bass");
    CHECK_MSG (inst->isVisible() && ! inst->getBounds().isEmpty() && ! inst->getBounds().intersects (bend->getBounds()), "instrument box not laid out");

    inst->setSelectedId (1, juce::sendNotificationSync);
    CHECK (p.getMidiInstrument() == MidiInstrument::asSung && bend->isEnabled());
    inst->setSelectedId (2, juce::sendNotificationSync);
    CHECK (p.getMidiInstrument() == MidiInstrument::bass && ! bend->isEnabled());

    // restore an as-sung project with the editor open
    p.setStateInformation (sungState.getData(), (int) sungState.getSize());
    settle (p);
    pump (200);
    CHECK_MSG (p.getMidiInstrument() == MidiInstrument::asSung && inst->getSelectedId() == 1 && bend->isEnabled(),
               "after restoring as sung: proc %d, box %d, bend enabled %d", (int) p.getMidiInstrument(), inst->getSelectedId(), (int) bend->isEnabled());
    p.setStateInformation (bassState.getData(), (int) bassState.getSize());
    settle (p);
    pump (200);
    CHECK_MSG (inst->getSelectedId() == 2 && ! bend->isEnabled(), "after restoring bass: box %d, bend enabled %d", inst->getSelectedId(), (int) bend->isEnabled());

    // narrow editor: the toolbar still shows the instrument box
    ed->setSize (900, 600);
    CHECK_MSG (inst->getRight() <= ed->getWidth() && inst->getWidth() > 40, "900 px: instrument box at %s", inst->getBounds().toString().toRawUTF8());
    ed.reset();
    p.setMidiInstrument (MidiInstrument::asSung);
    p.releaseResources();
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
        c.fn();
        std::printf ("%s %s\n", cantor_test::failures() == before ? "[ OK ]" : "[FAIL]", c.name);
        std::fflush (stdout);
        ++run;
    }
    scratch().deleteRecursively();
    std::printf ("%d tests, %d failed checks\n", run, cantor_test::failures());
    return cantor_test::failures() == 0 && run > 0 ? 0 : 1;
}
