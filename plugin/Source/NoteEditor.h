#pragma once

#include "PluginProcessor.h"

#include <set>

/** Piano-roll note editor: keyboard, time ruler, note blobs, original and edited pitch
    curves, playhead. Notes are edited through the processor so every change is undoable
    and re-rendered. */
class NoteEditor : public juce::Component
{
public:
    explicit NoteEditor (CantorAudioProcessor&);

    /** Call when the processor's take or notes changed. */
    void refresh();
    /** Call regularly: repaints only when the playhead moved or the live recording view changed. */
    void updatePlayhead();
    /** True while the recording in progress is shown (BL-344); editing is off meanwhile. */
    bool isShowingLive() const { return liveShown; }
    /** The note being sung, e.g. "A3 +12 ct", or empty. */
    juce::String liveReadout() const;

    /** Selected notes, or every note when nothing is selected. */
    std::vector<uint32_t> targetIds() const;
    const std::set<uint32_t>& getSelection() const { return selection; }
    std::function<void()> onSelectionChanged;
    /** Where a note is drawn, in this component's coordinates. */
    juce::Rectangle<float> noteBounds (const cantor::Note&) const;

    /** Notes shaped by the loudness of the voice in them, or plain bars. */
    void setWaveformShown (bool);
    /** Zooms in time around the middle of the view. */
    void zoomTime (double factor);
    /** Shows the whole take. */
    void zoomToFit();

    void paint (juce::Graphics&) override;
    void resized() override;
    void mouseMove (const juce::MouseEvent&) override;
    void mouseDown (const juce::MouseEvent&) override;
    void mouseDrag (const juce::MouseEvent&) override;
    void mouseUp (const juce::MouseEvent&) override;
    void mouseDoubleClick (const juce::MouseEvent&) override;
    void mouseWheelMove (const juce::MouseEvent&, const juce::MouseWheelDetails&) override;
    bool keyPressed (const juce::KeyPress&) override;

private:
    static constexpr float keyboardWidth = 72.0f, rulerHeight = 40.0f, keyStripX = 44.0f;

    float timeToX (double seconds) const { return keyboardWidth + (float) ((seconds - viewStart) * pxPerSecond); }
    double xToTime (float x) const { return viewStart + (x - keyboardWidth) / pxPerSecond; }
    float midiToY (double midi) const { return rulerHeight + (float) ((viewTop - midi) * pxPerSemitone); }
    double sampleToSeconds (int64_t s) const;
    const cantor::Note* noteAt (juce::Point<float>) const;
    /** -1 / +1 when the point is on a note's start / end edge (drag to stretch), else 0. */
    int edgeAt (const cantor::Note&, juce::Point<float>) const;
    int64_t minNoteLength() const;
    void fitView();
    /** Outline of a note between the x positions `from` and `to`: a rounded bar, shaped by the voice's loudness
        when the waveform view is on. */
    juce::Path noteShape (juce::Rectangle<float> bounds, float from, float to) const;
    float loudness (double outputSample) const; // 0..1 of the take's loud level
    float playheadX() const;
    void repaintPlayheadStrip();
    void setSelection (std::set<uint32_t>);

    void paintGrid (juce::Graphics&);
    void paintCurves (juce::Graphics&);
    void paintNotes (juce::Graphics&);
    void paintRulerAndKeyboard (juce::Graphics&);
    double timeStep() const;
    void paintTimeLines (juce::Graphics&);
    void paintTimeLabels (juce::Graphics&);
    void paintLive (juce::Graphics&);
    void followLive();

    LiveCapture live;
    bool liveShown = false, liveCentrePending = false;
    std::shared_ptr<const TakeData> takeBeforeLive;
    double liveEndedAt = 0.0; // ms counter when recording stopped; 0 while recording
    double savedViewStart = 0.0;

    CantorAudioProcessor& processor;
    // Held: the processor may replace its take before the message that tells us so.
    std::shared_ptr<const TakeData> shownTake;
    std::vector<float> offsets; // edited - original pitch per analysis frame
    cantor::TimeMap timeMap;    // source -> output time (curves are drawn where they sound)

    bool waveformShown = true;
    std::vector<float> levels; // per analysis frame: 0..1 of the take's loud level, smoothed
    bool fitPending = false; // take shown before the component had a size
    int64_t shownPlayhead = 0; // the playhead is always drawn here, so a partial repaint never leaves an old one behind
    double viewStart = 0.0, viewTop = 72.0;
    double pxPerSecond = 120.0, pxPerSemitone = 14.0;

    std::set<uint32_t> selection;
    std::optional<uint32_t> dragAnchor;
    cantor::NoteList dragStartNotes;
    bool dragging = false;
    enum class DragMode { pitch, time, resizeStart, resizeEnd };
    DragMode dragMode = DragMode::pitch;
    int dragEdge = 0; // edge grabbed at mouse down
    bool collapseSelectionOnClick = false; // plain click on one of several selected notes
};
