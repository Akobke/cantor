#include "NoteEditor.h"

namespace
{
    namespace Palette
    {
        const juce::Colour background { 0xff1b1d22 }, blackKeyRow { 0xff17191d }, gridLine { 0xff2a2d34 };
        const juce::Colour note { 0xffd9893b }, noteSelected { 0xfff2b45c }, noteMuted { 0xff5a5d66 };
        const juce::Colour originalCurve { 0x60ffffff }, editedCurve { 0xff7fd4ff }, playhead { 0xffff5a5a };
        const juce::Colour outOfScale { 0xff121317 }, keyInScale { 0xff7fd4ff };
        const juce::Colour ruler { 0xff25282f }, text { 0xffb8bcc6 };
    }

    constexpr float dragThresholdPx = 3.0f;
    constexpr float edgeGrabPx = 4.0f;          // this close to a note's start or end: stretch
    constexpr double minNoteSeconds = 0.02;     // shortest a note can be stretched or squeezed to
    constexpr double minPxPerSecond = 10.0, maxPxPerSecond = 2000.0;
    constexpr double minPxPerSemitone = 5.0, maxPxPerSemitone = 48.0;

    bool isBlackKey (int midi)
    {
        const int pc = ((midi % 12) + 12) % 12;
        return pc == 1 || pc == 3 || pc == 6 || pc == 8 || pc == 10;
    }
}

NoteEditor::NoteEditor (CantorAudioProcessor& p) : processor (p)
{
    setWantsKeyboardFocus (true);
    refresh();
}

double NoteEditor::sampleToSeconds (int64_t s) const
{
    return shownTake != nullptr ? (double) s / shownTake->sampleRate : 0.0;
}

void NoteEditor::refresh()
{
    const auto* take = processor.getTake();
    if (take != shownTake)
    {
        shownTake = take;
        selection.clear();
        fitView();
    }

    // Drop selections of notes that no longer exist (undo, merge).
    std::set<uint32_t> alive;
    for (const auto& n : processor.getNotes())
        if (selection.count (n.id))
            alive.insert (n.id);
    if (alive != selection)
        setSelection (std::move (alive));

    offsets = shownTake != nullptr ? cantor::computePitchOffsets (shownTake->analysis.track, processor.getNotes())
                                   : std::vector<float> {};
    timeMap = shownTake != nullptr ? cantor::TimeMap (processor.getNotes(), (int64_t) shownTake->audio.size()) : cantor::TimeMap {};
    repaint();
}

void NoteEditor::updatePlayhead()
{
    const auto position = processor.getPlayheadPosition();
    if (position == shownPlayhead)
        return;
    shownPlayhead = position;
    repaint();
}

void NoteEditor::resized()
{
    if (fitPending)
        fitView();
}

void NoteEditor::fitView()
{
    fitPending = getHeight() <= (int) rulerHeight;
    viewStart = 0.0;
    if (shownTake == nullptr || shownTake->analysis.notes.empty())
        return;

    std::vector<double> pitches;
    for (const auto& n : shownTake->analysis.notes)
        pitches.push_back (n.originalPitch);
    std::sort (pitches.begin(), pitches.end());
    const double centre = pitches[pitches.size() / 2];
    const double visibleSemitones = std::max (1.0, ((double) getHeight() - rulerHeight) / pxPerSemitone);
    viewTop = std::round (centre + visibleSemitones / 2.0);
}

std::vector<uint32_t> NoteEditor::targetIds() const
{
    if (! selection.empty())
        return { selection.begin(), selection.end() };
    std::vector<uint32_t> all;
    for (const auto& n : processor.getNotes())
        all.push_back (n.id);
    return all;
}

void NoteEditor::setSelection (std::set<uint32_t> s)
{
    selection = std::move (s);
    if (onSelectionChanged)
        onSelectionChanged();
    repaint();
}

