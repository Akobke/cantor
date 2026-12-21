#include "cantor/LivePitch.h"
#include "YinFrame.h"

#include <algorithm>
#include <cmath>

namespace cantor
{

using namespace detail;

namespace
{
    constexpr size_t reach = 2; // neighbour frames each side for the loudness gate, as offline
}

struct LivePitchTracker::Impl
{
    Impl (double sampleRate, const PitchDetector::Params& p, int hopSamples, int lagFrames, int minRunFrames)
        : params (p), yin (sampleRate, p), hop (hopSamples), lag (lagFrames), minRun (minRunFrames),
          half (yin.frameLength() / 2), frame ((size_t) yin.frameLength())
    {
    }

    PitchDetector::Params params;
    YinFrame yin;
    int hop, lag, minRun, half;
    std::vector<float> frame;

    // Input: samples [bufferStart, bufferStart + buffer.size()).
    std::vector<float> buffer;
    int64_t bufferStart = 0;
    int64_t nextFrame = 0; // next frame to analyse

    // Analysed, waiting for `reach` later frames before their unvoiced cost is known.
    struct Analysed { float rms; std::vector<Candidate> candidates; };
    std::deque<Analysed> waiting; // frames [forwarded, nextFrame)
    int64_t forwarded = 0;        // frames that went through the forward step

    // Clear-voice level so far (the offline analysis uses the whole take).
    std::vector<float> clear;
    double reference = 0.0; // 0 = not enough clear voice yet
    size_t clearAtReference = 0;

    // Forward step: the last steps of the path search; steps.back() is frame forwarded - 1.
    struct Step { std::vector<Candidate> candidates; std::vector<int> from; };
    std::deque<Step> steps;
    std::vector<double> cost, next;
    int64_t decided = 0; // frames whose path state is fixed

    // Decided values not yet final: short voiced runs are dropped and a 3-point median applied
    // before a frame leaves this queue (as the offline clean-up), so final frames never change.
    std::deque<float> queue, queueConfidence;
    float lastRawFinal = 0.0f;

    std::vector<float> decidedOut, decidedConfidence; // values that left the queue

    double unvoicedCost (size_t index)
    {
        float level = waiting[index].rms;
        for (size_t k = index >= reach ? index - reach : 0; k <= index + reach && k < waiting.size(); ++k)
            level = std::min (level, waiting[k].rms);
        if (reference <= 0.0 || params.loudVoicingThreshold <= params.voicingThreshold)
            return params.voicingThreshold;
        return unvoicedCostAt (level, reference, params);
    }

    void updateReference()
    {
        if (clear.size() < minClearFrames || clear.size() < clearAtReference + clearAtReference / 8 + 1)
            return;
        auto copy = clear;
        const auto p90 = copy.begin() + (ptrdiff_t) (copy.size() * 9 / 10);
        std::nth_element (copy.begin(), p90, copy.end());
        reference = std::max (1e-9, (double) *p90);
        clearAtReference = clear.size();
    }

    void analyseAvailable (int64_t pushed)
    {
        const int length = yin.frameLength();
        while (nextFrame * hop - half + length <= pushed)
        {
            const int64_t start = nextFrame * hop - half;
            for (int i = 0; i < length; ++i)
            {
                const int64_t s = start + i;
                frame[(size_t) i] = s >= 0 ? buffer[(size_t) (s - bufferStart)] : 0.0f;
            }
            Analysed a;
            a.rms = yin.analyse (frame.data(), a.candidates);
            if (std::any_of (a.candidates.begin(), a.candidates.end(), [] (const Candidate& c) { return c.aperiodicity < clearAperiodicity; }))
                clear.push_back (a.rms);
            waiting.push_back (std::move (a));
            ++nextFrame;

            // Keep only what the next frame needs.
            const int64_t keepFrom = nextFrame * hop - half;
            if (keepFrom - bufferStart > 1 << 16)
            {
                const auto drop = (size_t) std::min<int64_t> (keepFrom - bufferStart, (int64_t) buffer.size());
                buffer.erase (buffer.begin(), buffer.begin() + (ptrdiff_t) drop);
                bufferStart += (int64_t) drop;
            }

            updateReference();
            while (waiting.size() > reach)
                forwardOne();
        }
    }

