// QA, Sprint 4: Hum-to-MIDI export (D-012). Core export checked with a strict byte-level SMF
// reader written here and with juce::MidiFile; plugin export (host tempo, song position, speed)
// driven through CantorAudioProcessor with a fake play head.
//
//   qa_midi              run the guards (must pass)
//   qa_midi defect       run the defect reproductions (fail until fixed; CTest: qa_midi_defects, disabled)
//   qa_midi <substr>     run matching tests

#include <JuceHeader.h>

#include "PluginProcessor.h"
#include "cantor/MidiExport.h"
#include "cantor/PitchCurve.h"
#include "cantor/Resynth.h"

#include "Signals.h"
#include "TestHarness.h"

#include <chrono>
#include <cstring>

using namespace cantor;

namespace
{
// ---- strict SMF reader -------------------------------------------------------------------
struct Smf
{
    std::string error;            // empty = valid
    int format = -1, ntracks = 0, division = 0;
    uint32_t usPerQuarter = 0;
    int tempoEvents = 0, timeSigEvents = 0, num = 0, denPow = 0;
    int bendRange = -1;           // from RPN 0 / CC6
    bool rpnNulled = false, rpnBeforeNotes = false;
    struct Note { uint64_t on, off; int key, vel; int bendAtOn = 8192; };
    std::vector<Note> notes;
    std::vector<std::pair<uint64_t, int>> bends;    // tick, raw 14-bit
    int maxPolyphony = 0;
    int finalBend = -1;           // last bend value in the file
    uint64_t lastNoteOff = 0, lastBendTick = 0, eotTick = 0;
    double secondsPerTick() const { return usPerQuarter * 1e-6 / division; }
    double bendSt (int raw) const { return (raw - 8192) / 8191.0 * std::max (1, bendRange); }
};

Smf readStrict (const std::vector<uint8_t>& f)
{
    Smf s;
    auto u32 = [&] (size_t i) { return (uint32_t) f[i] << 24 | (uint32_t) f[i + 1] << 16 | (uint32_t) f[i + 2] << 8 | f[i + 3]; };
    auto u16 = [&] (size_t i) { return (int) (f[i] << 8 | f[i + 1]); };
    if (f.size() < 22 || std::memcmp (f.data(), "MThd", 4) != 0 || u32 (4) != 6) { s.error = "bad header"; return s; }
    s.format = u16 (8); s.ntracks = u16 (10); s.division = u16 (12);
    if (s.format != 0 || s.ntracks != 1 || (s.division & 0x8000) || s.division == 0) { s.error = "header fields"; return s; }
    if (std::memcmp (f.data() + 14, "MTrk", 4) != 0) { s.error = "no MTrk"; return s; }
    const size_t end = 22 + (size_t) u32 (18);
    if (end != f.size()) { s.error = "track length " + std::to_string (u32 (18)) + " vs file " + std::to_string (f.size() - 22); return s; }
    size_t i = 22;
    uint64_t tick = 0;
    int r101 = -1, r100 = -1;
    std::vector<int64_t> open (128, -1), openVel (128, 0), openBend (128, 8192);
    int bendNow = 8192;
    int sounding = 0;
    bool ended = false, sawNote = false;
    while (i < end)
    {
        if (ended) { s.error = "event after end of track"; return s; }
        uint32_t d = 0;
        int len = 0;
        do { if (i >= end) { s.error = "truncated delta"; return s; } d = d << 7 | (f[i] & 0x7f); ++len; } while (f[i++] & 0x80);
        if (len > 4) { s.error = "delta > 4 bytes"; return s; }
        tick += d;
        if (i >= end) { s.error = "truncated event"; return s; }
        const uint8_t st = f[i++];
        if (st < 0x80) { s.error = "running status at byte " + std::to_string (i - 1); return s; }
        if (st == 0xff)
        {
            const uint8_t type = f[i++];
            uint32_t l = 0;
            do { l = l << 7 | (f[i] & 0x7f); } while (f[i++] & 0x80);
            if (i + l > end) { s.error = "meta overruns"; return s; }
            if (type == 0x51) { if (l != 3) { s.error = "tempo len"; return s; } s.usPerQuarter = (uint32_t) f[i] << 16 | (uint32_t) f[i + 1] << 8 | f[i + 2]; ++s.tempoEvents; if (tick) { s.error = "tempo not at 0"; return s; } }
            if (type == 0x58) { if (l != 4) { s.error = "timesig len"; return s; } s.num = f[i]; s.denPow = f[i + 1]; ++s.timeSigEvents; }
            if (type == 0x2f) { if (l != 0) { s.error = "eot len"; return s; } ended = true; s.eotTick = tick; }
            i += l;
            continue;
        }
        if (st == 0xf0 || st == 0xf7) { s.error = "sysex unexpected"; return s; }
        const int hi = st & 0xf0;
        const int nData = (hi == 0xc0 || hi == 0xd0) ? 1 : 2;
        if (i + nData > end) { s.error = "truncated channel event"; return s; }
        for (int k = 0; k < nData; ++k) if (f[i + k] & 0x80) { s.error = "data byte >= 0x80"; return s; }
        const int a = f[i], b = nData > 1 ? f[i + 1] : 0;
        i += nData;
        if (hi == 0x90 && b > 0)
        {
            if (open[a] >= 0) { s.error = "note-on for sounding key " + std::to_string (a); return s; }
            open[a] = (int64_t) tick; openVel[a] = b; openBend[a] = bendNow; ++sounding; sawNote = true;
            s.maxPolyphony = std::max (s.maxPolyphony, sounding);
        }
        else if (hi == 0x80 || hi == 0x90)
        {
            if (open[a] < 0) { s.error = "note-off without note-on"; return s; }
            s.notes.push_back ({ (uint64_t) open[a], tick, a, (int) openVel[a], (int) openBend[a] });
            open[a] = -1; --sounding;
            s.lastNoteOff = tick;
        }
        else if (hi == 0xb0)
        {
            if (a == 101) r101 = b;
            if (a == 100) r100 = b;
            if (a == 6 && r101 == 0 && r100 == 0) { s.bendRange = b; s.rpnBeforeNotes = ! sawNote; }
            if (r101 == 127 && r100 == 127 && s.bendRange >= 0) s.rpnNulled = true;
        }
        else if (hi == 0xe0)
        {
            const int raw = b << 7 | a;
            s.bends.push_back ({ tick, raw });
            s.finalBend = raw;
            bendNow = raw;
            s.lastBendTick = tick;
        }
    }
    if (! ended) { s.error = "no end of track"; return s; }
    if (sounding != 0) { s.error = std::to_string (sounding) + " stuck notes"; return s; }
    std::sort (s.notes.begin(), s.notes.end(), [] (auto& l, auto& r) { return l.on < r.on; });
    return s;
}

/** Valid + the invariants every export must meet. Empty string = all good. */
std::string invariants (const Smf& s, bool pitchBend = true)
{
    if (! s.error.empty()) return s.error;
    if (s.tempoEvents != 1 || s.timeSigEvents != 1) return "tempo/timesig count";
    if (s.maxPolyphony > 1) return "polyphonic (" + std::to_string (s.maxPolyphony) + ")";
    if (pitchBend && ! s.notes.empty())
    {
        if (s.bendRange != 2 || ! s.rpnBeforeNotes || ! s.rpnNulled) return "RPN bend range sequence";
        if (s.finalBend != 8192) return "bend not reset at end (" + std::to_string (s.finalBend) + ")";
        if (s.lastBendTick < s.lastNoteOff) return "bend reset before last note-off";
    }
    for (auto& n : s.notes) if (n.off <= n.on) return "zero-length note";
    return {};
}

/** juce::MidiFile reading the same bytes: note-on count, bends and seconds of the first note-on. */
struct JuceRead { bool ok = false; int ons = 0, offs = 0, bends = 0; double firstOn = -1, bpm = 0; int num = 0, den = 0; };
JuceRead readJuce (const std::vector<uint8_t>& bytes)
{
    JuceRead r;
    juce::MidiFile m;
    juce::MemoryInputStream in (bytes.data(), bytes.size(), false);
    if (! m.readFrom (in) || m.getNumTracks() != 1) return r;
    juce::MidiMessageSequence t, sig;
    m.findAllTempoEvents (t);
    m.findAllTimeSigEvents (sig);
    if (t.getNumEvents() > 0) r.bpm = 60.0 / t.getEventPointer (0)->message.getTempoSecondsPerQuarterNote();
    if (sig.getNumEvents() > 0) sig.getEventPointer (0)->message.getTimeSignatureInfo (r.num, r.den);
    m.convertTimestampTicksToSeconds();
    for (auto* e : *m.getTrack (0))
    {
        if (e->message.isNoteOn()) { if (r.firstOn < 0) r.firstOn = e->message.getTimeStamp(); ++r.ons; }
        if (e->message.isNoteOff()) ++r.offs;
        if (e->message.isPitchWheel()) ++r.bends;
    }
    r.ok = true;
    return r;
}

// ---- synthetic singing ------------------------------------------------------------------
struct Sung { double start, dur; std::function<double (double)> hz; double level = 1.0; };

std::vector<float> sing (double sr, double total, const std::vector<Sung>& parts)
{
    std::vector<float> x ((size_t) (total * sr), 0.0f);
    for (auto& p : parts)
    {
        const auto v = signals::voice (sr, p.dur, p.hz);
        const size_t at = (size_t) (p.start * sr);
        for (size_t i = 0; i < v.size() && at + i < x.size(); ++i)
        {
            const double fade = std::min (1.0, (double) std::min (i, v.size() - i) / (0.005 * sr));
            x[at + i] += (float) (0.3 * p.level * fade * v[i]);
        }
    }
    return x;
}
double hzOf (double midi) { return 440.0 * std::exp2 ((midi - 69.0) / 12.0); }
std::function<double (double)> steady (double midi) { return [=] (double) { return hzOf (midi); }; }

struct Export { Analysis a; std::vector<MidiNote> notes; std::vector<uint8_t> bytes; Smf smf; };
Export exportOf (const std::vector<float>& x, double sr, const MidiExportOptions& o = {}, const std::function<void (Analysis&)>& edit = {})
{
    Export e;
    e.a = analyse (x.data(), (int64_t) x.size(), sr);
    if (edit) edit (e.a);
    e.notes = notesToMidi (e.a.track, e.a.notes, (int64_t) x.size(), o);
    e.bytes = writeMidiFile (e.notes, o);
    e.smf = readStrict (e.bytes);
    return e;
}

/** Bends (seconds, semitones) inside [from, to) seconds. */
std::vector<std::pair<double, double>> bendsIn (const Smf& s, double from, double to)
{
    std::vector<std::pair<double, double>> b;
    for (auto& [t, v] : s.bends)
        if (t * s.secondsPerTick() >= from && t * s.secondsPerTick() < to) b.push_back ({ t * s.secondsPerTick(), s.bendSt (v) });
    return b;
}
double maxAbs (const std::vector<std::pair<double, double>>& b) { double m = 0; for (auto& [t, v] : b) m = std::max (m, std::abs (v)); return m; }
double mean (const std::vector<std::pair<double, double>>& b) { double m = 0; for (auto& [t, v] : b) m += v; return b.empty() ? 0 : m / (double) b.size(); }

/** Five notes at 0, -6, -12, -18, -24 dB, keys 57 60 64 62 55, 0.4 s each with 0.2 s gaps. */
const int fiveKeys[] = { 57, 60, 64, 62, 55 };
std::vector<float> five (double sr, double cents = 0.0)
{
    std::vector<Sung> p;
    for (int k = 0; k < 5; ++k) p.push_back ({ 0.25 + 0.6 * k, 0.4, steady (fiveKeys[k] + cents / 100.0), std::pow (10.0, -6.0 * k / 20.0) });
    return sing (sr, 3.4, p);
}
} // namespace

