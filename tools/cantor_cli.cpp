// Offline analysis / render / benchmark of real recordings (QA, BL-017).
//
//   cantor_cli analyse <in>
//   cantor_cli render <in> <out.wav> [--shift st] [--correct 0..1] [--drift 0..1] [--mod 0..2]
//                     [--move note seconds] [--stretch note factor]   (repeatable)
//   cantor_cli bench <file-or-dir>...
//   cantor_cli midi <in> <out.mid> [--bass] [--bpm N] [--musical root 0-11 major|minor] [--grid beats] [--strength 0..1]

#include <juce_audio_basics/juce_audio_basics.h>
#include <juce_audio_formats/juce_audio_formats.h>

#include "cantor/MidiExport.h"
#include "cantor/LivePitch.h"
#include "cantor/PitchDetector.h"
#include "cantor/Resynth.h"

#include <chrono>
#include <cmath>
#include <cstdio>

namespace
{
    struct Audio { std::vector<float> mono; double sampleRate = 0.0; };

    Audio readMono (const juce::File& file)
    {
        juce::AudioFormatManager formats;
        formats.registerBasicFormats();
        std::unique_ptr<juce::AudioFormatReader> reader (formats.createReaderFor (file));
        if (reader == nullptr)
            return {};
        const auto length = (int) reader->lengthInSamples;
        juce::AudioBuffer<float> buf ((int) reader->numChannels, length);
        reader->read (&buf, 0, length, 0, true, true);
        Audio a { std::vector<float> ((size_t) length, 0.0f), reader->sampleRate };
        for (int ch = 0; ch < buf.getNumChannels(); ++ch)
            juce::FloatVectorOperations::addWithMultiply (a.mono.data(), buf.getReadPointer (ch), 1.0f / (float) buf.getNumChannels(), length);
        return a;
    }

    bool writeWav (const juce::File& file, const std::vector<float>& audio, double sampleRate)
    {
        file.deleteFile();
        auto stream = file.createOutputStream();
        if (stream == nullptr)
            return false;
        juce::WavAudioFormat wav;
        std::unique_ptr<juce::AudioFormatWriter> writer (wav.createWriterFor (stream.get(), sampleRate, 1, 24, {}, 0));
        if (writer == nullptr)
            return false;
        stream.release();
        const float* ch[] = { audio.data() };
        return writer->writeFromFloatArrays (ch, 1, (int) audio.size());
    }

    double seconds (std::chrono::steady_clock::time_point since)
    {
        return std::chrono::duration<double> (std::chrono::steady_clock::now() - since).count();
    }

    double snrDb (const std::vector<float>& a, const std::vector<float>& b)
    {
        double s = 0.0, e = 0.0;
        for (size_t i = 0; i < std::min (a.size(), b.size()); ++i)
        {
            s += (double) a[i] * a[i];
            e += ((double) a[i] - b[i]) * ((double) a[i] - b[i]);
        }
        return e == 0.0 ? 300.0 : 10.0 * std::log10 (s / e);
    }

    /** Median over notes of |re-detected centre - target| in cents (notes >= 100 ms). */
    double pitchErrorCents (const std::vector<float>& rendered, double sr, const cantor::NoteList& notes)
    {
        cantor::PitchDetector::Params wide; // shifted audio can leave the normal vocal range
        wide.minHz = 40.0;
        wide.maxHz = 2300.0;
        const auto track = cantor::PitchDetector (wide).analyse (rendered.data(), (int64_t) rendered.size(), sr);
        std::vector<double> errs;
        for (const auto& n : notes)
        {
            if (n.muted || (double) (n.end - n.start) / sr < 0.1)
                continue;
            if (auto c = cantor::measurePitchCentre (track, n.outputStart(), n.outputEnd()))
            {
                // Expression edits move the measured centre; only pure shifts have an exact target.
                if (n.driftCorrection == 0.0 && n.modulationScale == 1.0)
                    errs.push_back (100.0 * std::abs (*c - n.pitch()));
            }
        }
        if (errs.empty())
            return -1.0;
        std::nth_element (errs.begin(), errs.begin() + (ptrdiff_t) errs.size() / 2, errs.end());
        return errs[errs.size() / 2];
    }

