#include "Signals.h"
#include "TestHarness.h"

#include "cantor/NoteSegmenter.h"
#include "cantor/PitchDetector.h"
#include "cantor/Resynth.h"

using namespace cantor;

TEST ("fft: forward/inverse round trip")
{
    FFT fft (256);
    std::vector<std::complex<float>> v (256), orig;
    for (int i = 0; i < 256; ++i)
        v[(size_t) i] = { std::sin (0.3f * i), std::cos (0.7f * i) };
    orig = v;
    fft.forward (v.data());
    fft.inverse (v.data());
    double err = 0.0;
    for (size_t i = 0; i < v.size(); ++i)
        err = std::max (err, (double) std::abs (v[i] - orig[i]));
    CHECK_MSG (err < 1e-4, "max err %g", err);
}

// BL-010: gross error < 2 %, median error < 5 cents across range and sample rates.
TEST ("yin: steady pitch accuracy 80-800 Hz at 44.1/48/96 kHz")
{
    for (double sr : { 44100.0, 48000.0, 96000.0 })
    {
        for (double hz : { 80.0, 110.0, 160.0, 220.0, 330.0, 440.0, 660.0, 800.0 })
        {
            const auto x = signals::voice (sr, 0.5, [hz] (double) { return hz; });
            const auto track = PitchDetector().analyse (x.data(), (int64_t) x.size(), sr);
            const double truth = hzToMidi (hz);

            int voiced = 0, gross = 0, counted = 0;
            std::vector<double> errs;
            for (size_t i = 0; i < track.frames.size(); ++i)
            {
                const double t = (double) track.frameToSample (i) / sr;
                if (t < 0.03 || t > 0.47)
                    continue;
                ++counted;
                if (! track.isVoiced (i)) { ++gross; continue; }
                ++voiced;
                const double cents = 100.0 * std::abs (track.midi (i) - truth);
                if (cents > 50.0) ++gross;
                errs.push_back (cents);
            }
            std::sort (errs.begin(), errs.end());
            const double median = errs.empty() ? 1e9 : errs[errs.size() / 2];
            const double grossRate = (double) gross / std::max (1, counted);
            CHECK_MSG (grossRate < 0.02, "sr %.0f f0 %.0f gross %.3f", sr, hz, grossRate);
            CHECK_MSG (median < 5.0, "sr %.0f f0 %.0f median %.2f cents", sr, hz, median);
        }
    }
}

TEST ("yin: tracks vibrato")
{
    const double sr = 44100.0;
    auto f0 = [] (double t) { return 220.0 * std::exp2 (0.5 / 12.0 * std::sin (2 * M_PI * 5.5 * t)); };
    const auto x = signals::voice (sr, 1.0, f0);
    const auto track = PitchDetector().analyse (x.data(), (int64_t) x.size(), sr);
    std::vector<double> errs;
    for (size_t i = 0; i < track.frames.size(); ++i)
    {
        const double t = (double) track.frameToSample (i) / sr;
        if (t > 0.05 && t < 0.95 && track.isVoiced (i))
            errs.push_back (100.0 * std::abs (track.midi (i) - hzToMidi (f0 (t))));
    }
    std::sort (errs.begin(), errs.end());
    CHECK (! errs.empty());
    CHECK_MSG (errs[errs.size() / 2] < 10.0, "median %.2f cents", errs[errs.size() / 2]);
}

TEST ("yin: silence and noise are unvoiced")
{
    const double sr = 44100.0;
    std::vector<float> silence (22050, 0.0f);
    auto t1 = PitchDetector().analyse (silence.data(), (int64_t) silence.size(), sr);
    for (size_t i = 0; i < t1.frames.size(); ++i)
        CHECK (! t1.isVoiced (i));

    const auto n = signals::noise (sr, 0.5, 0.3f);
    auto t2 = PitchDetector().analyse (n.data(), (int64_t) n.size(), sr);
    size_t voiced = 0;
    for (size_t i = 0; i < t2.frames.size(); ++i)
        voiced += t2.isVoiced (i);
    CHECK_MSG (voiced < t2.frames.size() / 10, "%zu of %zu noise frames voiced", voiced, t2.frames.size());
}

namespace
{
    // 0.2 s silence, then notes 60, 64, 67, 62 (0.4 s each, 30 ms glides, +-0.3 st vibrato), 0.2 s silence.
    const double melody[] = { 60, 64, 67, 62 };
    constexpr double lead = 0.2, noteLen = 0.4, glide = 0.03;