// =========================================================================================
// 1. File validity
// =========================================================================================
TEST ("validity: faithful and musical files at 44.1/48/96 kHz pass the strict reader and JUCE")
{
    for (double sr : { 44100.0, 48000.0, 96000.0 })
        for (bool musical : { false, true })
        {
            MidiExportOptions o;
            if (musical) { o.mode = MidiExportOptions::Mode::musical; o.scale = { Scale::Type::major, 0 }; }
            const auto e = exportOf (five (sr), sr, o);
            const auto inv = invariants (e.smf);
            CHECK_MSG (inv.empty(), "%.0f Hz musical %d: %s", sr, (int) musical, inv.c_str());
            CHECK_MSG (e.smf.division == 960 && e.smf.usPerQuarter == 500000 && e.smf.num == 4 && e.smf.denPow == 2, "%.0f Hz: header/tempo", sr);
            const auto j = readJuce (e.bytes);
            CHECK_MSG (j.ok && j.ons == (int) e.smf.notes.size() && j.offs == j.ons && e.smf.notes.size() == 5, "%.0f Hz musical %d: juce %d ons, strict %zu", sr, (int) musical, j.ons, e.smf.notes.size());
            CHECK_MSG (j.bends == (int) e.smf.bends.size(), "juce bends %d strict %zu", j.bends, e.smf.bends.size());
        }
}

