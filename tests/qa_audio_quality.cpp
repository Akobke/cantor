// QA: audio-quality probes for the TD-PSOLA renderer (listen-proxy metrics).
//
//   qa_audio_quality                 synthetic probes (ctest)
//   qa_audio_quality --files a.wav…  also print metrics for real recordings (no pass/fail)

#include <juce_audio_formats/juce_audio_formats.h>

#include "cantor/PitchDetector.h"
#include "cantor/Resynth.h"

#include "Signals.h"
#include "TestHarness.h"

using namespace cantor;

namespace
{
std::vector<float> renderNotes (const std::vector<float>& x, const Analysis& a, const NoteList& notes)
{
    return render (x.data(), (int64_t) x.size(), a.track, a.marks, notes);
}

/** Largest |second difference| (a click shows up as a spike in curvature). */
double maxCurvature (const std::vector<float>& x, size_t a = 0, size_t b = SIZE_MAX)
{
    b = std::min (b, x.size());
    double m = 0.0;
    for (size_t i = a + 2; i < b; ++i)
        m = std::max (m, (double) std::abs (x[i] - 2.0f * x[i - 1] + x[i - 2]));
    return m;
}

struct Envelope { double worstDipDb = 0.0, worstBoostDb = 0.0; };

/** Compares 10 ms RMS envelopes over windows where the source is above -26 dBFS. */
Envelope envelopeDeviation (const std::vector<float>& x, const std::vector<float>& y, double sr)
{
    Envelope e;
    const auto w = (size_t) (0.01 * sr);
    for (size_t s = 0; s + w <= std::min (x.size(), y.size()); s += w)
    {
        const double rx = signals::rms (x, s, s + w), ry = signals::rms (y, s, s + w);
        if (rx < 0.05) // only windows fully inside sustained audio
            continue;
        const double db = 20.0 * std::log10 ((ry + 1e-9) / rx);
        e.worstDipDb = std::min (e.worstDipDb, db);
        e.worstBoostDb = std::max (e.worstBoostDb, db);
    }
    return e;
}

double pitchStdDev (const PitchTrack& t, double t0, double t1)
{
    std::vector<double> v;
    for (size_t i = 0; i < t.frames.size(); ++i)
    {
        const double s = (double) t.frameToSample (i) / t.sampleRate;
        if (s >= t0 && s < t1 && t.isVoiced (i))
            v.push_back (t.midi (i));
    }
    if (v.size() < 2) return 0.0;
    double m = 0.0;
    for (double d : v) m += d;
    m /= (double) v.size();
    double var = 0.0;
    for (double d : v) var += (d - m) * (d - m);
    return std::sqrt (var / (double) v.size());
}

bool finite (const std::vector<float>& y)
{
    for (float v : y)
        if (! std::isfinite (v)) return false;
    return true;
}
}

// Two legato notes shifted in opposite directions by an octave: boundary must not click.
TEST ("qa: large opposite shifts at a legato note boundary")
{
    for (double sr : { 44100.0, 48000.0, 96000.0 })
    {
        const auto x = signals::voice (sr, 1.4, [] (double t) { return t < 0.1 || t > 1.3 ? 0.0 : (t < 0.7 ? 196.0 : 233.08); });
        const auto a = analyse (x.data(), (int64_t) x.size(), sr);
        CHECK_MSG (a.notes.size() == 2, "%.0f: %zu notes", sr, a.notes.size());
        if (a.notes.size() != 2) continue;

        for (auto [s1, s2] : { std::pair { 12.0, -12.0 }, std::pair { -12.0, 12.0 }, std::pair { 7.0, -7.0 } })
        {
            auto notes = a.notes;
            notes[0].pitchShift = s1;
            notes[1].pitchShift = s2;
            const auto y = renderNotes (x, a, notes);
            CHECK (finite (y));
            const double ratio = maxCurvature (y) / maxCurvature (x);
            // Curvature grows with pitch ratio squared; allow 1.5x on top of that.
            const double allowed = 1.5 * std::pow (std::exp2 (std::max (s1, s2) / 12.0), 2.0);
            CHECK_MSG (ratio <= allowed, "%.0f Hz sr, shifts %+.0f/%+.0f: curvature ratio %.2f (allowed %.2f)", sr, s1, s2, ratio, allowed);
            const auto env = envelopeDeviation (x, y, sr);
            CHECK_MSG (env.worstDipDb > -6.0 && env.worstBoostDb < 6.0, "%.0f Hz sr, shifts %+.0f/%+.0f: envelope %.1f..%+.1f dB",
                       sr, s1, s2, env.worstDipDb, env.worstBoostDb);
        }
    }
}

