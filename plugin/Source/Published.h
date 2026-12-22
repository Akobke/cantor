#pragma once

#include <algorithm>
#include <atomic>
#include <memory>
#include <vector>

/** Immutable objects handed from one publishing thread to the audio thread without locks or allocation
    on the audio side. The audio thread may keep an object across blocks (to go on playing it, or to fade
    it out while its replacement fades in): it holds each one in a slot, and the publisher only frees
    objects no slot holds. */
template <typename T>
class Published
{
public:
    /** An object moves probe -> current -> outgoing; the publisher scans in this order, so it never
        misses one that is on the move. */
    enum Slot { probe, current, outgoing, numSlots };

    // ---- audio thread --------------------------------------------------------
    /** Holds the latest object (or nullptr) in `slot`; it stays valid until the slot is released or refilled. */
    const T* holdLatest (Slot slot) noexcept
    {
        // Re-check after announcing use, so the publisher never frees an object we are about to read.
        T* p;
        do
        {
            p = latest.load();
            slots[slot].store (p);
        } while (p != latest.load());
        return p;
    }
    /** Moves what `from` holds to the later slot `to`. */
    void move (Slot from, Slot to) noexcept
    {
        slots[to].store (slots[from].load());
        slots[from].store (nullptr);
    }
    void release (Slot slot) noexcept { slots[slot].store (nullptr); }
    void releaseAll() noexcept { for (auto& s : slots) s.store (nullptr); }

    // ---- publishing thread ---------------------------------------------------
    void publish (std::unique_ptr<T> next)
    {
        if (newest != nullptr)
            retired.push_back (std::move (newest));
        newest = std::move (next);
        latest.store (newest.get());
        collect();
    }
    const T* published() const { return newest.get(); }
    /** Frees replaced objects the audio thread has let go of; true when some are still held. */
    bool collect()
    {
        const T* held[numSlots];
        for (int i = 0; i < numSlots; ++i)
            held[i] = slots[i].load();
        retired.erase (std::remove_if (retired.begin(), retired.end(), [&] (const std::unique_ptr<T>& t)
                                       { return std::find (std::begin (held), std::end (held), t.get()) == std::end (held); }), retired.end());
        return ! retired.empty();
    }

private:
    std::atomic<T*> latest { nullptr };
    std::atomic<T*> slots[numSlots] {};
    std::unique_ptr<T> newest;
    std::vector<std::unique_ptr<T>> retired;
};