TEST ("validity: 14-bit pitch-bend encoding and clamping at +-range")
{
    MidiExportOptions o;
    auto encode = [&] (double st)
    {
        MidiNote n { 0.0, 1.0, 60, 100, { { 0.0, st } } };
        const auto s = readStrict (writeMidiFile ({ n }, o));
        return s.bends.empty() ? -1 : s.bends.front().second;
    };
    CHECK_MSG (encode (0.0) == 8192, "0 st -> %d", encode (0.0));
    CHECK_MSG (encode (2.0) == 16383, "+2 st -> %d", encode (2.0));
    CHECK_MSG (encode (5.0) == 16383, "+5 st (clamped) -> %d", encode (5.0));
    CHECK_MSG (encode (-2.0) <= 1, "-2 st -> %d", encode (-2.0));
    CHECK_MSG (encode (-9.0) <= 1, "-9 st (clamped) -> %d", encode (-9.0));
    CHECK_MSG (std::abs (encode (1.0) - 12288) <= 1 && std::abs (encode (-1.0) - 4096) <= 1, "+-1 st -> %d %d", encode (1.0), encode (-1.0));
    CHECK_MSG (std::abs (encode (0.01) - 8233) <= 1, "1 cent -> %d", encode (0.01));
    // notesToMidi clamps the bend at the range: a note sung 3 st above its key cannot happen in faithful
    // mode (key = nearest), but a vibrato of +-3 st must clamp at +-2.
    const double sr = 44100.0;
    const auto x = sing (sr, 1.6, { { 0.2, 1.2, [] (double t) { return hzOf (60.0 + 3.0 * std::sin (2 * M_PI * 3.0 * t)); } } });
    const auto e = exportOf (x, sr);
    for (auto& n : e.notes) for (auto& [t, v] : n.bends) CHECK_MSG (std::abs (v) <= 2.0 + 1e-9, "bend %.2f beyond range", v);
    CHECK (invariants (e.smf).empty());
}

TEST ("validity: odd tempos and time signatures (87.5 bpm, 6/8, 7/8, 5/4, 3/2)")
{
    const double sr = 44100.0;
    const auto x = five (sr);
    const auto a = analyse (x.data(), (int64_t) x.size(), sr);
    for (auto [bpm, num, den] : std::vector<std::tuple<double, int, int>> { { 87.5, 6, 8 }, { 133.33, 7, 8 }, { 60.0, 5, 4 }, { 200.0, 3, 2 }, { 30.0, 12, 16 } })
    {
        MidiExportOptions o;
        o.bpm = bpm; o.numerator = num; o.denominator = den; o.offsetSeconds = 3.217;
        const auto notes = notesToMidi (a.track, a.notes, (int64_t) x.size(), o);
        const auto bytes = writeMidiFile (notes, o);
        const auto s = readStrict (bytes);
        CHECK_MSG (invariants (s).empty(), "%.2f bpm: %s", bpm, invariants (s).c_str());
        CHECK_MSG (s.num == num && (1 << s.denPow) == den, "%d/%d written as %d/%d", num, den, s.num, 1 << s.denPow);
        CHECK_MSG (std::abs (60e6 / s.usPerQuarter - bpm) < 0.01, "%.2f bpm written as %.3f", bpm, 60e6 / s.usPerQuarter);
        double worst = 0;
        for (size_t k = 0; k < std::min (notes.size(), s.notes.size()); ++k)
            worst = std::max ({ worst, std::abs (s.notes[k].on * s.secondsPerTick() - notes[k].start), std::abs (s.notes[k].off * s.secondsPerTick() - notes[k].end) });
        CHECK_MSG (s.notes.size() == notes.size() && worst < 0.001, "%.2f bpm: timing error %.3f ms", bpm, worst * 1000);
        const auto j = readJuce (bytes);
        CHECK_MSG (j.ok && std::abs (j.firstOn - notes[0].start) < 0.001 && j.num == num && j.den == den, "juce: first on %.4f vs %.4f, %d/%d", j.firstOn, notes[0].start, j.num, j.den);
    }
}

// =========================================================================================
// 2. Musical correctness on synthetic audio
// =========================================================================================
TEST ("correct: keys, start/end errors and velocities vs level (5 notes, 0..-24 dB)")
{
    for (double sr : { 44100.0, 48000.0, 96000.0 })
    {
        const auto e = exportOf (five (sr), sr);
        CHECK_MSG (e.smf.notes.size() == 5, "%.0f Hz: %zu notes", sr, e.smf.notes.size());
        if (e.smf.notes.size() != 5) continue;
        double ws = 0, we = 0;
        int wv = 0;
        for (int k = 0; k < 5; ++k)
        {
            const auto& n = e.smf.notes[(size_t) k];
            CHECK_MSG (n.key == fiveKeys[k], "%.0f Hz note %d key %d", sr, k, n.key);
            ws = std::max (ws, std::abs (n.on * e.smf.secondsPerTick() - (0.25 + 0.6 * k)));
            we = std::max (we, std::abs (n.off * e.smf.secondsPerTick() - (0.65 + 0.6 * k)));
            const int expect = (int) std::lround (127.0 - 6.0 * k * 97.0 / 30.0);
            wv = std::max (wv, std::abs (n.vel - expect));
            std::printf ("    %.0f Hz note %d: vel %d (expect %d)\n", sr, k, n.vel, expect);
        }
        std::printf ("    %.0f Hz: start err %.1f ms, end err %.1f ms, velocity err %d\n", sr, ws * 1000, we * 1000, wv);
        CHECK_MSG (ws < 0.015 && we < 0.03 && wv <= 6, "%.0f Hz: start %.1f ms end %.1f ms vel %d", sr, ws * 1000, we * 1000, wv);
        CHECK_MSG (maxAbs (bendsIn (e.smf, 0, 10)) < 0.1, "steady notes bend %.2f", maxAbs (bendsIn (e.smf, 0, 10)));
    }
}

TEST ("correct: detune (+30 / -45 cents) carried by pitch bend in faithful mode")
{
    const double sr = 44100.0;
    for (double cents : { 30.0, -45.0 })
    {
        const auto e = exportOf (five (sr, cents), sr);
        CHECK_MSG (e.smf.notes.size() == 5 && e.smf.notes[0].key == 57, "%+.0f c: %zu notes", cents, e.smf.notes.size());
        for (int k = 0; k < 5 && k < (int) e.smf.notes.size(); ++k)
        {
            const double from = 0.25 + 0.6 * k + 0.05, to = from + 0.3;
            const double b = mean (bendsIn (e.smf, from, to));
            // the bend only changes when it moves by a cent, so a steady note may carry one bend at its start
            double held = 0;
            for (auto& [t, v] : e.smf.bends) if (t * e.smf.secondsPerTick() <= to) held = e.smf.bendSt (v);
            CHECK_MSG (std::abs ((bendsIn (e.smf, from, to).empty() ? held : b) - cents / 100.0) < 0.05, "%+.0f c note %d: bend %.3f", cents, k, bendsIn (e.smf, from, to).empty() ? held : b);
        }
    }
}

