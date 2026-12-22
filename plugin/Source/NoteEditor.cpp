#include "NoteEditor.h"
#include "Theme.h"

namespace
{
    namespace Palette
    {
        const juce::Colour background { 0xff11131e }, blackKeyRow { 0xff11131e }, whiteKeyRow { 0xff171a28 }, gridLine { 0xff2b3046 };
        const juce::Colour noteEdge { 0xffa24a9c }, noteMiddle { 0xffd9688f }, noteCore { 0xffffb28c }, noteGlow { 0xffd45ab0 };
        const juce::Colour selectedEdge { 0xffc76cc4 }, selectedMiddle { 0xfff08fb0 }, noteMuted { 0xff666b82 };
        const juce::Colour originalCurve { 0x50ffffff }, editedCurve { 0xfff6f2fb }, playhead { 0xffffffff }, live { 0xff6fbdea };
        const juce::Colour outOfScale { 0xff0c0d15 }, keyInScale { 0xff6fbdea };
        const juce::Colour whiteKey { 0xffc3c7dc }, blackKey { 0xff3a3f58 }, text { 0xffb4b9cd };
    }

    constexpr float dragThresholdPx = 3.0f;
    constexpr float edgeGrabPx = 4.0f;          // this close to a note's start or end: stretch
    constexpr double minNoteSeconds = 0.02;     // shortest a note can be stretched or squeezed to
    constexpr double minPxPerSecond = 0.5, maxPxPerSecond = 2000.0;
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
    setOpaque (true);
    refresh();
}

double NoteEditor::sampleToSeconds (int64_t s) const
{
    return shownTake != nullptr ? (double) s / shownTake->sampleRate : 0.0;
}