juce::Rectangle<float> NoteEditor::noteBounds (const cantor::Note& n) const
{
    const float x0 = timeToX (sampleToSeconds (n.outputStart()));
    const float x1 = timeToX (sampleToSeconds (n.outputEnd()));
    const float h = (float) pxPerSemitone * 0.9f;
    return { x0, midiToY (n.pitch()) - h / 2.0f, std::max (2.0f, x1 - x0), h };
}

int NoteEditor::edgeAt (const cantor::Note& n, juce::Point<float> p) const
{
    const auto r = noteBounds (n);
    if (r.getWidth() < 3.0f * edgeGrabPx || p.y < r.getY() - 2.0f || p.y > r.getBottom() + 2.0f)
        return 0;
    if (std::abs (p.x - r.getX()) <= edgeGrabPx)
        return -1;
    if (std::abs (p.x - r.getRight()) <= edgeGrabPx)
        return 1;
    return 0;
}

int64_t NoteEditor::minNoteLength() const
{
    return shownTake != nullptr ? (int64_t) (minNoteSeconds * shownTake->sampleRate) : 1;
}

const cantor::Note* NoteEditor::noteAt (juce::Point<float> p) const
{
    for (const auto& n : processor.getNotes())
        if (noteBounds (n).expanded (0.0f, 2.0f).contains (p))
            return &n;
    return nullptr;
}

// ---- painting ----------------------------------------------------------------

void NoteEditor::paint (juce::Graphics& g)
{
    g.fillAll (Palette::background);
    paintGrid (g);

    if (shownTake != nullptr)
    {
        g.saveState();
        g.reduceClipRegion (getLocalBounds().withTrimmedLeft ((int) keyboardWidth).withTrimmedTop ((int) rulerHeight));
        paintNotes (g);
        paintCurves (g);

        const double playSeconds = sampleToSeconds (processor.getPlayheadPosition() - shownTake->timelineStart);
        g.setColour (Palette::playhead);
        g.drawVerticalLine ((int) timeToX (playSeconds), rulerHeight, (float) getHeight());
        g.restoreState();
    }
    else
    {
        g.setColour (Palette::text);
        g.drawFittedText ("Arm Transfer and play your vocal in the host,\nor drop / load an audio file.",
                          getLocalBounds(), juce::Justification::centred, 2);
    }

    paintRulerAndKeyboard (g);
}

void NoteEditor::paintGrid (juce::Graphics& g)
{
    const auto scale = processor.getScale();
    const bool showScale = scale.type != cantor::Scale::Type::chromatic;
    const int lowest = (int) std::floor (viewTop - ((double) getHeight() - rulerHeight) / pxPerSemitone) - 1;
    for (int m = (int) std::ceil (viewTop); m >= lowest; --m)
    {
        const float y = midiToY (m + 0.5);
        if (showScale ? ! scale.contains (m) : isBlackKey (m))
        {
            g.setColour (showScale ? Palette::outOfScale : Palette::blackKeyRow);
            g.fillRect (keyboardWidth, y, (float) getWidth() - keyboardWidth, (float) pxPerSemitone);
        }
        if (m % 12 == 0)
        {
            g.setColour (Palette::gridLine);
            g.drawHorizontalLine ((int) (y + pxPerSemitone), keyboardWidth, (float) getWidth());
        }
    }
}

void NoteEditor::paintCurves (juce::Graphics& g)
{
    const auto& track = shownTake->analysis.track;
    const double t0 = xToTime (keyboardWidth), t1 = xToTime ((float) getWidth());
    // Frames are in source time; the view shows output time.
    const double s0 = timeMap.sourceAt (t0 * track.sampleRate), s1 = timeMap.sourceAt (t1 * track.sampleRate);
    const auto first = (size_t) std::max (0.0, s0 / track.hop - 1);
    const auto last = std::min (track.frames.size(), (size_t) std::max (0.0, s1 / track.hop + 2));

    for (const bool edited : { false, true })
    {
        juce::Path path;
        bool drawing = false;
        for (size_t i = first; i < last; ++i)
        {
            if (! track.isVoiced (i)) { drawing = false; continue; }
            const double midi = track.midi (i) + (edited && i < offsets.size() ? offsets[i] : 0.0f);
            const auto at = (int64_t) std::llround (timeMap.outputAt ((double) track.frameToSample (i)));
            const juce::Point<float> p (timeToX (sampleToSeconds (at)), midiToY (midi));
            if (drawing) path.lineTo (p); else path.startNewSubPath (p);
            drawing = true;
        }
        g.setColour (edited ? Palette::editedCurve : Palette::originalCurve);
        g.strokePath (path, juce::PathStrokeType (edited ? 1.6f : 1.0f));
    }
}