    void forwardOne()
    {
        const double unvoiced = unvoicedCost (0);
        Step s;
        s.candidates = std::move (waiting.front().candidates);
        waiting.pop_front();
        const auto& now = s.candidates;
        next.assign (now.size() + 1, 0.0);
        s.from.assign (now.size() + 1, 0);
        for (size_t j = 0; j <= now.size(); ++j)
        {
            const double local = j == 0 ? (now.empty() ? 0.0 : unvoiced) : now[j - 1].cost;
            double best = steps.empty() ? 0.0 : 1e30;
            for (size_t i = 0; i < cost.size(); ++i)
            {
                const double c = cost[i] + transitionCost (steps.back().candidates, i, now, j);
                if (c < best) { best = c; s.from[j] = (int) i; }
            }
            next[j] = best + local;
        }
        // Keep the numbers small over long takes; only differences matter.
        const double low = *std::min_element (next.begin(), next.end());
        for (auto& c : next)
            c -= low;
        cost.swap (next);
        steps.push_back (std::move (s));
        ++forwarded;

        // Frame forwarded - 1 - lag is now decided: follow the best path back to it.
        if ((int64_t) steps.size() > lag)
        {
            int j = (int) (std::min_element (cost.begin(), cost.end()) - cost.begin());
            for (size_t k = steps.size() - 1; k > 0 && k + (size_t) lag >= steps.size(); --k)
                j = steps[k].from[(size_t) j];
            // j is now the state of steps[steps.size() - 1 - lag]
            const auto index = steps.size() - 1 - (size_t) lag;
            const auto* c = j > 0 ? &steps[index].candidates[(size_t) j - 1] : nullptr;
            decide (c ? (float) c->midi : 0.0f, c ? (float) std::clamp (1.0 - c->aperiodicity, 0.0, 1.0) : 0.0f);
            // The decided step's predecessors are no longer needed.
            while (steps.size() > (size_t) lag + 1)
                steps.pop_front();
        }
    }

    /** Best path through the undecided steps (provisional), oldest first. */
    std::vector<float> undecidedPath() const
    {
        std::vector<float> out;
        if (steps.empty())
            return out;
        const size_t first = (int64_t) steps.size() > lag ? steps.size() - (size_t) lag : 0;
        int j = (int) (std::min_element (cost.begin(), cost.end()) - cost.begin());
        out.resize (steps.size() - first);
        for (size_t k = steps.size(); k-- > first;)
        {
            out[k - first] = j > 0 ? (float) steps[k].candidates[(size_t) j - 1].midi : 0.0f;
            j = steps[k].from[(size_t) j];
        }
        return out;
    }

    void decide (float value, float confidence)
    {
        ++decided;
        // A voiced run that ended shorter than minRun is unvoiced (as the offline clean-up).
        if (value <= 0.0f && ! queue.empty() && queue.back() > 0.0f)
        {
            size_t run = 0;
            while (run < queue.size() && queue[queue.size() - 1 - run] > 0.0f)
                ++run;
            const bool startsInQueue = run < queue.size() || lastRawFinal <= 0.0f;
            if ((int) run < minRun && startsInQueue)
                for (size_t k = 0; k < run; ++k)
                    queue[queue.size() - 1 - k] = 0.0f;
        }
        queue.push_back (value);
        queueConfidence.push_back (confidence);
        while ((int) queue.size() > minRun + 1)
            release();
    }