void NoteEditor::refresh()
{
    const auto* take = processor.getTake();
    if (take != shownTake.get())
    {
        shownTake = take != nullptr ? take->shared_from_this() : nullptr;
        levels.clear();
        if (take != nullptr)
        {
            const auto& frames = take->analysis.track.frames;
            std::vector<float> voiced;
            for (const auto& f : frames)
                if (f.f0 > 0.0) voiced.push_back (f.rms);
            float loud = 1.0f;
            if (! voiced.empty())
            {
                const auto high = voiced.begin() + (ptrdiff_t) (voiced.size() * 9 / 10);
                std::nth_element (voiced.begin(), high, voiced.end());
                loud = std::max (1e-6f, *high);
            }
            levels.resize (frames.size());
            for (size_t i = 0; i < frames.size(); ++i)
            {
                constexpr size_t reach = 5; // +-25 ms: the outline follows words, not single periods
                float sum = 0.0f, weights = 0.0f;
                for (size_t k = i > reach ? i - reach : 0; k <= i + reach && k < frames.size(); ++k)
                {
                    const float w = (float) (reach + 1 - (k > i ? k - i : i - k));
                    sum += w * frames[k].rms;
                    weights += w;
                }
                levels[i] = std::min (1.0f, sum / weights / loud);
            }
        }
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
    if (processor.isCapturing())
    {
        const bool starting = ! liveShown;
        if (starting)
        {
            liveShown = liveCentrePending = true;
            const auto* before = processor.getTake();
            takeBeforeLive = before != nullptr ? before->shared_from_this() : nullptr;
            savedViewStart = viewStart;
            viewStart = 0.0;
            live = {};
        }
        liveEndedAt = 0.0;
        if (processor.updateLiveCapture (live) || starting)
        {
            followLive();
            repaint();
        }
        return;
    }
    if (liveShown)
    {
        // Stopped: keep the live view until the analysed recording replaces it (refresh() then fits
        // the view to it). If nothing arrives (nothing recorded, or replaced), go back after a while.
        const auto nowMs = juce::Time::getMillisecondCounterHiRes();
        if (liveEndedAt == 0.0)
        {
            liveEndedAt = nowMs;
            repaint();
        }
        const bool arrived = processor.getTake() != takeBeforeLive.get();
        if (arrived || (! processor.isEngineBusy() && nowMs - liveEndedAt > 1500.0) || nowMs - liveEndedAt > 60000.0)
        {
            liveShown = false;
            if (! arrived)
                viewStart = savedViewStart;
            takeBeforeLive = nullptr;
            repaint();
        }
    }

    if (processor.getTake() != shownTake.get())
        refresh(); // before drawing the new notes over the old take

    const auto position = processor.getPlayheadPosition();
    if (position == shownPlayhead)
        return;
    repaintPlayheadStrip(); // where it was,
    shownPlayhead = position;
    repaintPlayheadStrip(); // and where it is now: not the whole view
}

float NoteEditor::playheadX() const
{
    return shownTake != nullptr ? timeToX (sampleToSeconds (shownPlayhead - shownTake->timelineStart)) : -1.0f;
}

void NoteEditor::repaintPlayheadStrip()
{
    if (const float x = playheadX(); x > keyboardWidth - 9.0f && x < (float) getWidth() + 9.0f)
        repaint ((int) x - 8, 0, 17, getHeight()); // the line and its handle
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

void NoteEditor::setWaveformShown (bool shown)
{
    waveformShown = shown;
    repaint();
}

void NoteEditor::zoomTime (double factor)
{
    const float middle = (keyboardWidth + (float) getWidth()) / 2.0f;
    const double time = xToTime (middle);
    pxPerSecond = juce::jlimit (minPxPerSecond, maxPxPerSecond, pxPerSecond * factor);
    viewStart = std::max (-1.0, time - (middle - keyboardWidth) / pxPerSecond);
    repaint();
}

void NoteEditor::zoomToFit()
{
    if (shownTake == nullptr)
        return;
    const double seconds = std::max (0.1, sampleToSeconds ((int64_t) shownTake->audio.size()));
    pxPerSecond = juce::jlimit (minPxPerSecond, maxPxPerSecond, ((double) getWidth() - keyboardWidth) / (seconds * 1.04));
    viewStart = -0.02 * seconds;
    double low = 1e9, high = -1e9;
    for (const auto& n : processor.getNotes())
    {
        low = std::min (low, n.pitch());
        high = std::max (high, n.pitch());
    }
    if (high >= low)
    {
        const double rows = std::max (18.0, high - low + 6.0), height = std::max (1.0, (double) getHeight() - rulerHeight);
        pxPerSemitone = juce::jlimit (minPxPerSemitone, 28.0, height / rows);
        viewTop = (low + high) / 2.0 + height / pxPerSemitone / 2.0;
    }
    repaint();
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
    const float h = std::min ((float) pxPerSemitone * 1.5f, 30.0f);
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

void NoteEditor::followLive()
{
    // Keep the newest pitch in view: scroll in time, and centre the pitch when it leaves the keyboard.
    const double now = (double) live.samples / live.sampleRate;
    const double visible = ((double) getWidth() - keyboardWidth) / pxPerSecond;
    if (now > viewStart + visible * 0.85)
        viewStart = now - visible * 0.6;
    if (now < viewStart)
        viewStart = std::max (0.0, now - visible * 0.6);

    float latest = 0.0f;
    for (auto it = live.provisionalFrames.rbegin(); it != live.provisionalFrames.rend() && latest <= 0.0f; ++it)
        latest = *it;
    for (size_t k = 0; k < std::min<size_t> (400, live.finalFrames.size()) && latest <= 0.0f; ++k)
        latest = live.finalFrames[live.finalFrames.size() - 1 - k];
    const double rows = ((double) getHeight() - rulerHeight) / pxPerSemitone;
    if (latest > 0.0f && (liveCentrePending || latest > viewTop - 1.0 || latest < viewTop - rows + 1.0))
    {
        viewTop = std::round (latest + rows / 2.0);
        liveCentrePending = false;
    }
}

juce::String NoteEditor::liveReadout() const
{
    if (! liveShown)
        return {};
    const float now = ! live.provisionalFrames.empty() ? live.provisionalFrames.back() : (! live.finalFrames.empty() ? live.finalFrames.back() : 0.0f);
    if (now <= 0.0f)
        return {};
    const int key = (int) std::lround (now);
    const int cents = (int) std::lround ((now - key) * 100.0);
    return juce::MidiMessage::getMidiNoteName (key, true, true, 4) + (cents >= 0 ? " +" : " ") + juce::String (cents) + " ct";
}

void NoteEditor::paintLive (juce::Graphics& g)
{
    g.saveState();
    g.reduceClipRegion (getLocalBounds().withTrimmedLeft ((int) keyboardWidth).withTrimmedTop ((int) rulerHeight));
    const double hopSeconds = live.hop / live.sampleRate;

    // Provisional notes: outlines only (the analysis replaces them when recording stops).
    for (const auto& n : live.notes)
    {
        const float x0 = timeToX ((double) n.startFrame * hopSeconds), x1 = timeToX ((double) n.endFrame * hopSeconds);
        if (x1 < keyboardWidth || x0 > (float) getWidth())
            continue;
        const juce::Rectangle<float> r (x0, midiToY (n.midi + 0.5), std::max (2.0f, x1 - x0), (float) pxPerSemitone);
        g.setColour (Palette::noteMiddle.withAlpha (n.open ? 1.0f : 0.8f));
        g.drawRoundedRectangle (r, 3.0f, n.open ? 2.0f : 1.2f);
    }

    // Pitch: final frames solid, the provisional tail lighter (it may still change).
    // Only the visible frames are touched, so painting does not slow down as the recording grows.
    const size_t total = std::min (live.finalFrames.size() + live.provisionalFrames.size(),
                                   (size_t) std::max (0.0, xToTime ((float) getWidth()) / hopSeconds + 2.0));
    const auto first = std::min (total, (size_t) std::max (0.0, xToTime (keyboardWidth) / hopSeconds - 1.0));
    // Final pitch outside every live note is faint: the analysis drops unclear sounds (breath, noisy
    // speech), so only the pitch inside notes is what the take will have. The open note and anything
    // after the last note are still being decided and drawn as provisional.
    const size_t base = first > 0 ? first - 1 : 0; // inNote[k] is frame base + k
    std::vector<uint8_t> inNote (std::min (live.finalFrames.size(), total) - std::min (base, std::min (live.finalFrames.size(), total)), 0);
    int64_t decidedUntil = 0;
    for (const auto& n : live.notes)
    {
        for (auto f = std::max<int64_t> ((int64_t) base, n.startFrame); f < n.endFrame && f < (int64_t) (base + inNote.size()); ++f)
            inNote[(size_t) f - base] = 1;
        if (! n.open)
            decidedUntil = std::max (decidedUntil, n.endFrame);
    }
    enum Style { clear, unclear, provisional };
    auto midiAt = [&] (size_t i) { return i < live.finalFrames.size() ? live.finalFrames[i] : live.provisionalFrames[i - live.finalFrames.size()]; };
    auto styleOf = [&] (size_t i)
    {
        const bool in = i >= base && i - base < inNote.size() && inNote[i - base];
        if (i >= live.finalFrames.size() || (! in && (int64_t) i >= decidedUntil))
            return provisional;
        return in ? clear : unclear;
    };
    for (const Style style : { unclear, clear, provisional })
    {
        // Each segment (i - 1 -> i) takes the style of frame i, so the line is continuous.
        juce::Path path;
        bool drawing = false;
        for (size_t i = std::max<size_t> (first, 1); i < total; ++i)
        {
            const float a = midiAt (i - 1), b = midiAt (i);
            if (a <= 0.0f || b <= 0.0f || styleOf (i) != style) { drawing = false; continue; }
            if (! drawing)
                path.startNewSubPath (timeToX ((double) (i - 1) * hopSeconds), midiToY (a));
            path.lineTo (timeToX ((double) i * hopSeconds), midiToY (b));
            drawing = true;
        }
        g.setColour (style == clear ? Palette::live : style == unclear ? Palette::originalCurve.withAlpha (0.25f) : Palette::live.withAlpha (0.55f));
        g.strokePath (path, juce::PathStrokeType (style == clear ? 1.8f : 1.2f));
    }

    const float nowX = timeToX ((double) live.samples / live.sampleRate);
    g.setColour (Palette::playhead);
    g.drawVerticalLine ((int) nowX, rulerHeight, (float) getHeight());
    g.restoreState();

    g.setColour (Palette::text);
    g.setFont (Theme::font (14.0f));
    g.drawText (liveEndedAt > 0.0 ? "Analysing the recording..." : "Recording: live pitch (notes are provisional until you stop)", (int) keyboardWidth + 8, (int) rulerHeight + 6, 420, 18, juce::Justification::left);
    if (const auto readout = liveReadout(); readout.isNotEmpty())
    {
        g.setFont (Theme::font (28.0f, true));
        g.setColour (Palette::live);
        g.drawText (readout, getWidth() - 200, (int) rulerHeight + 6, 190, 34, juce::Justification::right);
    }
}

void NoteEditor::paint (juce::Graphics& g)
{
    g.fillAll (Palette::background);
    paintGrid (g);
    paintTimeLines (g);

    if (liveShown)
    {
        paintLive (g);
    }
    else if (shownTake != nullptr)
    {
        g.saveState();
        g.reduceClipRegion (getLocalBounds().withTrimmedLeft ((int) keyboardWidth).withTrimmedTop ((int) rulerHeight));
        paintNotes (g);
        paintCurves (g);

        g.restoreState();
    }
    else
    {
        g.setColour (Palette::text);
        g.setFont (Theme::font (16.0f));
        g.drawFittedText ("Arm Transfer and play your vocal in the host,\nor drop / load an audio file.",
                          getLocalBounds().withTrimmedLeft ((int) keyboardWidth), juce::Justification::centred, 2);
    }

    paintRulerAndKeyboard (g);
    paintTimeLabels (g);

    if (! liveShown && shownTake != nullptr)
        if (const float x = playheadX(); x >= keyboardWidth - 1.0f)
        {
            juce::Path handle;
            handle.addTriangle (x - 6.0f, rulerHeight - 11.0f, x + 6.0f, rulerHeight - 11.0f, x, rulerHeight - 2.0f);
            g.setColour (Palette::playhead);
            g.fillPath (handle);
            g.fillRect (x - 0.75f, rulerHeight - 3.0f, 1.5f, (float) getHeight() - rulerHeight + 3.0f);
        }
}

void NoteEditor::paintGrid (juce::Graphics& g)
{
    const auto scale = processor.getScale();
    const bool showScale = scale.type != cantor::Scale::Type::chromatic;
    const int lowest = (int) std::floor (viewTop - ((double) getHeight() - rulerHeight) / pxPerSemitone) - 1;
    for (int m = (int) std::ceil (viewTop); m >= lowest; --m)
    {
        const float y = midiToY (m + 0.5);
        g.setColour (showScale ? (scale.contains (m) ? Palette::whiteKeyRow : Palette::outOfScale)
                               : (isBlackKey (m) ? Palette::blackKeyRow : Palette::whiteKeyRow));
        g.fillRect (keyboardWidth, y, (float) getWidth() - keyboardWidth, (float) pxPerSemitone);
        if (! isBlackKey (m) && ! isBlackKey (m - 1)) // E-F and B-C: two light rows meet
        {
            g.setColour (Palette::background);
            g.fillRect (keyboardWidth, y + (float) pxPerSemitone - 0.5f, (float) getWidth() - keyboardWidth, 1.0f);
        }
    }
}

void NoteEditor::paintCurves (juce::Graphics& g)
{
    const auto& track = shownTake->analysis.track;
    // Only what is being redrawn (a thin strip while the playhead moves).
    const auto clip = g.getClipBounds().toFloat().expanded (3.0f, 0.0f);
    const double t0 = xToTime (std::max (keyboardWidth, clip.getX())), t1 = xToTime (std::min ((float) getWidth(), clip.getRight()));
    // Frames are in source time; the view shows output time.
    const double s0 = timeMap.sourceAt (t0 * track.sampleRate), s1 = timeMap.sourceAt (t1 * track.sampleRate);
    // Zoomed out, many frames share a pixel: draw every n-th, counted from the start of the take so that a strip
    // picks the same ones as the whole view.
    const double pxPerFrame = pxPerSecond * track.hop / track.sampleRate;
    const auto stride = (size_t) std::max (1.0, std::floor (0.8 / pxPerFrame));
    auto first = (size_t) std::max (0.0, s0 / track.hop - 1.0 - (double) stride);
    first -= first % stride;
    const auto last = std::min (track.frames.size(), (size_t) std::max (0.0, s1 / track.hop + 2.0 + (double) stride));

    for (const bool edited : { false, true })
    {
        juce::Path path;
        bool drawing = false;
        for (size_t i = first; i < last; i += stride)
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

float NoteEditor::loudness (double outputSample) const
{
    const auto& track = shownTake->analysis.track;
    const double frame = timeMap.sourceAt (outputSample) / track.hop;
    if (levels.empty() || frame < 0.0)
        return 0.0f;
    const auto i = std::min ((size_t) frame, levels.size() - 1), j = std::min (i + 1, levels.size() - 1);
    const auto f = (float) (frame - std::floor (frame));
    return levels[i] * (1.0f - f) + levels[j] * f;
}

juce::Path NoteEditor::noteShape (juce::Rectangle<float> r, float from, float to) const
{
    juce::Path shape;
    const float corner = std::min ({ 7.0f, r.getWidth() / 2.0f, r.getHeight() / 2.0f });
    if (! waveformShown || r.getWidth() < 6.0f)
    {
        shape.addRoundedRectangle (r.reduced (0.0f, r.getHeight() * 0.08f), corner);
        return shape;
    }
    // Upper edge from left to right, then the lower edge back.
    std::vector<juce::Point<float>> edge;
    // Points sit on a grid fixed to the note, so a strip of it is drawn exactly like the whole.
    constexpr float spacing = 2.0f;
    from = r.getX() + spacing * std::floor (std::max (0.0f, from - r.getX()) / spacing);
    to = to >= r.getRight() ? r.getRight() : r.getX() + spacing * std::ceil (std::max (0.0f, to - r.getX()) / spacing);
    to = std::min (to, r.getRight());
    const float full = r.getHeight() / 2.0f;
    for (int k = 0;; ++k)
    {
        const float x = std::min (from + spacing * (float) k, to);
        float half = full * (0.42f + 0.58f * std::sqrt (loudness (xToTime (x) * shownTake->sampleRate)));
        // Rounded ends.
        if (const float d = std::min (x - r.getX(), r.getRight() - x); d < corner)
            half -= corner - std::sqrt (std::max (0.0f, corner * corner - (corner - d) * (corner - d)));
        edge.push_back ({ x, std::max (0.0f, half) });
        if (x >= to) break;
    }
    const float middle = r.getCentreY();
    shape.startNewSubPath (edge.front().x, middle - edge.front().y);
    for (const auto& e : edge) shape.lineTo (e.x, middle - e.y);
    for (auto e = edge.rbegin(); e != edge.rend(); ++e) shape.lineTo (e->x, middle + e->y);
    shape.closeSubPath();
    return shape;
}

void NoteEditor::paintNotes (juce::Graphics& g)
{
    constexpr float glow = 7.0f;
    const auto clip = g.getClipBounds().toFloat().expanded (glow + 12.0f, 0.0f);
    for (const auto& n : processor.getNotes())
    {
        const auto r = noteBounds (n);
        if (r.getRight() < keyboardWidth || r.getX() > (float) getWidth() || ! g.clipRegionIntersects (r.expanded (glow + 2.0f).getSmallestIntegerContainer()))
            continue;
        const auto shape = noteShape (r, clip.getX(), clip.getRight());
        const bool selected = selection.count (n.id) > 0;
        const float x = std::max (r.getX(), clip.getX()), right = std::min (r.getRight(), clip.getRight()), y = r.getCentreY();
        if (n.muted)
        {
            g.setColour (Palette::noteMuted.withAlpha (0.16f));
            g.fillPath (shape);
            g.setColour (Palette::noteMuted);
            g.strokePath (shape, juce::PathStrokeType (1.0f));
        }
        else
        {
            // Rounded boxes rather than strokes of the outline: hundreds of notes may be on screen. Fewer for
            // tiny ones, where the difference does not show.
            const float half = r.getHeight() / 2.0f * (waveformShown ? 0.85f : 0.84f);
            const auto box = r.withHeight (2.0f * half).withCentre (r.getCentre());
            const bool tiny = r.getWidth() < 10.0f;
            for (const float w : { glow, 5.5f, 4.0f, 2.5f, 1.2f })
            {
                if (tiny && (w > 6.0f || w < 2.0f)) continue;
                g.setColour (Palette::noteGlow.withAlpha (selected ? 0.085f : 0.05f));
                g.fillRoundedRectangle (box.expanded (w), 6.0f + w);
            }
            juce::ColourGradient body (selected ? Palette::selectedEdge : Palette::noteEdge, 0.0f, r.getY(),
                                       selected ? Palette::selectedEdge : Palette::noteEdge, 0.0f, r.getBottom(), false);
            body.addColour (0.5, selected ? Palette::selectedMiddle : Palette::noteMiddle);
            g.setGradientFill (body);
            g.fillPath (shape);

            // The bright line through the middle, fading out above and below.
            // Kept inside the thinnest outline and off the rounded ends, so it needs no clipping.
            const float reach = r.getHeight() * 0.2f, inset = std::min (3.0f, r.getWidth() / 4.0f);
            const float coreX = std::max (x, r.getX() + inset), coreRight = std::min (right, r.getRight() - inset);
            juce::ColourGradient core (Palette::noteCore.withAlpha (0.0f), 0.0f, y - reach, Palette::noteCore.withAlpha (0.0f), 0.0f, y + reach, false);
            core.addColour (0.5, Palette::noteCore.withAlpha (0.85f));
            g.setGradientFill (core);
            g.fillRect (coreX, y - reach, std::max (0.0f, coreRight - coreX), 2.0f * reach);
            g.setColour (Palette::noteCore.brighter (0.3f));
            g.fillRect (coreX, y - 0.6f, std::max (0.0f, coreRight - coreX), 1.2f);
        }
        if (selected)
        {
            g.setColour (juce::Colours::white.withAlpha (0.9f));
            g.strokePath (shape, juce::PathStrokeType (1.4f));
        }
    }
}

void NoteEditor::paintRulerAndKeyboard (juce::Graphics& g)
{
    g.setColour (Palette::background);
    g.fillRect (0.0f, 0.0f, (float) getWidth(), rulerHeight);
    g.fillRect (0.0f, rulerHeight, keyboardWidth, (float) getHeight() - rulerHeight);

    const auto scale = processor.getScale();
    const bool showScale = scale.type != cantor::Scale::Type::chromatic;

    // Keyboard, marking the scale's keys, with a label at each C.
    g.saveState();
    g.reduceClipRegion (0, (int) rulerHeight, (int) keyboardWidth, getHeight() - (int) rulerHeight);
    g.setFont (Theme::font (13.5f));
    constexpr float stripWidth = keyboardWidth - keyStripX - 4.0f;
    const float row = (float) pxPerSemitone;
    const int lowest = (int) std::floor (viewTop - ((double) getHeight() - rulerHeight) / pxPerSemitone) - 1;
    g.setColour (Palette::blackKey);
    g.fillRect (keyStripX, rulerHeight, stripWidth, (float) getHeight() - rulerHeight);
    for (int m = (int) std::ceil (viewTop); m >= lowest; --m)
    {
        const float y = midiToY (m + 0.5);
        if (! isBlackKey (m))
        {
            g.setColour (Palette::whiteKey);
            g.fillRect (keyStripX, y + 0.6f, stripWidth, row - 1.2f);
        }
        if (showScale && scale.contains (m))
        {
            g.setColour (Palette::keyInScale);
            g.fillRect (keyStripX + stripWidth - 5.0f, y + 0.6f, 5.0f, row - 1.2f);
        }
        if (m % 12 == 0)
        {
            g.setColour (Palette::text);
            g.drawText ("C" + juce::String (m / 12 - 1), juce::Rectangle<float> (0.0f, y + row / 2.0f - 10.0f, keyStripX - 8.0f, 20.0f), juce::Justification::centredRight);
        }
    }
    g.restoreState();
}

/** Seconds between time lines: at least ~90 px. */
double NoteEditor::timeStep() const
{
    double step = 600.0;
    for (double s : { 300.0, 120.0, 60.0, 30.0, 10.0, 5.0, 2.0, 1.0, 0.5, 0.25, 0.1, 0.05, 0.01 })
        if (s * pxPerSecond >= 90.0)
            step = s;
    return step;
}

/** Lines through the view at round times, labelled at the top. Drawn under the notes. */
void NoteEditor::paintTimeLines (juce::Graphics& g)
{
    const double step = timeStep();
    for (auto i = (int64_t) std::max (0.0, std::ceil (viewStart / step)); timeToX ((double) i * step) < (float) getWidth(); ++i)
    {
        const double t = (double) i * step;
        const float x = timeToX (t);
        if (x < keyboardWidth)
            continue;
        g.setColour (Palette::gridLine);
        g.fillRect (std::floor (x), rulerHeight - 14.0f, 1.0f, (float) getHeight() - rulerHeight + 14.0f);
    }
}

void NoteEditor::paintTimeLabels (juce::Graphics& g)
{
    const double step = timeStep();
    g.setFont (Theme::font (13.0f));
    for (auto i = (int64_t) std::max (0.0, std::ceil (viewStart / step)); timeToX ((double) i * step) < (float) getWidth(); ++i)
    {
        const double t = (double) i * step;
        const float x = timeToX (t);
        if (x < keyboardWidth)
            continue;
        const auto hundredths = (int64_t) std::llround (t * 100.0);
        auto label = juce::String (hundredths / 6000) + ":" + juce::String (hundredths / 100 % 60).paddedLeft ('0', 2);
        if (step < 1.0)
            label << "." << juce::String (hundredths % 100).paddedLeft ('0', 2);
        g.setColour (Palette::gridLine);
        g.fillRect (std::floor (x), rulerHeight - 14.0f, 1.0f, 14.0f);
        g.setColour (Palette::text);
        g.drawText (label, juce::Rectangle<float> (x + 5.0f, 6.0f, 70.0f, 22.0f), juce::Justification::centredLeft);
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
    if (liveShown)
        return; // nothing to edit until the recording is analysed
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
        updatePlayhead();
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
    if (liveShown)
        return;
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
    if (liveShown)
        return;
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
    if (liveShown)
        return false;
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