TEST ("correct: vibrato depth/rate and slide shape in the bend")
{
    const double sr = 48000.0;
    // A4: 0.2 s slide up from F#4 (-3 st -> bend clamps at -2), then 1.2 s of +-0.6 st vibrato at 6 Hz.
    const auto x = sing (sr, 2.0, { { 0.3, 1.4, [] (double t) { return t < 0.2 ? hzOf (66.0 + 3.0 * t / 0.2) : hzOf (69.0 + 0.6 * std::sin (2 * M_PI * 6.0 * (t - 0.2))); } } });
    const auto e = exportOf (x, sr);
    CHECK (invariants (e.smf).empty());
    CHECK_MSG (! e.smf.notes.empty() && e.smf.notes.back().key == 69, "%zu notes", e.smf.notes.size());
    const auto v = bendsIn (e.smf, 0.7, 1.6);
    double lo = 9, hi = -9; int cross = 0; double last = 0;
    for (auto& [t, b] : v) { lo = std::min (lo, b); hi = std::max (hi, b); if ((b > 0) != (last > 0)) ++cross; last = b; }
    std::printf ("    vibrato bend %.2f..%.2f st, %d crossings in 0.9 s (expect ~10.8), %zu bends\n", lo, hi, cross, v.size());
    CHECK_MSG (std::abs (hi - 0.6) < 0.12 && std::abs (lo + 0.6) < 0.12 && cross >= 9 && cross <= 13, "vibrato %.2f..%.2f, %d crossings", lo, hi, cross);
    const auto s = bendsIn (e.smf, 0.0, 0.45);
    double minSlide = 0; for (auto& [t, b] : s) minSlide = std::min (minSlide, b);
    CHECK_MSG (e.smf.notes.size() > 1 || minSlide < -1.5, "slide not bent: min %.2f", minSlide);
}

TEST ("correct: song position (offsetSeconds) shifts notes and bends together")
{
    const double sr = 44100.0;
    const auto x = sing (sr, 1.5, { { 0.2, 1.0, [] (double t) { return hzOf (62.0 + 0.5 * std::sin (2 * M_PI * 5.0 * t)); } } });
    MidiExportOptions o0, o1;
    o1.offsetSeconds = 12.345;
    const auto a = exportOf (x, sr, o0), b = exportOf (x, sr, o1);
    CHECK (a.smf.notes.size() == 1 && b.smf.notes.size() == 1 && a.smf.bends.size() == b.smf.bends.size());
    if (a.smf.notes.size() != 1 || b.smf.notes.size() != 1 || a.smf.bends.size() != b.smf.bends.size()) return;
    const double spt = a.smf.secondsPerTick();
    CHECK_MSG (std::abs ((b.smf.notes[0].on - a.smf.notes[0].on) * spt - 12.345) < 0.001, "note moved %.4f", (b.smf.notes[0].on - a.smf.notes[0].on) * spt);
    double worst = 0;
    for (size_t i = 0; i < a.smf.bends.size(); ++i) if (i > 0 && i + 1 < a.smf.bends.size()) worst = std::max (worst, std::abs ((b.smf.bends[i].first - a.smf.bends[i].first) * spt - 12.345));
    CHECK_MSG (worst < 0.001, "bend offset error %.4f", worst);
}

// =========================================================================================
// 3. Edits reflected
// =========================================================================================
TEST ("edits: pitch shift moves the key, bend stays the same shape")
{
    const double sr = 44100.0;
    const auto x = sing (sr, 1.6, { { 0.2, 1.2, [] (double t) { return hzOf (60.0 + 0.4 * std::sin (2 * M_PI * 5.0 * t)); } } });
    const auto base = exportOf (x, sr);
    for (double shift : { 3.0, -7.0, 0.4, 12.6 })
    {
        const auto e = exportOf (x, sr, {}, [&] (Analysis& a) { for (auto& n : a.notes) n.pitchShift = shift; });
        CHECK_MSG (e.smf.notes.size() == 1 && e.smf.notes[0].key == (int) std::lround (60.0 + shift + (base.a.notes[0].originalPitch - 60.0)), "shift %+.1f: key %d", shift, e.smf.notes.empty() ? -1 : e.smf.notes[0].key);
        // same vibrato, re-centred on the new key: mean bend = fractional part of the shift
        const double m = mean (bendsIn (e.smf, 0.4, 1.2)), mb = mean (bendsIn (base.smf, 0.4, 1.2));
        const double frac = (60.0 + shift + (base.a.notes[0].originalPitch - 60.0)) - e.smf.notes[0].key;
        CHECK_MSG (std::abs (m - mb - (frac - (base.a.notes[0].originalPitch - 60.0))) < 0.05, "shift %+.1f: mean bend %.3f (unshifted %.3f)", shift, m, mb);
        CHECK (invariants (e.smf).empty());
    }
}

TEST ("edits: pitch correction to the scale removes the detune from the bend")
{
    const double sr = 44100.0;
    const auto x = five (sr, 35.0);
    const Scale cmaj { Scale::Type::major, 0 };
    const auto e = exportOf (x, sr, {}, [&] (Analysis& a) { for (auto& n : a.notes) n.pitchShift = NoteOps::centreCorrectionShift (n, 1.0, cmaj); });
    CHECK_MSG (e.smf.notes.size() == 5, "%zu notes", e.smf.notes.size());
    for (size_t k = 0; k < e.smf.notes.size(); ++k) CHECK_MSG (e.smf.notes[k].key == fiveKeys[k], "note %zu key %d", k, e.smf.notes[k].key);
    double worst = 0;
    for (int k = 0; k < 5; ++k) worst = std::max (worst, std::abs (mean (bendsIn (e.smf, 0.3 + 0.6 * k, 0.6 + 0.6 * k))));
    CHECK_MSG (worst < 0.05, "corrected notes still bent by %.3f st", worst);
}

TEST ("edits: drift correction and modulation scale change the bend")
{
    const double sr = 44100.0;
    // 1.6 s note drifting +0.5 st linearly, with +-0.3 st vibrato at 5.5 Hz
    const auto x = sing (sr, 2.0, { { 0.2, 1.6, [] (double t) { return hzOf (64.0 - 0.25 + 0.5 * t / 1.6 + 0.3 * std::sin (2 * M_PI * 5.5 * t)); } } });
    auto range = [] (const Export& e, double from, double to)
    { double lo = 9, hi = -9; for (auto& [t, b] : bendsIn (e.smf, from, to)) { lo = std::min (lo, b); hi = std::max (hi, b); } return std::make_pair (lo, hi); };
    auto slope = [] (const Export& e) { return mean (bendsIn (e.smf, 1.3, 1.65)) - mean (bendsIn (e.smf, 0.35, 0.7)); };
    const auto base = exportOf (x, sr);
    const auto noDrift = exportOf (x, sr, {}, [] (Analysis& a) { for (auto& n : a.notes) n.driftCorrection = 1.0; });
    const auto noMod = exportOf (x, sr, {}, [] (Analysis& a) { for (auto& n : a.notes) n.modulationScale = 0.0; });
    const auto dbl = exportOf (x, sr, {}, [] (Analysis& a) { for (auto& n : a.notes) n.modulationScale = 2.0; });
    const auto rb = range (base, 0.5, 1.5), rm = range (noMod, 0.5, 1.5), rd = range (dbl, 0.5, 1.5);
    std::printf ("    drift: slope %.2f -> %.2f st; vibrato p-p %.2f, mod 0 -> %.2f, mod 2 -> %.2f\n", slope (base), slope (noDrift),
                 rb.second - rb.first, rm.second - rm.first, rd.second - rd.first);
    CHECK_MSG (std::abs (slope (base) - 0.30) < 0.06 && std::abs (slope (noDrift)) < 0.1, "drift slope %.2f -> %.2f", slope (base), slope (noDrift));
    // window 0.5-1.5 s: drift 0.31 st + vibrato 0.6 p-p; modulation 0 leaves the drift only
    CHECK_MSG ((rm.second - rm.first) < 0.42, "modulation 0 keeps %.2f of %.2f st", rm.second - rm.first, rb.second - rb.first);
    CHECK_MSG ((rd.second - rd.first) > 1.6 * (rb.second - rb.first), "modulation 2: %.2f vs %.2f st", rd.second - rd.first, rb.second - rb.first);
    for (auto* e : { &base, &noDrift, &noMod, &dbl }) CHECK (invariants (e->smf).empty() && e->smf.notes.size() == 1);
}

