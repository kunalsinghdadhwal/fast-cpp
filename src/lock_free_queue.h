#pragma once
#include <atomic>
#include <vector>
#include "types.h"
#include "memory_pool.h"
#include <stdexcept>

class LockFreeQueue {
public:
    LockFreeQueue(size_t capacity, MemoryPool& pool)
        : buffer(capacity), pool(pool), capacity(capacity) {
        for (size_t i = 0; i < capacity; ++i) {
            buffer[i] = pool.allocate();
            if (!buffer[i]) throw std::runtime_error("Memory pool exhausted");
        }
    }

    ~LockFreeQueue() {
        for (size_t i = 0; i < capacity; ++i) {
            pool.deallocate(buffer[i]);
        }
    }

    bool push(const MarketData& item) {
        size_t current_tail = tail.value.load(std::memory_order_relaxed);
        size_t next_tail = (current_tail + 1) % capacity;

        if (next_tail == head.value.load(std::memory_order_acquire)) {
            return false;
        }

        *buffer[current_tail] = item;
        tail.value.store(next_tail, std::memory_order_release);
        return true;
    }

    bool pop(MarketData& item) {
        size_t current_head = head.value.load(std::memory_order_relaxed);
        if (current_head == tail.value.load(std::memory_order_acquire)) {
            return false;
        }

        item = *buffer[current_head];
        head.value.store((current_head + 1) % capacity, std::memory_order_release);
        return true;
    }

private:
    struct alignas(64) PaddedIndex {
        std::atomic<size_t> value{0};
    };

    std::vector<MarketData*> buffer;
    MemoryPool& pool;
    PaddedIndex head;
    PaddedIndex tail;
    const size_t capacity;
};