// BL-041 at 48 / 96 kHz (existing suite only covers 44.1 kHz).
TEST ("qa: shift accuracy and level at 48/96 kHz, +-12 st")
{
    for (double sr : { 48000.0, 96000.0 })
        for (double hz : { 110.0, 220.0, 392.0 })
        {
            const auto x = signals::voice (sr, 1.2, [=] (double t) { return t < 0.1 || t > 1.1 ? 0.0 : hz; });
            const auto a = analyse (x.data(), (int64_t) x.size(), sr);
            if (a.notes.size() != 1) { CHECK_MSG (false, "%.0f/%.0f: %zu notes", sr, hz, a.notes.size()); continue; }
            for (double shift : { -12.0, -5.0, 5.0, 12.0 })
            {
                if (hz * std::exp2 (shift / 12.0) < 65.0) continue;
                auto notes = a.notes;
                notes[0].pitchShift = shift;
                const auto y = renderNotes (x, a, notes);
                const auto t = PitchDetector().analyse (y.data(), (int64_t) y.size(), sr);
                const double got = signals::medianMidi (t, 0.25, 0.95);
                CHECK_MSG (std::abs (got - (hzToMidi (hz) + shift)) < 0.05, "%.0f sr %.0f Hz %+.0f: got %.3f", sr, hz, shift, got);
                const double lvl = 20.0 * std::log10 (signals::rms (y, (size_t) (0.2 * sr), (size_t) (1.0 * sr)) / signals::rms (x, (size_t) (0.2 * sr), (size_t) (1.0 * sr)));
                CHECK_MSG (std::abs (lvl) < 3.0, "%.0f sr %.0f Hz %+.0f: level %.2f dB", sr, hz, shift, lvl);
            }
        }
}

TEST ("qa: modulation 0 / 200 %, drift 100 %")
{
    const double sr = 44100.0;
    // Vibrato (+-0.5 st @ 5.5 Hz) on a slow upward drift of 0.8 st over the note.
    const auto x = signals::voice (sr, 1.6, [] (double t)
    {
        if (t < 0.1 || t > 1.5) return 0.0;
        return 220.0 * std::exp2 ((0.5 * std::sin (2 * M_PI * 5.5 * t) + 0.8 * (t - 0.1) / 1.4) / 12.0);
    });
    const auto a = analyse (x.data(), (int64_t) x.size(), sr);
    CHECK_MSG (a.notes.size() == 1, "%zu notes", a.notes.size());
    if (a.notes.size() != 1) return;
    const double src = pitchStdDev (a.track, 0.4, 1.2);

    auto probe = [&] (double mod, double drift)
    {
        auto notes = a.notes;
        notes[0].modulationScale = mod;
        notes[0].driftCorrection = drift;
        const auto y = renderNotes (x, a, notes);
        CHECK (finite (y));
        const auto env = envelopeDeviation (x, y, sr);
        CHECK_MSG (env.worstDipDb > -6.0 && env.worstBoostDb < 6.0, "mod %.0f drift %.0f: envelope %.1f..%+.1f dB", mod, drift, env.worstDipDb, env.worstBoostDb);
        const double curv = maxCurvature (y) / maxCurvature (x);
        CHECK_MSG (curv < 2.5, "mod %.0f drift %.0f: curvature ratio %.2f", mod, drift, curv);
        return PitchDetector().analyse (y.data(), (int64_t) y.size(), sr);
    };

    const double sd0 = pitchStdDev (probe (0.0, 0.0), 0.4, 1.2);
    const double sd2 = pitchStdDev (probe (2.0, 0.0), 0.4, 1.2);
    CHECK_MSG (sd0 < 0.6 * src, "mod 0: std-dev %.3f vs source %.3f", sd0, src);
    CHECK_MSG (sd2 > 1.5 * src, "mod 200%%: std-dev %.3f vs source %.3f", sd2, src);

    // Drift 100 % + modulation 0 => nearly flat at the centre.
    const auto flat = probe (0.0, 1.0);
    const double sdFlat = pitchStdDev (flat, 0.4, 1.2);
    CHECK_MSG (sdFlat < 0.1, "drift 100%% + mod 0: std-dev %.3f st", sdFlat);
    const double centre = signals::medianMidi (flat, 0.4, 1.2);
    CHECK_MSG (std::abs (centre - a.notes[0].originalPitch) < 0.1, "flattened centre %.3f vs note %.3f", centre, a.notes[0].originalPitch);
}