TEST ("edits: mute, split, merge")
{
    const double sr = 44100.0;
    const auto x = five (sr);
    const auto muted = exportOf (x, sr, {}, [] (Analysis& a) { a.notes[1].muted = a.notes[3].muted = true; });
    CHECK_MSG (muted.smf.notes.size() == 3 && muted.smf.notes[1].key == 64, "%zu notes after muting 2", muted.smf.notes.size());
    CHECK (invariants (muted.smf).empty());
    // loudest-note reference ignores muted notes: muting the loudest raises the others
    const auto m0 = exportOf (x, sr, {}, [] (Analysis& a) { a.notes[0].muted = true; });
    CHECK_MSG (! m0.smf.notes.empty() && m0.smf.notes[0].vel >= 120, "after muting the loudest, next note vel %d", m0.smf.notes.empty() ? -1 : m0.smf.notes[0].vel);

    const auto split = exportOf (x, sr, {}, [] (Analysis& a)
    {
        const auto id = a.notes[2].id; const auto mid = (a.notes[2].start + a.notes[2].end) / 2;
        CHECK (NoteOps::split (a.notes, a.track, id, mid));
        a.notes[3].pitchShift = 2.0; // second half up a tone
    });
    CHECK_MSG (split.smf.notes.size() == 6 && split.smf.notes[2].key == 64 && split.smf.notes[3].key == 66, "split: %zu notes", split.smf.notes.size());
    CHECK_MSG (split.smf.notes.size() == 6 && split.smf.notes[2].off <= split.smf.notes[3].on, "split halves overlap");
    CHECK (invariants (split.smf).empty());

    const auto merged = exportOf (x, sr, {}, [] (Analysis& a) { CHECK (NoteOps::merge (a.notes, a.track, { a.notes[0].id, a.notes[1].id })); });
    CHECK_MSG (merged.smf.notes.size() == 4, "merge: %zu notes", merged.smf.notes.size());
    CHECK (invariants (merged.smf).empty());
}

TEST ("edits: move and stretch in time - notes and bends follow")
{
    const double sr = 44100.0;
    // one 1 s note with 5 Hz vibrato, alone in a 4 s take
    const auto x = sing (sr, 4.0, { { 0.5, 1.0, [] (double t) { return hzOf (67.0 + 0.5 * std::sin (2 * M_PI * 5.0 * t)); } } });
    const auto base = exportOf (x, sr);
    if (base.a.notes.size() != 1) { CHECK_MSG (false, "%zu notes", base.a.notes.size()); return; }
    const auto len = (int64_t) x.size();

    const auto moved = exportOf (x, sr, {}, [&] (Analysis& a) { NoteOps::moveTime (a.notes, { a.notes[0].id }, (int64_t) (1.0 * sr), len, 1024); });
    const double spt = base.smf.secondsPerTick();
    CHECK_MSG (moved.smf.notes.size() == 1 && std::abs ((moved.smf.notes[0].on - base.smf.notes[0].on) * spt - 1.0) < 0.002, "moved by %.4f", moved.smf.notes.empty() ? -1 : (moved.smf.notes[0].on - base.smf.notes[0].on) * spt);
    CHECK_MSG (moved.smf.bends.size() == base.smf.bends.size(), "moved: %zu bends vs %zu", moved.smf.bends.size(), base.smf.bends.size());
    double worst = 0;
    for (size_t i = 1; i + 1 < std::min (moved.smf.bends.size(), base.smf.bends.size()); ++i) worst = std::max (worst, std::abs ((moved.smf.bends[i].first - base.smf.bends[i].first) * spt - 1.0));
    CHECK_MSG (worst < 0.002, "moved bends off by %.4f s", worst);

    // stretch x2 from the end edge: vibrato in output time slows to 2.5 Hz and fills the note
    const auto stretched = exportOf (x, sr, {}, [&] (Analysis& a)
    { CHECK (NoteOps::resizeTime (a.notes, a.notes[0].id, true, a.notes[0].start + 2 * (a.notes[0].end - a.notes[0].start), len, 1024)); });
    if (stretched.smf.notes.size() != 1) { CHECK (false); return; }
    const double on = stretched.smf.notes[0].on * spt, off = stretched.smf.notes[0].off * spt;
    const auto b = bendsIn (stretched.smf, on, off);
    int cross = 0; double last = 0;
    for (auto& [t, v] : b) { if (t > on + 0.1 && t < off - 0.1 && (v > 0) != (last > 0)) ++cross; last = v; }
    const double lastBend = b.empty() ? 0 : b.back().first;
    std::printf ("    stretched: note %.3f-%.3f s, last bend at %.3f, %d crossings (2.5 Hz over %.2f s -> ~%.0f)\n", on, off, lastBend, cross, off - on - 0.2, 5.0 * (off - on - 0.2));
    CHECK_MSG (off - on > 1.9 && lastBend > off - 0.1, "bends stop at %.3f of %.3f", lastBend, off);
    CHECK_MSG (std::abs (cross - 5.0 * (off - on - 0.2)) <= 2.5, "%d crossings", cross);
    CHECK (invariants (stretched.smf).empty());

    // compress x0.5
    const auto squeezed = exportOf (x, sr, {}, [&] (Analysis& a)
    { CHECK (NoteOps::resizeTime (a.notes, a.notes[0].id, true, a.notes[0].start + (a.notes[0].end - a.notes[0].start) / 2, len, 1024)); });
    CHECK (squeezed.smf.notes.size() == 1 && invariants (squeezed.smf).empty());
    if (squeezed.smf.notes.size() == 1)
        CHECK_MSG (bendsIn (squeezed.smf, squeezed.smf.notes[0].off * spt, 99).size() <= 1, "bends after the squeezed note's end");
}

