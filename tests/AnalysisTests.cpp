#include "Signals.h"
#include "TestHarness.h"

#include "cantor/NoteSegmenter.h"
#include "cantor/PitchDetector.h"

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