void NoteEditor::paintNotes (juce::Graphics& g)
{
    for (const auto& n : processor.getNotes())
    {
        const auto r = noteBounds (n);
        if (r.getRight() < keyboardWidth || r.getX() > (float) getWidth())
            continue;

        const bool selected = selection.count (n.id) > 0;
        if (n.muted)
        {
            g.setColour (Palette::noteMuted);
            g.drawRoundedRectangle (r, 3.0f, 1.0f);
        }
        else
        {
            g.setColour ((selected ? Palette::noteSelected : Palette::note).withAlpha (0.85f));
            g.fillRoundedRectangle (r, 3.0f);
        }
        if (selected)
        {
            g.setColour (juce::Colours::white);
            g.drawRoundedRectangle (r, 3.0f, 1.2f);
        }
    }
}

void NoteEditor::paintRulerAndKeyboard (juce::Graphics& g)
{
    g.setColour (Palette::ruler);
    g.fillRect (0.0f, 0.0f, (float) getWidth(), rulerHeight);
    g.fillRect (0.0f, rulerHeight, keyboardWidth, (float) getHeight() - rulerHeight);
    g.setFont (11.0f);

    // Time ruler: pick a tick spacing of at least ~70 px.
    double step = 0.01;
    for (double s : { 0.01, 0.05, 0.1, 0.25, 0.5, 1.0, 2.0, 5.0, 10.0, 30.0, 60.0 })
        if ((step = s) * pxPerSecond >= 70.0)
            break;
    g.setColour (Palette::text);
    for (double t = std::floor (viewStart / step) * step; timeToX (t) < (float) getWidth(); t += step)
    {
        const float x = timeToX (t);
        if (x < keyboardWidth)
            continue;
        g.drawVerticalLine ((int) x, rulerHeight - 6.0f, rulerHeight);
        g.drawText (juce::String (t, step < 1.0 ? 2 : 0) + "s", (int) x + 3, 2, 60, (int) rulerHeight - 6, juce::Justification::left);
    }

    const auto scale = processor.getScale();
    const bool showScale = scale.type != cantor::Scale::Type::chromatic;

    // Keyboard, marking the scale's keys, with a label at each C.
    const int lowest = (int) std::floor (viewTop - ((double) getHeight() - rulerHeight) / pxPerSemitone) - 1;
    for (int m = (int) std::ceil (viewTop); m >= lowest; --m)
    {
        const float y = midiToY (m + 0.5);
        if (y < rulerHeight - (float) pxPerSemitone)
            continue;
        g.setColour (isBlackKey (m) ? juce::Colour (0xff111215) : juce::Colour (0xffd6d8dc));
        g.fillRect (keyboardWidth - 14.0f, std::max (y, rulerHeight), 14.0f, (float) pxPerSemitone - 1.0f);
        if (showScale && scale.contains (m) && y >= rulerHeight)
        {
            g.setColour (Palette::keyInScale);
            g.fillRect (keyboardWidth - 4.0f, y, 4.0f, (float) pxPerSemitone - 1.0f);
        }
        if (m % 12 == 0 && y >= rulerHeight)
        {
            g.setColour (Palette::text);
            g.drawText ("C" + juce::String (m / 12 - 1), 2, (int) y, (int) keyboardWidth - 18, (int) pxPerSemitone,
                        juce::Justification::centredLeft);
        }
    }
}

// ---- interaction ---------------------------------------------------------------