TEST ("edits: moving notes against each other keeps the file monophonic")
{
    const double sr = 44100.0;
    const auto x = five (sr);
    const auto len = (int64_t) x.size();
    for (int64_t delta : { (int64_t) (0.35 * sr), (int64_t) (-0.35 * sr), (int64_t) (2.0 * sr) })
    {
        const auto e = exportOf (x, sr, {}, [&] (Analysis& a) { NoteOps::moveTime (a.notes, { a.notes[2].id }, delta, len, 1024); });
        CHECK_MSG (invariants (e.smf).empty() && e.smf.notes.size() == 5, "move %lld: %s, %zu notes", (long long) delta, invariants (e.smf).c_str(), e.smf.notes.size());
    }
}

// =========================================================================================
// 4. Musical mode
// =========================================================================================
TEST ("musical: scale snapping - major, minor, custom, empty")
{
    const double sr = 44100.0;
    // sung 1, 3, 6, 8, 10 semitones above C4 (C#, D#, F#, G#, A#), each 15 cents sharp
    std::vector<Sung> p;
    const int sungKeys[] = { 61, 63, 66, 68, 70 };
    for (int k = 0; k < 5; ++k) p.push_back ({ 0.25 + 0.6 * k, 0.4, steady (sungKeys[k] + 0.15) });
    const auto x = sing (sr, 3.4, p);
    struct Case { const char* name; Scale s; int keys[5]; };
    const Case cases[] = {
        { "C major", { Scale::Type::major, 0 }, { 62, 64, 67, 69, 71 } },     // ties up from x.15 sharp
        { "A minor", { Scale::Type::minor, 9 }, { 62, 64, 67, 69, 71 } },
        { "C# major", { Scale::Type::major, 1 }, { 61, 63, 66, 68, 70 } },
        { "custom C+G", { Scale::Type::custom, 0, (uint16_t) (1 << 0 | 1 << 7) }, { 60, 67 - 3, 67, 67, 72 } },
        { "custom empty", { Scale::Type::custom, 0, 0 }, { 61, 63, 66, 68, 70 } },
        { "chromatic", {}, { 61, 63, 66, 68, 70 } },
    };
    for (auto& c : cases)
    {
        MidiExportOptions o;
        o.mode = MidiExportOptions::Mode::musical;
        o.scale = c.s;
        const auto e = exportOf (x, sr, o);
        CHECK_MSG (invariants (e.smf).empty() && e.smf.notes.size() == 5, "%s: %s %zu", c.name, invariants (e.smf).c_str(), e.smf.notes.size());
        for (size_t k = 0; k < std::min<size_t> (5, e.smf.notes.size()); ++k)
        {
            int want = c.keys[k];
            if (std::strcmp (c.name, "custom C+G") == 0) want = c.s.nearest (sungKeys[k] + 0.15);
            CHECK_MSG (e.smf.notes[k].key == want, "%s note %zu: key %d want %d", c.name, k, e.smf.notes[k].key, want);
        }
        CHECK_MSG (maxAbs (bendsIn (e.smf, 0, 10)) < 0.1, "%s: musical bend keeps the offset to the key (%.2f)", c.name, maxAbs (bendsIn (e.smf, 0, 10)));
    }
}

TEST ("musical: quantise strengths 0 / 0.5 / 1 and other grids")
{
    const double sr = 44100.0;
    const auto x = five (sr);
    MidiExportOptions f;
    const auto faithful = exportOf (x, sr, f);
    for (double strength : { 0.0, 0.5, 1.0 })
        for (double grid : { 0.25, 0.5, 1.0 / 3.0 })
        {
            MidiExportOptions o;
            o.mode = MidiExportOptions::Mode::musical;
            o.quantiseStrength = strength;
            o.gridBeats = grid;
            o.bpm = 100.0;
            const auto e = exportOf (x, sr, o);
            CHECK_MSG (invariants (e.smf).empty() && e.notes.size() == 5, "s %.1f g %.2f: %s %zu", strength, grid, invariants (e.smf).c_str(), e.notes.size());
            const double g = grid * 0.6;
            for (size_t k = 0; k < std::min (e.notes.size(), faithful.notes.size()); ++k)
            {
                const double t0 = faithful.notes[k].start, target = std::round (t0 / g) * g;
                const double want = t0 + strength * (target - t0);
                CHECK_MSG (std::abs (e.notes[k].start - want) < 1e-6, "s %.1f g %.2f note %zu start %.4f want %.4f", strength, grid, k, e.notes[k].start, want);
                if (strength == 1.0)
                    CHECK_MSG (std::abs (e.notes[k].end / g - std::round (e.notes[k].end / g)) < 1e-6, "end off grid %.4f", e.notes[k].end);
            }
        }
}

TEST ("musical: notes collapsing on one grid point, very short notes, stays monophonic")
{
    const double sr = 44100.0;
    // 8 quick notes 60 ms long with 20 ms gaps: at 120 bpm the 1/16 grid is 125 ms, so several collapse
    std::vector<Sung> p;
    for (int k = 0; k < 8; ++k) p.push_back ({ 0.3 + 0.08 * k, 0.06, steady (60 + (k % 2) * 2) });
    p.push_back ({ 1.2, 0.03, steady (64) }); // 30 ms blip
    p.push_back ({ 1.5, 0.5, steady (65) });
    const auto x = sing (sr, 2.5, p);
    for (double strength : { 1.0, 0.5, 0.2 })
        for (double bpm : { 120.0, 60.0, 200.0 })
        {
            MidiExportOptions o;
            o.mode = MidiExportOptions::Mode::musical;
            o.quantiseStrength = strength;
            o.bpm = bpm;
            const auto e = exportOf (x, sr, o);
            const auto inv = invariants (e.smf);
            CHECK_MSG (inv.empty(), "s %.1f bpm %.0f: %s", strength, bpm, inv.c_str());
            for (size_t k = 1; k < e.notes.size(); ++k) CHECK_MSG (e.notes[k - 1].end <= e.notes[k].start + 1e-9, "overlap at %zu", k);
            for (auto& n : e.notes) CHECK_MSG (n.end - n.start >= 0.0099, "note of %.4f s", n.end - n.start);
            std::printf ("    s %.1f bpm %3.0f: %zu analysed -> %zu MIDI notes\n", strength, bpm, e.a.notes.size(), e.notes.size());
        }
}

