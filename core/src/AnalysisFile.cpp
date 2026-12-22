#include "cantor/AnalysisFile.h"

#include <cstdio>
#include <cstring>

namespace cantor
{

namespace
{
    constexpr uint32_t magic = 0x414e4143; // "CANA"
    constexpr uint32_t formatVersion = 1;

    // Every supported platform is little-endian, so values are stored as they are in memory.
    struct Writer
    {
        std::vector<uint8_t> bytes;
        template <typename T> void put (T v)
        {
            const auto at = bytes.size();
            bytes.resize (at + sizeof v);
            std::memcpy (bytes.data() + at, &v, sizeof v);
        }
    };

    struct Reader
    {
        const uint8_t* data;
        size_t size, at = 0;
        bool ok = true;
        template <typename T> T get()
        {
            T v {};
            if (size - at < sizeof v) { ok = false; at = size; return v; }
            std::memcpy (&v, data + at, sizeof v);
            at += sizeof v;
            return v;
        }
        /** A count of items of `itemBytes`; damaged counts never make a huge allocation. */
        size_t count (size_t itemBytes)
        {
            const auto n = get<uint64_t>();
            if (n > (size - at) / itemBytes) { ok = false; return 0; }
            return (size_t) n;
        }
    };

    uint64_t hash (const void* data, size_t size, uint64_t h = 1469598103934665603ull)
    {
        const auto* p = (const uint8_t*) data;
        for (; size >= 8; p += 8, size -= 8)
        {
            uint64_t v;
            std::memcpy (&v, p, 8);
            h = (h ^ v) * 1099511628211ull;
            h ^= h >> 32;
        }
        for (; size > 0; ++p, --size)
            h = (h ^ *p) * 1099511628211ull;
        return h;
    }
}

std::string analysisId (const std::vector<uint8_t>& bytes)
{
    char text[17];
    std::snprintf (text, sizeof text, "%016llx", (unsigned long long) hash (bytes.data(), bytes.size()));
    return text;
}

std::vector<uint8_t> saveAnalysis (const Analysis& a, const AnalysisKey& key)
{
    Writer w;
    w.put (magic);
    w.put (formatVersion);
    w.put (key.sampleRate);
    w.put (key.numSamples);
    w.put ((int32_t) key.source);
    w.put (a.track.sampleRate);
    w.put ((int32_t) a.track.hop);
    w.put ((uint64_t) a.track.frames.size());
    for (const auto& f : a.track.frames) { w.put (f.f0); w.put (f.confidence); w.put (f.rms); }
    w.put ((uint64_t) a.marks.positions.size());
    for (const double m : a.marks.positions) w.put (m);
    w.put ((uint64_t) a.notes.size());
    for (const auto& n : a.notes) { w.put (n.id); w.put (n.start); w.put (n.end); w.put (n.originalPitch); }
    w.put (hash (w.bytes.data(), w.bytes.size()));
    return std::move (w.bytes);
}

std::optional<Analysis> loadAnalysis (const void* data, size_t size, const AnalysisKey& key)
{
    if (data == nullptr || size < 16)
        return std::nullopt;
    uint64_t check;
    std::memcpy (&check, (const uint8_t*) data + size - 8, 8);
    if (check != hash (data, size - 8))
        return std::nullopt;

    Reader r { (const uint8_t*) data, size - 8 };
    if (r.get<uint32_t>() != magic || r.get<uint32_t>() != formatVersion)
        return std::nullopt;
    const auto sampleRate = r.get<double>();
    const auto numSamples = r.get<int64_t>();
    const auto source = r.get<int32_t>();
    if (std::abs (sampleRate - key.sampleRate) > 1e-9 || numSamples != key.numSamples || source != (int32_t) key.source)
        return std::nullopt;

    Analysis a;
    a.track.sampleRate = r.get<double>();
    a.track.hop = r.get<int32_t>();
    a.track.frames.resize (r.count (16));
    for (auto& f : a.track.frames) { f.f0 = r.get<double>(); f.confidence = r.get<float>(); f.rms = r.get<float>(); }
    a.marks.positions.resize (r.count (8));
    for (auto& m : a.marks.positions) m = r.get<double>();
    a.notes.resize (r.count (28));
    for (auto& n : a.notes) { n.id = r.get<uint32_t>(); n.start = r.get<int64_t>(); n.end = r.get<int64_t>(); n.originalPitch = r.get<double>(); }
    if (! r.ok || a.track.hop < 1)
        return std::nullopt;
    return a;
}

} // namespace cantor