void NoteEditor::mouseMove (const juce::MouseEvent& e)
{
    const auto* hit = shownTake != nullptr && e.position.x >= keyboardWidth && e.position.y >= rulerHeight ? noteAt (e.position) : nullptr;
    setMouseCursor (hit != nullptr && edgeAt (*hit, e.position) != 0 ? juce::MouseCursor::LeftRightResizeCursor
                                                                       : juce::MouseCursor::NormalCursor);
}

void NoteEditor::mouseDown (const juce::MouseEvent& e)
{
    grabKeyboardFocus();
    dragAnchor.reset();
    dragging = false;
    dragEdge = 0;
    collapseSelectionOnClick = false;

    // Custom scale: click piano keys to choose its notes.
    auto scale = processor.getScale();
    if (e.position.x < keyboardWidth && e.position.y >= rulerHeight && scale.type == cantor::Scale::Type::custom)
    {
        const int midi = (int) std::lround (viewTop - (e.position.y - rulerHeight) / pxPerSemitone);
        scale.customMask ^= (uint16_t) (1 << (((midi % 12) + 12) % 12));
        processor.setScale (scale);
        return;
    }

    if (shownTake == nullptr || e.position.x < keyboardWidth)
        return;

    if (e.position.y < rulerHeight)
    {
        const auto seconds = std::max (0.0, xToTime (e.position.x));
        processor.setPreviewPosition (shownTake->timelineStart + (int64_t) (seconds * shownTake->sampleRate));
        repaint();
        return;
    }

    if (const auto* hit = noteAt (e.position))
    {
        auto s = selection;
        if (e.mods.isShiftDown())
        {
            if (! s.erase (hit->id))
                s.insert (hit->id);
        }
        else if (! s.count (hit->id))
        {
            s = { hit->id };
        }
        else
        {
            collapseSelectionOnClick = s.size() > 1;
        }
        dragEdge = e.mods.isShiftDown() ? 0 : edgeAt (*hit, e.position);
        if (dragEdge != 0) // stretching acts on the grabbed note only
        {
            s = { hit->id };
            collapseSelectionOnClick = false;
        }
        setSelection (std::move (s));
        dragAnchor = hit->id;
        dragStartNotes = processor.getNotes();
    }
    else if (! e.mods.isShiftDown())
    {
        setSelection ({});
    }
}

void NoteEditor::mouseDrag (const juce::MouseEvent& e)
{
    if (! dragAnchor || ! selection.count (*dragAnchor))
        return;
    const float dx = (float) e.getDistanceFromDragStartX(), dy = (float) e.getDistanceFromDragStartY();
    if (! dragging && std::max (std::abs (dx), std::abs (dy)) < dragThresholdPx)
        return;

    if (! dragging)
    {
        // The first movement decides: an edge stretches, sideways moves in time, up/down changes pitch.
        dragMode = dragEdge < 0 ? DragMode::resizeStart
                 : dragEdge > 0 ? DragMode::resizeEnd
                 : std::abs (dx) > std::abs (dy) ? DragMode::time : DragMode::pitch;
        processor.beginGesture();
        dragging = true;
    }

    auto edited = dragStartNotes;
    const auto* anchor = cantor::NoteOps::find (edited, *dragAnchor);
    if (anchor == nullptr || shownTake == nullptr)
        return;

    const auto length = (int64_t) shownTake->audio.size();
    if (dragMode == DragMode::time)
    {
        const auto delta = (int64_t) std::llround (dx / pxPerSecond * shownTake->sampleRate);
        cantor::NoteOps::moveTime (edited, { selection.begin(), selection.end() }, delta, length, minNoteLength());
        processor.updateDuringGesture (edited);
        return;
    }
    if (dragMode != DragMode::pitch)
    {
        const bool endEdge = dragMode == DragMode::resizeEnd;
        const auto grabbed = endEdge ? anchor->outputEnd() : anchor->outputStart();
        const auto position = grabbed + (int64_t) std::llround (dx / pxPerSecond * shownTake->sampleRate);
        cantor::NoteOps::resizeTime (edited, *dragAnchor, endEdge, position, length, minNoteLength());
        processor.updateDuringGesture (edited);
        return;
    }

    // Default: the grabbed note's pitch snaps to the scale. Alt: free (cents).
    const double raw = -e.getDistanceFromDragStartY() / pxPerSemitone;
    const double startPitch = anchor->pitch();
    const double delta = e.mods.isAltDown() ? raw : processor.getScale().nearest (startPitch + raw) - startPitch;

    for (auto& n : edited)
        if (selection.count (n.id))
            n.pitchShift += delta;
    processor.updateDuringGesture (edited);
}