TEST ("qa: notes touching file edges")
{
    const double sr = 44100.0;
    const auto x = signals::voice (sr, 0.8, [] (double) { return 247.0; }); // voiced from sample 0 to the end
    const auto a = analyse (x.data(), (int64_t) x.size(), sr);
    CHECK (! a.notes.empty());
    for (double shift : { -12.0, -5.0, 5.0, 12.0 })
    {
        auto notes = a.notes;
        for (auto& n : notes) n.pitchShift = shift;
        const auto y = renderNotes (x, a, notes);
        CHECK (y.size() == x.size() && finite (y));
        const auto env = envelopeDeviation (x, y, sr);
        CHECK_MSG (env.worstDipDb > -6.0, "edge shift %+.0f: envelope dip %.1f dB", shift, env.worstDipDb);
    }
    // Degenerate inputs.
    std::vector<float> tiny (5, 0.1f);
    const auto at = analyse (tiny.data(), 5, sr);
    CHECK (renderNotes (tiny, at, at.notes).size() == 5);
    const auto ae = analyse (nullptr, 0, sr);
    CHECK (render (nullptr, 0, ae.track, ae.marks, ae.notes).empty());
}

// Upward shifts must not turn consonants (unvoiced audio next to voiced notes) into silence.
// Real vocals at +5..+12 st showed 60-970 ms of exact digital silence (see QA report).
TEST ("qa: no dropouts around consonants with upward shifts")
{
    const double sr = 44100.0;
    for (int variant : { 1, 3 })
    {
        // 1: noise burst over a continuous voice; 3: voice - 100 ms noise consonant - voice.
        auto x = signals::voice (sr, 1.2, [&] (double t)
        {
            if (t < 0.1 || t > 1.1 || (variant == 3 && t > 0.5 && t < 0.6)) return 0.0;
            return t < 0.5 ? 220.0 : 247.0;
        });
        const auto nz = signals::noise (sr, 1.2, 0.15f, 5);
        for (size_t i = (size_t) (0.5 * sr); i < (size_t) (0.6 * sr); ++i)
            x[i] += nz[i];
        const auto a = analyse (x.data(), (int64_t) x.size(), sr);
        for (double shift : { 5.0, 7.0, 12.0 })
        {
            auto notes = a.notes;
            for (auto& n : notes) n.pitchShift = shift;
            const auto y = renderNotes (x, a, notes);
            int silent = 0;
            const auto w = (size_t) (0.01 * sr);
            for (size_t s = 0; s + w <= x.size(); s += w)
                if (signals::rms (x, s, s + w) >= 0.02 && signals::rms (y, s, s + w) < 0.1 * signals::rms (x, s, s + w))
                    ++silent;
            CHECK_MSG (silent == 0, "variant %d shift %+.0f: %d x 10 ms windows dropped to silence", variant, shift, silent);
        }
    }
}