    void printNotes (const cantor::NoteList& notes, double sr)
    {
        static const char* names[] = { "C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B" };
        for (const auto& n : notes)
        {
            const int midi = (int) std::lround (n.originalPitch);
            std::printf ("  #%-3u %8.3fs - %8.3fs  %-2s%d %+5.0f cents\n", n.id, (double) n.start / sr, (double) n.end / sr,
                         names[((midi % 12) + 12) % 12], midi / 12 - 1, 100.0 * (n.originalPitch - midi));
        }
    }

    int analyseCommand (const juce::File& in)
    {
        auto a = readMono (in);
        if (a.mono.empty()) { std::fprintf (stderr, "cannot read %s\n", in.getFullPathName().toRawUTF8()); return 1; }
        const auto t = std::chrono::steady_clock::now();
        const auto an = cantor::analyse (a.mono.data(), (int64_t) a.mono.size(), a.sampleRate);
        size_t voiced = 0;
        for (size_t i = 0; i < an.track.frames.size(); ++i) voiced += an.track.isVoiced (i);
        std::printf ("%s: %.1fs @ %.0f Hz, analysed in %.2fs, %zu notes, %.0f%% voiced frames\n",
                     in.getFileName().toRawUTF8(), (double) a.mono.size() / a.sampleRate, a.sampleRate, seconds (t),
                     an.notes.size(), 100.0 * (double) voiced / (double) std::max<size_t> (1, an.track.frames.size()));
        printNotes (an.notes, a.sampleRate);
        return 0;
    }

    /** Hash of the full analysis (every frame's f0/confidence/rms and every note): a refactor of the
        analysis must leave it unchanged. */
    int hashCommand (const juce::StringArray& files)
    {
        for (const auto& name : files)
        {
            auto a = readMono (juce::File (name));
            if (a.mono.empty()) { std::printf ("unreadable %s\n", name.toRawUTF8()); continue; }
            const auto an = cantor::analyse (a.mono.data(), (int64_t) a.mono.size(), a.sampleRate);
            uint64_t h = 1469598103934665603ull;
            auto mix = [&h] (const void* p, size_t n) { auto* c = (const unsigned char*) p; for (size_t k = 0; k < n; ++k) { h ^= c[k]; h *= 1099511628211ull; } };
            for (const auto& f : an.track.frames) { mix (&f.f0, sizeof f.f0); mix (&f.confidence, sizeof f.confidence); mix (&f.rms, sizeof f.rms); }
            for (const auto& n : an.notes) { mix (&n.start, sizeof n.start); mix (&n.end, sizeof n.end); mix (&n.originalPitch, sizeof n.originalPitch); }
            std::printf ("%016llx %4zu notes %s\n", (unsigned long long) h, an.notes.size(), juce::File (name).getFileName().toRawUTF8());
        }
        return 0;
    }