    double melodyF0 (double t)
    {
        if (t < lead || t >= lead + 4 * noteLen)
            return 0.0;
        const double local = t - lead;
        const int idx = std::min (3, (int) (local / noteLen));
        const double into = local - idx * noteLen;
        double midi = melody[idx];
        if (idx > 0 && into < glide)
            midi = melody[idx - 1] + (melody[idx] - melody[idx - 1]) * (0.5 + 0.5 * into / glide);
        else if (idx < 3 && into > noteLen - glide)
            midi = melody[idx] + (melody[idx + 1] - melody[idx]) * 0.5 * (into - (noteLen - glide)) / glide;
        midi += 0.3 * std::sin (2 * M_PI * 5.5 * t);
        return midiToHz (midi);
    }
}

// BL-011: 4-note melody -> 4 notes, onsets within 15 ms, centres within 10 cents.
TEST ("segmenter: four-note melody")
{
    const double sr = 44100.0;
    const auto x = signals::voice (sr, lead * 2 + 4 * noteLen, melodyF0);
    const auto track = PitchDetector().analyse (x.data(), (int64_t) x.size(), sr);
    const auto notes = NoteSegmenter().segment (track);

    CHECK_MSG (notes.size() == 4, "got %zu notes", notes.size());
    for (size_t i = 0; i < std::min<size_t> (4, notes.size()); ++i)
    {
        const double onset = (double) notes[i].start / sr;
        const double expected = lead + (double) i * noteLen;
        CHECK_MSG (std::abs (onset - expected) < 0.015, "note %zu onset %.3f expected %.3f", i, onset, expected);
        CHECK_MSG (std::abs (notes[i].originalPitch - melody[i]) < 0.10, "note %zu pitch %.3f", i, notes[i].originalPitch);
    }
}

TEST ("segmenter: wide vibrato stays one note, silence gap splits")
{
    const double sr = 44100.0;
    auto f0 = [] (double t)
    {
        if (t < 0.1 || (t > 1.1 && t < 1.25) || t > 1.75) return 0.0;
        return t < 1.1 ? 220.0 * std::exp2 (0.8 / 12.0 * std::sin (2 * M_PI * 6.0 * t)) : 220.0;
    };
    const auto x = signals::voice (sr, 1.85, f0);
    const auto notes = NoteSegmenter().segment (PitchDetector().analyse (x.data(), (int64_t) x.size(), sr));
    CHECK_MSG (notes.size() == 2, "got %zu notes", notes.size());
}

TEST ("note ops: split, merge, centre correction, undo/redo")
{
    const double sr = 44100.0;
    const auto x = signals::voice (sr, lead * 2 + 4 * noteLen, melodyF0);
    const auto track = PitchDetector().analyse (x.data(), (int64_t) x.size(), sr);
    auto notes = NoteSegmenter().segment (track);
    CHECK (notes.size() == 4);
    if (notes.size() != 4)
        return;

    EditHistory history;
    const auto original = notes;

    history.push (notes);
    const auto id = notes[1].id;
    const auto mid = (notes[1].start + notes[1].end) / 2;
    CHECK (NoteOps::split (notes, track, id, mid));
    CHECK (notes.size() == 5);
    CHECK (notes[1].end == mid && notes[2].start == mid);
    CHECK (std::abs (notes[2].originalPitch - 64.0) < 0.15);

    history.push (notes);
    notes[2].pitchShift = 2.0;
    CHECK (NoteOps::merge (notes, track, { notes[1].id, notes[2].id }));
    CHECK (notes.size() == 4);

    CHECK (history.undo (notes));
    CHECK (notes.size() == 5);
    CHECK (history.undo (notes));
    CHECK (notes == original);
    CHECK (history.redo (notes));
    CHECK (notes.size() == 5);

    Note n;
    n.originalPitch = 60.3;
    CHECK (std::abs (NoteOps::centreCorrectionShift (n, 1.0) + 0.3) < 1e-9);
    CHECK (std::abs (NoteOps::centreCorrectionShift (n, 0.5) + 0.15) < 1e-9);
}

// BL-031
TEST ("scale: nearest pitch in major, minor and custom scales")
{
    Scale s { Scale::Type::major, 0 };
    CHECK (s.nearest (61.2) == 62 && s.nearest (60.8) == 60 && s.nearest (66.4) == 67);
    s = { Scale::Type::major, 11 }; // B major wraps around the octave
    for (int m : { 71, 73, 75, 76, 78, 80, 82 }) CHECK_MSG (s.contains (m), "B major lacks %d", m);
    for (int m : { 72, 74, 77, 79, 81 }) CHECK_MSG (! s.contains (m), "B major has %d", m);
    s = { Scale::Type::minor, 9 }; // A minor shares C major's notes
    CHECK (s.mask() == (Scale { Scale::Type::major, 0 }).mask());
    s = { Scale::Type::custom, 0, 1 << 4 }; // only E
    CHECK (s.nearest (69.0) == 64 && s.nearest (71.0) == 76 && s.nearest (-1.0) == 4);
    s.customMask = 0;
    CHECK (s.nearest (61.2) == 61);
    Note n; n.originalPitch = 61.2;
    CHECK (std::abs (NoteOps::centreCorrectionShift (n, 0.5, { Scale::Type::major, 0 }) - 0.4) < 1e-9);
}