void NoteEditor::mouseUp (const juce::MouseEvent&)
{
    if (collapseSelectionOnClick && ! dragging && dragAnchor)
        setSelection ({ *dragAnchor });
    dragging = false;
    dragAnchor.reset();
}

void NoteEditor::mouseDoubleClick (const juce::MouseEvent& e)
{
    if (shownTake == nullptr || e.position.x < keyboardWidth || e.position.y < rulerHeight)
        return;
    if (const auto* hit = noteAt (e.position))
    {
        const auto id = hit->id;
        const auto position = (int64_t) timeMap.sourceAt (xToTime (e.position.x) * shownTake->sampleRate);
        const auto& track = shownTake->analysis.track;
        processor.applyEdit ([&] (cantor::NoteList& notes) { return cantor::NoteOps::split (notes, track, id, position); });
    }
}

void NoteEditor::mouseWheelMove (const juce::MouseEvent& e, const juce::MouseWheelDetails& w)
{
    if (e.mods.isCommandDown())
    {
        const double anchorTime = xToTime (e.position.x);
        pxPerSecond = juce::jlimit (minPxPerSecond, maxPxPerSecond, pxPerSecond * std::exp2 (w.deltaY * 2.0));
        viewStart = anchorTime - (e.position.x - keyboardWidth) / pxPerSecond;
    }
    else if (e.mods.isAltDown())
    {
        const double anchorMidi = viewTop - (e.position.y - rulerHeight) / pxPerSemitone;
        pxPerSemitone = juce::jlimit (minPxPerSemitone, maxPxPerSemitone, pxPerSemitone * std::exp2 (w.deltaY * 2.0));
        viewTop = anchorMidi + (e.position.y - rulerHeight) / pxPerSemitone;
    }
    else if (e.mods.isShiftDown() || std::abs (w.deltaX) > std::abs (w.deltaY))
    {
        const float d = std::abs (w.deltaX) > 0.0f ? w.deltaX : w.deltaY;
        viewStart -= d * 400.0 / pxPerSecond;
    }
    else
    {
        viewTop += w.deltaY * 12.0;
    }
    viewStart = std::max (-1.0, viewStart);
    repaint();
}

bool NoteEditor::keyPressed (const juce::KeyPress& key)
{
    const auto mods = key.getModifiers();
    const int code = key.getKeyCode();

    if (mods.isCommandDown() && (code == 'Z' || code == 'z'))
        return mods.isShiftDown() ? processor.redo() || true : processor.undo() || true;

    if (mods.isCommandDown() && (code == 'A' || code == 'a'))
    {
        std::set<uint32_t> all;
        for (const auto& n : processor.getNotes())
            all.insert (n.id);
        setSelection (std::move (all));
        return true;
    }

    if (key == juce::KeyPress::deleteKey || key == juce::KeyPress::backspaceKey)
    {
        const auto ids = selection;
        processor.applyEdit ([&] (cantor::NoteList& notes)
        {
            bool allMuted = true;
            for (auto& n : notes)
                if (ids.count (n.id)) allMuted &= n.muted;
            for (auto& n : notes)
                if (ids.count (n.id)) n.muted = ! allMuted;
            return ! ids.empty();
        });
        return true;
    }

    if (key == juce::KeyPress::spaceKey)
    {
        processor.setPreviewPlaying (! processor.isPreviewPlaying());
        return true;
    }

    return false;
}