    void release()
    {
        const float raw = queue.front();
        queue.pop_front();
        decidedConfidence.push_back (queueConfidence.front());
        queueConfidence.pop_front();
        float out = raw;
        if (raw > 0.0f && lastRawFinal > 0.0f && ! queue.empty() && queue.front() > 0.0f)
        {
            const float a = lastRawFinal, b = raw, c = queue.front();
            out = std::max (std::min (a, b), std::min (std::max (a, b), c));
        }
        lastRawFinal = raw;
        decidedOut.push_back (out);
    }
};

LivePitchTracker::LivePitchTracker (double sampleRate) : LivePitchTracker (sampleRate, Params {}) {}

LivePitchTracker::LivePitchTracker (double sampleRate, Params p) : params (p), rate (sampleRate)
{
    hop = std::max (1, (int) std::lround (params.detector.hopSeconds * sampleRate));
    reset();
}

LivePitchTracker::~LivePitchTracker() = default;

void LivePitchTracker::reset()
{
    const double hopSeconds = hop / rate;
    impl = std::make_unique<Impl> (rate, params.detector, hop, std::max (1, (int) std::lround (params.lagSeconds / hopSeconds)),
                                   std::max (1, (int) std::lround (params.detector.minVoicedSeconds / params.detector.hopSeconds)));
    pushed = 0;
    finals.clear();
    closed.clear();
    noteOpen = false;
    noteValues.clear();
    noteConfidence.clear();
    unvoicedRun = deviatingRun = 0;
}

void LivePitchTracker::push (const float* samples, int numSamples)
{
    if (numSamples <= 0)
        return;
    impl->buffer.insert (impl->buffer.end(), samples, samples + numSamples);
    pushed += numSamples;
    impl->analyseAvailable (pushed);
    for (size_t i = 0; i < impl->decidedOut.size(); ++i)
    {
        const float v = impl->decidedOut[i];
        finals.push_back (v);
        segment (v, v > 0.0f ? impl->decidedConfidence[i] : 0.0f);
    }
    impl->decidedOut.clear();
    impl->decidedConfidence.clear();
}

std::vector<float> LivePitchTracker::provisionalFrames() const
{
    std::vector<float> out (impl->queue.begin(), impl->queue.end());
    const auto path = impl->undecidedPath();
    out.insert (out.end(), path.begin(), path.end());
    return out;
}

double LivePitchTracker::provisionalLatencySeconds() const
{
    return ((double) reach * hop + impl->half) / rate;
}

double LivePitchTracker::finalLatencySeconds() const
{
    return provisionalLatencySeconds() + ((double) impl->lag + impl->minRun + 1) * hop / rate;
}

bool LivePitchTracker::isClear (const std::vector<float>& values, const std::vector<float>& confidence) const
{
    if (confidence.empty())
        return false;
    auto c = confidence;
    auto v = values;
    const auto p90 = c.begin() + (ptrdiff_t) (c.size() * 9 / 10);
    std::nth_element (c.begin(), p90, c.end());
    const auto mid = v.begin() + (ptrdiff_t) (v.size() / 2);
    std::nth_element (v.begin(), mid, v.end());
    const double need = midiToHz (*mid) < params.lowPitchHz ? params.clearPitchLow : params.clearPitch;
    return *p90 >= need;
}

void LivePitchTracker::segment (float midi, float confidence)
{
    const auto frameIndex = (int64_t) finals.size() - 1;
    const double hopSeconds = hop / rate;
    const int gapFrames = std::max (1, (int) std::lround (params.gapSeconds / hopSeconds));
    const int holdFrames = std::max (1, (int) std::lround (params.splitHoldSeconds / hopSeconds));
    const auto minFrames = (int64_t) std::lround (params.minNoteSeconds / hopSeconds);

    auto median = [] (std::vector<float> v) // by value: nth_element reorders
    {
        const auto mid = v.begin() + (ptrdiff_t) (v.size() / 2);
        std::nth_element (v.begin(), mid, v.end());
        return (double) *mid;
    };
    auto close = [&] (int64_t end, size_t keep)
    {
        // keep: number of values at the back that belong to the next note
        std::vector<float> mine (noteValues.begin(), noteValues.end() - (ptrdiff_t) keep);
        std::vector<float> sure (noteConfidence.begin(), noteConfidence.end() - (ptrdiff_t) keep);
        if (end - open.startFrame >= minFrames && ! mine.empty() && isClear (mine, sure))
        {
            Note n = open;
            n.endFrame = end;
            n.midi = median (mine);
            n.open = false;
            closed.push_back (n);
        }
        noteOpen = false;
    };

    if (midi <= 0.0f)
    {
        if (noteOpen && ++unvoicedRun >= gapFrames)
            close (frameIndex - unvoicedRun + 1, 0);
        deviatingRun = 0;
        return;
    }

    if (! noteOpen)
    {
        noteOpen = true;
        open = {};
        open.startFrame = frameIndex;
        noteValues.clear();
        noteConfidence.clear();
        unvoicedRun = deviatingRun = 0;
    }
    unvoicedRun = 0;
    noteValues.push_back (midi);
    noteConfidence.push_back (confidence);

    // A held move away from the note's pitch so far starts a new note where the move began.
    const size_t settled = noteValues.size() - (size_t) deviatingRun - 1;
    if (settled >= 4)
    {
        const double ref = median (std::vector<float> (noteValues.begin(), noteValues.begin() + (ptrdiff_t) settled));
        // Vibrato is removed first, as offline: the mean over about one cycle (smoothingSeconds).
        const auto span = std::min (noteValues.size(), (size_t) std::max (1, (int) std::lround (params.smoothingSeconds / hopSeconds)));
        double smooth = 0.0;
        for (size_t k = noteValues.size() - span; k < noteValues.size(); ++k)
            smooth += noteValues[k];
        smooth /= (double) span;
        deviatingRun = std::abs (smooth - ref) > params.splitSemitones ? deviatingRun + 1 : 0;
        if (deviatingRun >= holdFrames)
        {
            const auto moved = (size_t) deviatingRun;
            std::vector<float> carried (noteValues.end() - (ptrdiff_t) moved, noteValues.end());
            std::vector<float> carriedConfidence (noteConfidence.end() - (ptrdiff_t) moved, noteConfidence.end());
            close (frameIndex - (int64_t) moved + 1, moved);
            noteOpen = true;
            open = {};
            open.startFrame = frameIndex - (int64_t) moved + 1;
            noteValues = std::move (carried);
            noteConfidence = std::move (carriedConfidence);
            deviatingRun = 0;
        }
    }
}

std::vector<LivePitchTracker::Note> LivePitchTracker::notes() const
{
    auto out = closed;
    // The open note is shown while it is being sung, clear or not yet: it is provisional anyway.
    if (noteOpen && ! noteValues.empty())
    {
        Note n = open;
        n.endFrame = (int64_t) finals.size();
        auto v = noteValues;
        const auto mid = v.begin() + (ptrdiff_t) (v.size() / 2);
        std::nth_element (v.begin(), mid, v.end());
        n.midi = *mid;
        n.open = true;
        out.push_back (n);
    }
    return out;
}

} // namespace cantor