    /** Streams each file through LivePitchTracker in random block sizes and compares it with the
        offline analysis: voicing agreement, pitch agreement, note counts, speed. */
    int liveCommand (const juce::StringArray& files)
    {
        for (const auto& name : files)
        {
            auto a = readMono (juce::File (name));
            if (a.mono.empty()) { std::printf ("unreadable %s\n", name.toRawUTF8()); continue; }
            const auto an = cantor::analyse (a.mono.data(), (int64_t) a.mono.size(), a.sampleRate);
            cantor::LivePitchTracker live (a.sampleRate);
            juce::Random rng (1);
            const auto t = std::chrono::steady_clock::now();
            for (size_t i = 0; i < a.mono.size();)
            {
                const int n = std::min ((int) (a.mono.size() - i), 1 + rng.nextInt (1024));
                live.push (a.mono.data() + i, n);
                i += (size_t) n;
            }
            const double took = seconds (t);
            const auto& fin = live.finalFrames();
            size_t both = 0, close = 0, offOnly = 0, liveOnly = 0, n = std::min (fin.size(), an.track.frames.size());
            for (size_t i = 0; i < n; ++i)
            {
                const bool v0 = an.track.isVoiced (i), v1 = fin[i] > 0.0f;
                if (v0 && v1) { ++both; close += std::abs (an.track.midi (i) - fin[i]) < 0.1; }
                else if (v0) ++offOnly;
                else if (v1) ++liveOnly;
            }
            const auto voiced = std::max<size_t> (1, both + offOnly);
            std::printf ("%-60.60s voiced: both %5.1f%% offline-only %4.1f%% live-only %4.1f%% | pitch within 0.1 st %5.1f%% | notes %3zu live / %3zu offline | %.0fx realtime\n",
                         juce::File (name).getFileName().toRawUTF8(), 100.0 * both / voiced, 100.0 * offOnly / voiced, 100.0 * liveOnly / voiced,
                         100.0 * close / std::max<size_t> (1, both), live.notes().size(), an.notes.size(), (double) a.mono.size() / a.sampleRate / took);
        }
        return 0;
    }

    int renderCommand (const juce::File& in, const juce::File& out, const juce::StringArray& args)
    {
        auto a = readMono (in);
        if (a.mono.empty()) { std::fprintf (stderr, "cannot read input\n"); return 1; }
        auto an = cantor::analyse (a.mono.data(), (int64_t) a.mono.size(), a.sampleRate);

        auto option = [&] (const char* name, double fallback)
        {
            const int i = args.indexOf (name);
            return i >= 0 && i + 1 < args.size() ? args[i + 1].getDoubleValue() : fallback;
        };
        const double shift = option ("--shift", 0.0), correct = option ("--correct", 0.0);
        const double drift = option ("--drift", 0.0), mod = option ("--mod", 1.0);

        for (auto& n : an.notes)
        {
            n.pitchShift = shift;
            if (correct > 0.0) n.pitchShift = cantor::NoteOps::centreCorrectionShift (n, correct);
            n.driftCorrection = drift;
            n.modulationScale = mod;
        }

        // Timing (note numbers as `analyse` prints them): --move N seconds, --stretch N factor.
        const auto length = (int64_t) a.mono.size(), minLength = (int64_t) (0.02 * a.sampleRate);
        for (int i = 0; i + 2 < args.size(); ++i)
        {
            const int index = args[i + 1].getIntValue() - 1;
            if ((args[i] != "--move" && args[i] != "--stretch") || index < 0 || index >= (int) an.notes.size())
                continue;
            const auto& note = an.notes[(size_t) index];
            const double value = args[i + 2].getDoubleValue();
            if (args[i] == "--move")
            {
                const auto want = (int64_t) std::llround (value * a.sampleRate);
                const auto got = cantor::NoteOps::moveTime (an.notes, { note.id }, want, length, minLength);
                std::printf ("note %d moved %+.3f s%s\n", index + 1, (double) got / a.sampleRate, got != want ? " (limited)" : "");
            }
            else
            {
                const auto end = note.outputStart() + (int64_t) std::llround ((double) (note.outputEnd() - note.outputStart()) * value);
                cantor::NoteOps::resizeTime (an.notes, note.id, true, end, length, minLength);
                std::printf ("note %d now %.3f s long (was %.3f s)\n", index + 1, (double) (note.outputEnd() - note.outputStart()) / a.sampleRate,
                             (double) (note.end - note.start) / a.sampleRate);
            }
        }

        const auto t = std::chrono::steady_clock::now();
        const auto y = cantor::render (a.mono.data(), (int64_t) a.mono.size(), an.track, an.marks, an.notes);
        const double renderTime = seconds (t);
        if (! writeWav (out, y, a.sampleRate)) { std::fprintf (stderr, "cannot write output\n"); return 1; }
        std::printf ("rendered %zu notes in %.2fs (%.0fx realtime); median pitch error %.1f cents\n",
                     an.notes.size(), renderTime, ((double) a.mono.size() / a.sampleRate) / renderTime,
                     pitchErrorCents (y, a.sampleRate, an.notes));
        return 0;
    }