TEST ("note ops: merging non-adjacent notes absorbs what lies between")
{
    PitchTrack track;
    track.frames.resize (400, { 220.0, 1.0f, 0.1f });
    NoteList notes;
    for (uint32_t i = 0; i < 4; ++i)
        notes.push_back ({ i + 1, (int64_t) i * 10000, (int64_t) i * 10000 + 9000, 57.0 });
    CHECK (NoteOps::merge (notes, track, { 1, 3 }));
    CHECK (notes.size() == 2 && notes[0].start == 0 && notes[0].end == 29000 && notes[1].id == 4);
}

// BL-012: pitched breath (resonant noise) must not become notes; a low quiet voice must.
TEST ("analysis: breath gives no notes, a low soft voice does")
{
    const double sr = 44100.0;
    for (double resonance : { 300.0, 590.0, 1000.0 })
    {
        auto x = signals::noise (sr, 2.0, 0.2f, (unsigned) resonance);
        double y1 = 0.0, y2 = 0.0; // two-pole resonator, 120 Hz wide
        const double r = std::exp (-M_PI * 120.0 / sr), c = 2.0 * r * std::cos (2 * M_PI * resonance / sr);
        for (auto& v : x) { const double y = v * 0.05 + c * y1 - r * r * y2; y2 = y1; y1 = y; v = (float) y; }
        const auto a = analyse (x.data(), (int64_t) x.size(), sr);
        CHECK_MSG (a.notes.empty(), "%zu breath notes at %.0f Hz", a.notes.size(), resonance);
    }

    auto x = signals::voice (sr, 1.0, [] (double) { return 82.4; });
    const auto hiss = signals::noise (sr, 1.0, 0.004f);
    for (size_t i = 0; i < x.size(); ++i) x[i] = 0.05f * x[i] + 0.2f * hiss[i];
    const auto a = analyse (x.data(), (int64_t) x.size(), sr);
    CHECK_MSG (a.notes.size() == 1 && std::abs (a.notes[0].originalPitch - hzToMidi (82.4)) < 0.1, "%zu notes", a.notes.size());

    // Breathy singing, 6 dB harmonics to noise.
    for (double hz : { 260.0, 440.0, 700.0 })
    for (double vibrato : { 0.0, 0.7 })
    {
        auto v = signals::voice (sr, 1.0, [=] (double t) { return hz * std::exp2 (vibrato / 12.0 * std::sin (2 * M_PI * 6.0 * t)); });
        const auto noise = signals::noise (sr, 1.0, 0.5f, 7);
        const double g = signals::rms (v, 0, v.size()) / signals::rms (noise, 0, noise.size()) * 0.5;
        for (size_t i = 0; i < v.size(); ++i) v[i] += (float) g * noise[i];
        const auto b = analyse (v.data(), (int64_t) v.size(), sr);
        double covered = 0.0;
        for (const auto& note : b.notes) covered += (double) (note.end - note.start) / sr;
        CHECK_MSG (covered > 0.9, "breathy %.0f Hz: %.2f s in notes", hz, covered);
    }
}

// Missed words: a loud, rough slide into a held note (a fast scoop into a word) measures as aperiodic;
// it must start the word's note, not be left out of it.
TEST ("analysis: a rough slide into a word belongs to the word")
{
    const double sr = 44100.0;
    for (double slide : { 0.06, 0.09, 0.12 })
    for (double hnr : { 100.0, 12.0, 6.0 })
    {
        // 0.2 s silence, a slide 230 -> 165 Hz with noise at hnr dB, 0.4 s held at 165 Hz, 0.2 s silence.
        const double word = slide + 0.4;
        auto v = signals::voice (sr, word, [=] (double t) { return t < slide ? 230.0 * std::pow (165.0 / 230.0, t / slide) : 165.0; });
        const auto n = signals::noise (sr, word, 0.5f, 11);
        const double g = signals::rms (v, 0, v.size()) / signals::rms (n, 0, n.size()) * std::pow (10.0, -hnr / 20.0);
        std::vector<float> x ((size_t) (sr * (word + 0.4)), 0.0f);
        const size_t at = (size_t) (0.2 * sr);
        for (size_t i = 0; i < v.size(); ++i)
        {
            const double fade = std::min (1.0, (double) std::min (i, v.size() - i) / (0.005 * sr));
            x[at + i] = (float) (0.3 * fade * (v[i] + g * (i < slide * sr ? 1.0 : 0.2) * n[i]));
        }
        const auto a = analyse (x.data(), (int64_t) x.size(), sr);
        CHECK_MSG (! a.notes.empty() && a.notes.front().start <= (int64_t) (0.215 * sr) && a.notes.back().end >= (int64_t) ((0.2 + word - 0.05) * sr),
                   "slide %.2f s, %.0f dB: %zu notes, first starts %.3f s", slide, hnr, a.notes.size(), a.notes.empty() ? 0.0 : a.notes.front().start / sr);
    }
}

