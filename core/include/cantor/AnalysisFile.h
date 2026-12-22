#pragma once

#include "cantor/Resynth.h"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace cantor
{

/** What an analysis was made from; a saved one is only used for audio that matches. */
struct AnalysisKey
{
    double sampleRate = 0.0;
    int64_t numSamples = 0;
    SoundSource source = SoundSource::voice;
};

/** An analysis as bytes, bit-exact: a project keeps the sound it was saved with even when a later
    version detects pitch differently. */
std::vector<uint8_t> saveAnalysis (const Analysis& analysis, const AnalysisKey& key);

/** A short name for saved bytes: the same analysis always has the same one. */
std::string analysisId (const std::vector<uint8_t>& bytes);

/** Empty when the data is damaged, from another format version, or made from other audio. */
std::optional<Analysis> loadAnalysis (const void* data, size_t size, const AnalysisKey& key);

} // namespace cantor