    int benchCommand (const juce::StringArray& paths)
    {
        juce::Array<juce::File> files;
        for (const auto& p : paths)
        {
            juce::File f (p);
            if (f.isDirectory())
                files.addArray (f.findChildFiles (juce::File::findFiles, true, "*.wav;*.aif;*.aiff;*.flac"));
            else if (f.existsAsFile())
                files.add (f);
        }

        // jumps: octave-like leaps between neighbouring frames, which voices do not make.
        // grain: SNR of a 0.0002-cent shift, which exercises the resynthesis without audibly changing pitch.
        // holes: 10 ms windows that are > 30 dB below the source at +12 / -12 st.
        std::printf ("%-50s %5s %5s %5s %6s %6s | %6s %6s %6s %6s | %5s %5s %6s\n", "file", "secs", "notes", "jumps", "id-dB", "grain",
                     "+12 c", "+5 c", "-5 c", "-12 c", "hole+", "hole-", "x-rt");
        for (const auto& f : files)
        {
            auto a = readMono (f);
            if (a.mono.empty()) continue;
            const auto n = (int64_t) a.mono.size();
            const auto t = std::chrono::steady_clock::now();
            const auto an = cantor::analyse (a.mono.data(), n, a.sampleRate);
            int jumps = 0;
            for (size_t i = 1; i < an.track.frames.size(); ++i)
                jumps += an.track.isVoiced (i - 1) && an.track.isVoiced (i) && std::abs (an.track.midi (i) - an.track.midi (i - 1)) > 5.0;

            double errors[4];
            int holes[4] {}, k = 0;
            auto shifted = [&] (double st)
            {
                auto notes = an.notes;
                for (auto& note : notes) note.pitchShift = st;
                return std::make_pair (cantor::render (a.mono.data(), n, an.track, an.marks, notes), notes);
            };
            for (double st : { 12.0, 5.0, -5.0, -12.0 })
            {
                const auto [y, notes] = shifted (st);
                errors[k] = pitchErrorCents (y, a.sampleRate, notes);
                const int64_t w = (int64_t) (0.01 * a.sampleRate);
                for (int64_t s = 0; s + w <= n; s += w)
                {
                    double in = 0.0, out = 0.0;
                    for (int64_t i = s; i < s + w; ++i) { in += a.mono[(size_t) i] * a.mono[(size_t) i]; out += y[(size_t) i] * y[(size_t) i]; }
                    holes[k] += in / (double) w > 1e-5 && out < in * 1e-3;
                }
                ++k;
            }
            const double total = seconds (t);
            std::printf ("%-50.50s %5.1f %5zu %5d %6.1f %6.1f | %6.1f %6.1f %6.1f %6.1f | %5d %5d %6.1f\n", f.getFileName().toRawUTF8(), (double) n / a.sampleRate,
                         an.notes.size(), jumps, snrDb (a.mono, cantor::render (a.mono.data(), n, an.track, an.marks, an.notes)),
                         snrDb (a.mono, shifted (2e-6).first), errors[0], errors[1], errors[2], errors[3], holes[0], holes[3], ((double) n / a.sampleRate) / total);
        }
        return 0;
    }
}