TEST ("analysis: DC offset in silence gives no notes")
{
    auto x = signals::noise (44100.0, 1.0, 1e-5f);
    for (auto& v : x) v += 0.0025f;
    CHECK (analyse (x.data(), (int64_t) x.size(), 44100.0).notes.empty());
}

// BL-013
TEST ("segmenter: repeated notes split at level dips, tremolo does not")
{
    const double sr = 44100.0;
    auto x = signals::voice (sr, 1.2, [] (double) { return 220.0; });
    auto y = x;
    for (size_t i = 0; i < x.size(); ++i)
    {
        const double t = (double) i / sr;
        double gain = 1.0;
        for (double dip : { 0.4, 0.8 })
            if (std::abs (t - dip) < 0.04) gain = std::min (gain, 0.2 + 0.8 * std::abs (t - dip) / 0.04);
        x[i] *= (float) gain;
        y[i] *= (float) (0.7 + 0.3 * std::sin (2 * M_PI * 5.5 * t)); // 8 dB tremolo
    }
    const auto notes = analyse (x.data(), (int64_t) x.size(), sr).notes;
    CHECK_MSG (notes.size() == 3, "%zu notes", notes.size());
    if (notes.size() == 3)
        CHECK_MSG (std::abs ((double) notes[1].start / sr - 0.4) < 0.015 && std::abs ((double) notes[2].start / sr - 0.8) < 0.015,
                   "splits at %.3f, %.3f", (double) notes[1].start / sr, (double) notes[2].start / sr);
    CHECK (analyse (y.data(), (int64_t) y.size(), sr).notes.size() == 1);

    // A reverb tail that flutters by 14 dB, more than 24 dB below the note, is not new notes.
    auto z = signals::voice (sr, 2.0, [] (double) { return 220.0; });
    for (size_t i = 0; i < z.size(); ++i)
    {
        const double t = (double) i / sr;
        z[i] *= (float) (t < 0.8 ? 1.0 : 0.04 * (0.6 + 0.4 * std::cos (2 * M_PI * 4.0 * (t - 0.8))));
    }
    CHECK_MSG (analyse (z.data(), (int64_t) z.size(), sr).notes.size() == 1, "%zu notes with tail", analyse (z.data(), (int64_t) z.size(), sr).notes.size());
}

// BL-014
TEST ("expression: vibrato rate and depth, drift")
{
    const double sr = 44100.0;
    auto measure = [&] (double rate, double cents, double drift)
    {
        const auto x = signals::voice (sr, 1.5, [=] (double t)
        { return 220.0 * std::exp2 ((cents / 100.0 * std::sin (2 * M_PI * rate * t) + drift / 100.0 * (t / 1.5 - 0.5)) / 12.0); });
        const auto a = analyse (x.data(), (int64_t) x.size(), sr);
        CHECK_MSG (a.notes.size() == 1, "%zu notes", a.notes.size());
        return a.notes.empty() ? NoteExpression {} : measureExpression (a.track, a.notes[0]);
    };
    for (double rate : { 4.5, 5.5, 7.0 })
        for (double cents : { 20.0, 50.0 })
        {
            const auto e = measure (rate, cents, 0.0);
            CHECK_MSG (std::abs (e.vibratoRate - rate) < 0.3, "rate %.2f want %.1f", e.vibratoRate, rate);
            CHECK_MSG (std::abs (e.vibratoDepth - cents) < 0.25 * cents, "depth %.1f want %.0f", e.vibratoDepth, cents);
        }
    const auto steady = measure (5.5, 0.0, 40.0);
    CHECK_MSG (steady.vibratoRate == 0.0, "false vibrato %.1f Hz %.1f ct", steady.vibratoRate, steady.vibratoDepth);
    CHECK_MSG (std::abs (steady.driftCents - 34.0) < 10.0, "drift %.1f", steady.driftCents);
}
