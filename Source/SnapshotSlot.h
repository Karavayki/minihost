#pragma once

#include <atomic>
#include <memory>

// Hands immutable copies of some data from the message thread to the audio thread
// without locks, and without the audio thread ever freeing memory.
//
// The message thread publishes a new copy; the audio thread picks up the newest copy
// at the start of a block. Copies it has finished with are deleted by the message
// thread on its next publish() or collect().
template <typename T>
class SnapshotSlot
{
public:
    SnapshotSlot() = default;
    SnapshotSlot (const SnapshotSlot&) = delete;
    SnapshotSlot& operator= (const SnapshotSlot&) = delete;

    ~SnapshotSlot()
    {
        delete current;
        delete pending.load();
        delete retired.load();
    }

    // Message thread
    void publish (std::unique_ptr<T> next)
    {
        collect();
        delete pending.exchange (next.release()); // a copy the audio thread never took
    }

    // Message thread: frees the copy the audio thread has stopped using
    void collect()
    {
        delete retired.exchange (nullptr);
    }

    // Audio thread: the newest copy, or nullptr before anything was published
    const T* acquire()
    {
        // Only swap when the previous copy can be handed back for deletion
        if (pending.load() != nullptr && retired.load() == nullptr)
        {
            if (auto* next = pending.exchange (nullptr))
            {
                retired.store (current);
                current = next;
            }
        }
        return current;
    }

private:
    T* current = nullptr; // audio thread only
    std::atomic<T*> pending { nullptr }, retired { nullptr };
};