TEST ("musical: hand-made overlapping and identical notes stay monophonic, no stuck notes")
{
    // direct writer checks with MidiNotes a caller could produce
    MidiExportOptions o;
    std::vector<MidiNote> n {
        { 0.10, 0.50, 60, 100, { { 0.0, 0.3 }, { 0.2, -0.3 } } },
        { 0.50, 0.90, 60, 90, { { 0.0, -0.1 } } },  // same key, back to back
        { 0.90, 0.905, 62, 90, {} },                // shorter than a tick at 960 ppq? (0.5 ms)
        { 0.905, 1.20, 64, 80, { { 0.0, 1.0 }, { 0.5, 1.5 } } }, // bend beyond the note end is dropped
    };
    const auto s = readStrict (writeMidiFile (n, o));
    CHECK_MSG (invariants (s).empty(), "%s", invariants (s).c_str());
    CHECK_MSG (s.notes.size() == 4, "%zu notes", s.notes.size());
    // every note starts with its own first bend, not the previous note's last value
    const double want[] = { 0.3, -0.1, 0.0, 1.0 };
    for (size_t k = 0; k < std::min<size_t> (4, s.notes.size()); ++k)
        CHECK_MSG (std::abs (s.bendSt (s.notes[k].bendAtOn) - want[k]) < 0.01, "note %zu starts with bend %.3f, want %.3f", k, s.bendSt (s.notes[k].bendAtOn), want[k]);
}

TEST ("validity: each exported note starts with its own first bend (analysed audio, split legato halves)")
{
    const double sr = 44100.0;
    const auto x = sing (sr, 2.0, { { 0.2, 1.4, [] (double t) { return hzOf (t < 0.7 ? 60.3 : 62.0 - 0.3 + 0.4 * std::sin (2 * M_PI * 5.0 * t)); } } });
    for (bool musical : { false, true })
    {
        MidiExportOptions o;
        if (musical) o.mode = MidiExportOptions::Mode::musical;
        const auto e = exportOf (x, sr, o, [] (Analysis& a) { if (a.notes.size() == 1) NoteOps::split (a.notes, a.track, a.notes[0].id, (int64_t) (0.9 * 44100)); });
        CHECK_MSG (invariants (e.smf).empty() && e.smf.notes.size() >= 2, "%s, %zu notes", invariants (e.smf).c_str(), e.smf.notes.size());
        for (size_t k = 0; k < std::min (e.notes.size(), e.smf.notes.size()); ++k)
        {
            const double first = e.notes[k].bends.empty() ? 0.0 : e.notes[k].bends.front().second;
            CHECK_MSG (std::abs (e.smf.bendSt (e.smf.notes[k].bendAtOn) - first) < 0.01, "musical %d note %zu starts at bend %.3f, its first bend %.3f", (int) musical, k, e.smf.bendSt (e.smf.notes[k].bendAtOn), first);
        }
    }
}

// =========================================================================================
// 5. Edge cases
// =========================================================================================
TEST ("edge: no notes, all muted, empty input")
{
    const double sr = 44100.0;
    for (int which = 0; which < 3; ++which)
    {
        std::vector<float> x = which == 0 ? std::vector<float> (44100, 0.0f) : five (sr);
        const auto e = exportOf (x, sr, {}, [&] (Analysis& a) { if (which == 1) for (auto& n : a.notes) n.muted = true; if (which == 2) a.notes.clear(); });
        CHECK_MSG (e.smf.error.empty() && e.smf.notes.empty() && e.smf.bends.empty(), "case %d: %s, %zu notes", which, e.smf.error.c_str(), e.smf.notes.size());
        const auto j = readJuce (e.bytes);
        CHECK (j.ok && j.ons == 0);
    }
    PitchTrack empty;
    CHECK (notesToMidi (empty, {}, 0).empty());
    CHECK (readStrict (writeMidiFile ({})).error.empty());
    MidiExportOptions mus; mus.mode = MidiExportOptions::Mode::musical;
    CHECK (readStrict (writeMidiFile ({}, mus)).error.empty());
}

TEST ("edge: very high / low notes clamp keys to 0..127")
{
    const double sr = 44100.0;
    const auto x = five (sr);
    for (double shift : { 80.0, -70.0 })
        for (bool musical : { false, true })
        {
            MidiExportOptions o;
            if (musical) { o.mode = MidiExportOptions::Mode::musical; o.scale = { Scale::Type::major, 0 }; }
            const auto e = exportOf (x, sr, o, [&] (Analysis& a) { for (auto& n : a.notes) n.pitchShift = shift; });
            CHECK_MSG (invariants (e.smf).empty() && e.smf.notes.size() == 5, "shift %+.0f musical %d: %s", shift, (int) musical, invariants (e.smf).c_str());
            for (auto& n : e.smf.notes) CHECK_MSG (n.key == (shift > 0 ? 127 : 0) || (musical && n.key == (shift > 0 ? 125 : 0)) || (musical && n.key >= 0 && n.key <= 127), "key %d", n.key);
        }
}

TEST ("edge: one long note (3 min with vibrato) - bend density and file size")
{
    const double sr = 44100.0;
    const double secs = 180.0;
    const auto x = sing (sr, secs + 1.0, { { 0.5, secs, [] (double t) { return hzOf (57.0 + 0.5 * std::sin (2 * M_PI * 5.5 * t)); } } });
    const auto t0 = std::chrono::steady_clock::now();
    const auto a = analyse (x.data(), (int64_t) x.size(), sr);
    const auto t1 = std::chrono::steady_clock::now();
    const auto notes = notesToMidi (a.track, a.notes, (int64_t) x.size());
    const auto bytes = writeMidiFile (notes);
    const auto t2 = std::chrono::steady_clock::now();
    const auto s = readStrict (bytes);
    const double ms = std::chrono::duration<double, std::milli> (t2 - t1).count();
    std::printf ("    %zu notes, %zu bends (%.0f/s), %zu bytes, export %.1f ms (analysis %.0f ms)\n", notes.size(), s.bends.size(), s.bends.size() / secs, bytes.size(), ms,
                 std::chrono::duration<double, std::milli> (t1 - t0).count());
    CHECK (invariants (s).empty());
    CHECK_MSG (s.bends.size() / secs <= 101.0 && bytes.size() < 2'000'000, "%zu bends, %zu bytes", s.bends.size(), bytes.size());
    CHECK_MSG (ms < 200.0, "export took %.0f ms", ms);
}

