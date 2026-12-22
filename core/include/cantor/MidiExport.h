#pragma once

#include "cantor/NoteModel.h"

#include <cstdint>
#include <vector>

namespace cantor
{

/** Turning the edited notes of a take into MIDI (Hum-to-MIDI, BL-340). */
struct MidiExportOptions
{
    enum class Mode
    {
        faithful, // keys nearest the sung pitch; pitch bend carries everything else (cents, drift, vibrato, slides)
        musical   // keys snapped to the scale, timing quantised; pitch bend keeps only expression around the centre
    };
    Mode mode = Mode::faithful;

    double bpm = 120.0;
    int numerator = 4, denominator = 4;
    int ticksPerQuarter = 960;
    double offsetSeconds = 0.0;      // time of the take's first sample in the exported file

    bool pitchBend = true;
    int bendRangeSemitones = 2;      // sent as RPN 0 at the start of the file
    double bendIntervalSeconds = 0.01;

    // Musical mode only.
    Scale scale;
    double gridBeats = 0.25;         // quantise grid (0.25 = sixteenth notes in 4/4)
    double quantiseStrength = 1.0;   // 0 = keep timing, 1 = on the grid

    int channel = 0;                 // 0-15

    // Instrument shaping (BL-348), applied after the mode. Defaults change nothing.
    int transposeSemitones = 0;
    bool autoOctave = false;         // move everything by whole octaves so the median key is nearest targetCentreKey
    int targetCentreKey = 40;
    int lowestKey = 0, highestKey = 127; // notes outside are moved by octaves into the range (if it spans an octave)
    double minNoteSeconds = 0.0;     // shorter notes are dropped (blips, consonants)
    double legatoGapSeconds = 0.0;   // a gap shorter than this is closed by extending the earlier note
};

/** What the exported MIDI is meant to play (BL-348). */
enum class MidiInstrument
{
    asSung, // the melody where it was sung, with pitch bend
    bass    // Hum-to-Bass: octave(s) down into E1-G3 (centre E2), no pitch bend, blips dropped, legato
};

/** Sets the instrument shaping fields of `options` for `instrument` (other fields unchanged). */
void applyInstrument (MidiExportOptions& options, MidiInstrument instrument);

struct MidiNote
{
    double start = 0.0, end = 0.0;   // seconds, in the exported file
    int key = 60;
    int velocity = 100;
    /** Pitch bend in semitones from `key`, (time in seconds, value) from note start; empty without bend. */
    std::vector<std::pair<double, double>> bends;
};

/** MIDI notes for the take's unmuted notes in output time (after timing edits) at their edited pitch. */
std::vector<MidiNote> notesToMidi (const PitchTrack& track, const NoteList& notes, int64_t numSamples,
                                   const MidiExportOptions& options = {});

/** A simple synth voice playing `notes` (BL-343, MIDI preview): harmonic tone at key + pitch bend,
    5 ms attack, 30 ms release, level from velocity. Sample 0 is file time `fromSeconds`. */
std::vector<float> renderMidiPreview (const std::vector<MidiNote>& notes, double sampleRate, double fromSeconds, int64_t length,
                                      CancelFlag cancel = nullptr);

/** Standard MIDI File (format 0) with tempo, time signature, bend range and the notes. */
std::vector<uint8_t> writeMidiFile (const std::vector<MidiNote>& notes, const MidiExportOptions& options = {});

} // namespace cantor