namespace
{
    /** Hum-to-MIDI from a file; the written file is read back with JUCE's own MIDI reader as a check. */
    int midiCommand (const juce::File& in, const juce::File& out, const juce::StringArray& args)
    {
        const auto a = readMono (in);
        if (a.mono.empty()) { std::fprintf (stderr, "cannot read %s\n", in.getFullPathName().toRawUTF8()); return 1; }
        const auto an = cantor::analyse (a.mono.data(), (int64_t) a.mono.size(), a.sampleRate);
        cantor::MidiExportOptions o;
        for (int i = 3; i < args.size(); ++i)
        {
            if (args[i] == "--bass") cantor::applyInstrument (o, cantor::MidiInstrument::bass);
            else if (args[i] == "--bpm" && i + 1 < args.size()) o.bpm = args[++i].getDoubleValue();
            else if (args[i] == "--grid" && i + 1 < args.size()) o.gridBeats = args[++i].getDoubleValue();
            else if (args[i] == "--strength" && i + 1 < args.size()) o.quantiseStrength = args[++i].getDoubleValue();
            else if (args[i] == "--musical" && i + 2 < args.size())
            {
                o.mode = cantor::MidiExportOptions::Mode::musical;
                o.scale = { args[i + 2] == "minor" ? cantor::Scale::Type::minor : cantor::Scale::Type::major, args[i + 1].getIntValue() };
                i += 2;
            }
        }
        if (! (o.bpm > 0.0 && std::isfinite (o.bpm)) || ! (o.gridBeats > 0.0) || ! (o.quantiseStrength >= 0.0 && o.quantiseStrength <= 1.0))
        {
            std::fprintf (stderr, "--bpm and --grid must be positive numbers, --strength between 0 and 1\n");
            return 2;
        }
        const auto notes = cantor::notesToMidi (an.track, an.notes, (int64_t) a.mono.size(), o);
        const auto bytes = cantor::writeMidiFile (notes, o);
        out.deleteFile();
        if (! out.replaceWithData (bytes.data(), bytes.size())) { std::fprintf (stderr, "cannot write\n"); return 1; }

        juce::MidiFile check;
        juce::MemoryInputStream stream (bytes.data(), bytes.size(), false);
        if (! check.readFrom (stream)) { std::fprintf (stderr, "JUCE cannot read the file back\n"); return 1; }
        check.convertTimestampTicksToSeconds();
        int ons = 0, bends = 0;
        for (int t = 0; t < check.getNumTracks(); ++t)
            for (auto* e : *check.getTrack (t))
            {
                ons += e->message.isNoteOn();
                bends += e->message.isPitchWheel();
            }
        std::printf ("%zu notes, %d note-ons and %d bends read back by JUCE, %.2f s\n", notes.size(), ons, bends, check.getLastTimestamp());
        static const char* names[] = { "C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B" };
        for (const auto& n : notes)
            std::printf ("  %7.3f - %7.3f  %-2s%d  vel %3d  bends %zu\n", n.start, n.end, names[n.key % 12], n.key / 12 - 1, n.velocity, n.bends.size());
        return ons == (int) notes.size() ? 0 : 1;
    }
}

int main (int argc, char** argv)
{
    juce::StringArray args;
    for (int i = 1; i < argc; ++i)
        args.add (juce::CharPointer_UTF8 (argv[i]));

    if (args.size() >= 2 && args[0] == "analyse")
        return analyseCommand (juce::File (args[1]));
    if (args.size() >= 3 && args[0] == "render")
        return renderCommand (juce::File (args[1]), juce::File (args[2]), args);
    if (args.size() >= 3 && args[0] == "midi")
        return midiCommand (juce::File (args[1]), juce::File (args[2]), args);
    if (args.size() >= 2 && args[0] == "live")
    {
        args.remove (0);
        return liveCommand (args);
    }
    if (args.size() >= 2 && args[0] == "hash")
    {
        args.remove (0);
        return hashCommand (args);
    }
    if (args.size() >= 2 && args[0] == "bench")
    {
        args.remove (0);
        return benchCommand (args);
    }

    std::fprintf (stderr, "usage:\n  cantor_cli analyse <in>\n  cantor_cli render <in> <out.wav> [--shift st] [--correct 0..1] [--drift 0..1] [--mod 0..2]\n                 [--move note seconds] [--stretch note factor]\n  cantor_cli bench <file-or-dir>...\n  cantor_cli midi <in> <out.mid> [--bass] [--bpm N] [--musical root major|minor] [--grid beats] [--strength 0..1]\n");
    return 2;
}