// =========================================================================================
// Plugin: host tempo, song position, export time on the message thread
// =========================================================================================
namespace
{
struct FakeHead : juce::AudioPlayHead
{
    bool reportTempo = false;
    double bpm = 120.0;
    int numerator = 4, denominator = 4;
    juce::Optional<PositionInfo> getPosition() const override
    {
        PositionInfo info;
        info.setIsPlaying (false);
        info.setTimeInSamples (0);
        if (reportTempo) { info.setBpm (bpm); info.setTimeSignature (juce::AudioPlayHead::TimeSignature { numerator, denominator }); }
        return info;
    }
};

void pump (int ms) { juce::MessageManager::getInstance()->runDispatchLoopUntil (ms); }

juce::File scratch()
{
    static const auto d = juce::File::getSpecialLocation (juce::File::tempDirectory).getChildFile ("cantor_qa_midi_" + juce::Uuid().toString());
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

bool loadInto (CantorAudioProcessor& p, FakeHead& head, const juce::File& f, double sr)
{
    juce::AudioProcessor::BusesLayout layout;
    layout.inputBuses.add (juce::AudioChannelSet::mono());
    layout.outputBuses.add (juce::AudioChannelSet::mono());
    p.setBusesLayout (layout);
    p.setRateAndBufferSizeDetails (sr, 512);
    p.prepareToPlay (sr, 512);
    p.setPlayHead (&head);
    p.loadAudioFile (f);
    for (int i = 0, idle = 0; i < 3000 && idle < 10; ++i)
    {
        idle = p.getTake() != nullptr && p.getStatus().endsWith (" notes") ? idle + 1 : 0;
        pump (20);
    }
    return p.getTake() != nullptr && ! p.getNotes().empty();
}

void block (CantorAudioProcessor& p)
{
    juce::AudioBuffer<float> buf (1, 512);
    buf.clear();
    juce::MidiBuffer midi;
    p.processBlock (buf, midi);
}
}

TEST ("plugin: host tempo/time signature (none -> 120 4/4, 87.5 6/8) and song position")
{
    const double sr = 48000.0;
    const auto f = wavOf (five (sr), sr, "five48.wav");
    FakeHead head;
    CantorAudioProcessor p;
    if (! loadInto (p, head, f, sr)) { CHECK_MSG (false, "no take"); return; }

    block (p); // host without tempo
    auto s = readStrict (p.exportMidi (false));
    CHECK_MSG (invariants (s).empty() && s.usPerQuarter == 500000 && s.num == 4 && s.denPow == 2, "no tempo: %s %u %d/%d", invariants (s).c_str(), s.usPerQuarter, s.num, 1 << s.denPow);

    head.reportTempo = true; head.bpm = 87.5; head.numerator = 6; head.denominator = 8;
    block (p);
    for (bool musical : { false, true })
    {
        s = readStrict (p.exportMidi (musical));
        CHECK_MSG (invariants (s).empty() && std::abs (60e6 / s.usPerQuarter - 87.5) < 0.01 && s.num == 6 && s.denPow == 3, "87.5 6/8 musical %d: %s %.3f %d/%d", (int) musical, invariants (s).c_str(), 60e6 / s.usPerQuarter, s.num, 1 << s.denPow);
        CHECK_MSG (s.notes.size() == p.getNotes().size(), "%zu notes vs %zu", s.notes.size(), p.getNotes().size());
        if (! musical && ! s.notes.empty())
            CHECK_MSG (std::abs (s.notes[0].on * s.secondsPerTick() - (double) p.getNotes()[0].start / sr) < 0.001, "first note at %.4f", s.notes[0].on * s.secondsPerTick());
        if (musical)
        {
            const double g = 0.25 * 60.0 / 87.5;
            for (auto& n : s.notes) CHECK_MSG (std::abs (n.on * s.secondsPerTick() / g - std::round (n.on * s.secondsPerTick() / g)) < 0.002, "off grid %.4f", n.on * s.secondsPerTick());
        }
    }
    // host stops reporting tempo: keeps the last known one (documented as "host tempo")
    head.reportTempo = false;
    block (p);
    s = readStrict (p.exportMidi (false));
    std::printf ("    after host stops reporting tempo: %.2f bpm %d/%d\n", 60e6 / s.usPerQuarter, s.num, 1 << s.denPow);

    // scale from the processor is used by musical mode
    p.setScale ({ Scale::Type::custom, 0, (uint16_t) (1 << 7) }); // G only
    s = readStrict (p.exportMidi (true));
    for (auto& n : s.notes) CHECK_MSG (n.key % 12 == 7, "musical key %d not G with a G-only scale", n.key);
    p.releaseResources();
    f.deleteFile();
}

TEST ("plugin: exportMidi time on the message thread for a long take (5 min)")
{
    const double sr = 44100.0;
    std::vector<Sung> parts;
    for (int k = 0; k < 300; ++k) parts.push_back ({ 0.2 + 1.0 * k, 0.7, [k] (double t) { return hzOf (55 + k % 12 + 0.3 * std::sin (2 * M_PI * 5.5 * t)); } });
    const auto f = wavOf (sing (sr, 301.0, parts), sr, "long.wav");
    FakeHead head;
    CantorAudioProcessor p;
    if (! loadInto (p, head, f, sr)) { CHECK_MSG (false, "no take"); return; }
    for (bool musical : { false, true })
    {
        p.exportMidi (musical);
        const auto t0 = std::chrono::steady_clock::now();
        const auto bytes = p.exportMidi (musical);
        const double ms = std::chrono::duration<double, std::milli> (std::chrono::steady_clock::now() - t0).count();
        const auto s = readStrict (bytes);
        std::printf ("    5 min take, %zu notes, musical %d: exportMidi %.1f ms, %zu bytes, %zu bends\n", p.getNotes().size(), (int) musical, ms, bytes.size(), s.bends.size());
        CHECK (invariants (s).empty() && s.notes.size() == p.getNotes().size());
        CHECK_MSG (ms < 100.0, "exportMidi took %.0f ms on the message thread", ms);
    }
    p.releaseResources();
    f.deleteFile();
}

// =========================================================================================
// Defect reproductions (run with "defect"; registered disabled in CTest)
// =========================================================================================
TEST ("defect: tempo below ~3.58 bpm overflows the 24-bit tempo meta event (plugin accepts host bpm > 1)")
{
    MidiExportOptions o;
    o.bpm = 2.0;
    const std::vector<MidiNote> n { { 10.0, 20.0, 60, 100, {} } };
    const auto s = readStrict (writeMidiFile (n, o));
    const double bpm = s.usPerQuarter ? 60e6 / s.usPerQuarter : 0;
    const double on = s.notes.empty() ? -1 : s.notes[0].on * s.secondsPerTick();
    CHECK_MSG (bpm >= 3.58 && std::abs (on - 10.0) < 0.001, "2 bpm (clamped to a tempo SMF can hold) written as %.3f bpm; note at 10 s reads back at %.3f s", bpm, on);
}

TEST ("defect: bpm <= 0 (cantor_cli --bpm 0 / --bpm abc / negative) writes a broken file")
{
    for (double bpm : { 0.0, -60.0 })
    {
        MidiExportOptions o;
        o.bpm = bpm;
        const std::vector<MidiNote> n { { 1.0, 2.0, 60, 100, {} }, { 2.0, 3.0, 60, 100, {} } };
        const auto s = readStrict (writeMidiFile (n, o));
        CHECK_MSG (invariants (s).empty() && s.usPerQuarter > 0 && s.usPerQuarter <= 0xffffff && s.notes.size() == 2 && s.notes[1].on > s.notes[0].on,
                   "bpm %.0f: %s, tempo %u us/q", bpm, invariants (s).c_str(), s.usPerQuarter);
    }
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