// ---- real recordings: metrics only --------------------------------------------------------
static void realFiles (const juce::StringArray& paths)
{
    juce::AudioFormatManager fm;
    fm.registerBasicFormats();
    std::printf ("%-44s %5s %11s %11s %11s %11s %11s %11s\n", "file (curv ratio / env dip dB)", "sr", "+12", "-12", "mod0", "mod2", "drift1", "alt+-7");
    for (const auto& p : paths)
    {
        std::unique_ptr<juce::AudioFormatReader> r (fm.createReaderFor (juce::File (p)));
        if (r == nullptr) continue;
        const int len = (int) r->lengthInSamples;
        juce::AudioBuffer<float> buf ((int) r->numChannels, len);
        r->read (&buf, 0, len, 0, true, true);
        std::vector<float> x ((size_t) len, 0.0f);
        for (int ch = 0; ch < buf.getNumChannels(); ++ch)
            juce::FloatVectorOperations::addWithMultiply (x.data(), buf.getReadPointer (ch), 1.0f / (float) buf.getNumChannels(), len);
        const double sr = r->sampleRate;
        const auto a = analyse (x.data(), (int64_t) x.size(), sr);
        const double cx = maxCurvature (x);

        auto cell = [&] (const std::function<void (Note&, size_t)>& f)
        {
            auto notes = a.notes;
            for (size_t i = 0; i < notes.size(); ++i) f (notes[i], i);
            const auto y = renderNotes (x, a, notes);
            char s[32];
            std::snprintf (s, sizeof s, "%5.2f/%5.1f", maxCurvature (y) / cx, envelopeDeviation (x, y, sr).worstDipDb);
            return std::string (s);
        };
        if (std::getenv ("QA_LOCATE") != nullptr)
        {
            // Dropout locator for +12 st: 10 ms windows where the output is (near) silent but the source is not.
            auto notes = a.notes;
            for (auto& n : notes) n.pitchShift = std::atof (std::getenv ("QA_LOCATE"));
            const auto y = renderNotes (x, a, notes);
            const auto w = (size_t) (0.01 * sr);
            int count = 0;
            for (size_t s = 0; s + w <= x.size(); s += w)
            {
                const double rx = signals::rms (x, s, s + w), ry = signals::rms (y, s, s + w);
                if (rx >= 0.05 && ry < 0.1 * rx && count++ < 8)
                {
                    const auto fr = (size_t) ((double) s / a.track.hop);
                    const Note* in = nullptr;
                    for (auto& n : notes) if ((int64_t) s >= n.start && (int64_t) s < n.end) in = &n;
                    std::printf ("  dropout t=%.3fs src rms %.3f out rms %.5f  f0 %.1f voiced %d inNote %d\n", (double) s / sr, rx, ry,
                                 a.track.frames[std::min (fr, a.track.frames.size() - 1)].f0, (int) a.track.isVoiced (fr), in != nullptr);
                }
            }
            std::printf ("  %d dropout windows\n", count);
        }
        std::printf ("%-44.44s %5.0f %11s %11s %11s %11s %11s %11s\n", juce::File (p).getFileName().toRawUTF8(), sr,
                     cell ([] (Note& n, size_t) { n.pitchShift = 12; }).c_str(),
                     cell ([] (Note& n, size_t) { n.pitchShift = -12; }).c_str(),
                     cell ([] (Note& n, size_t) { n.modulationScale = 0; }).c_str(),
                     cell ([] (Note& n, size_t) { n.modulationScale = 2; }).c_str(),
                     cell ([] (Note& n, size_t) { n.driftCorrection = 1; }).c_str(),
                     cell ([] (Note& n, size_t i) { n.pitchShift = i % 2 ? -7 : 7; }).c_str());
        std::fflush (stdout);
    }
}

int main (int argc, char** argv)
{
    if (argc > 1 && std::strcmp (argv[1], "--files") == 0)
    {
        juce::StringArray paths;
        for (int i = 2; i < argc; ++i) paths.add (argv[i]);
        realFiles (paths);
        return 0;
    }
    const char* filter = argc > 1 ? argv[1] : nullptr;
    int run = 0;
    for (auto& c : cantor_test::registry())
    {
        if (filter && ! std::strstr (c.name, filter)) continue;
        const int before = cantor_test::failures();
        c.fn();
        std::printf ("%s %s\n", cantor_test::failures() == before ? "[ OK ]" : "[FAIL]", c.name);
        ++run;
    }
    std::printf ("%d tests, %d failed checks\n", run, cantor_test::failures());
    return cantor_test::failures() == 0 && run > 0 ? 0 : 1;
}
