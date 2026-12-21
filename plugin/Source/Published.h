#pragma once

#include <algorithm>
#include <atomic>
#include <memory>
#include <vector>

/** One immutable object handed from the message thread to the audio thread without locks or
    allocation on the audio side (same scheme as TakeEngine's rendered take). */
template <typename T>
class Published
{
public:
    /** Audio thread: the latest object (or nullptr); valid until release(). */
    const T* acquire() noexcept
    {
        T* p;
        do
        {
            p = latest.load();
            inUse.store (p);
        } while (p != latest.load());
        return p;
    }
    void release() noexcept { inUse.store (nullptr); }

    /** Message thread. */
    void publish (std::unique_ptr<T> next)
    {
        if (current != nullptr)
            retired.push_back (std::move (current));
        current = std::move (next);
        latest.store (current.get());
        const auto used = inUse.load();
        retired.erase (std::remove_if (retired.begin(), retired.end(), [used] (const std::unique_ptr<T>& t) { return t.get() != used; }), retired.end());
    }

private:
    std::atomic<T*> latest { nullptr }, inUse { nullptr };
    std::unique_ptr<T> current;
    std::vector<std::unique_ptr<T>> retired;
};
