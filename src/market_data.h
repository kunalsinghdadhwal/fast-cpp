#pragma once

#include "lock_free_queue.h"
#include "memory_pool.h"
#include "types.h"
#include <atomic>
#include <thread>

struct ReplayStats {
    uint64_t parsed = 0;
    uint64_t pushed = 0;
    uint64_t processed = 0;
    uint64_t parse_errors = 0;
    uint64_t sequence_gaps = 0;
    uint64_t duplicates = 0;
    uint64_t out_of_order = 0;
    uint64_t queue_full_retries = 0;
    uint64_t book_updates = 0;
    uint64_t feature_updates = 0;
};

class MarketDataParser {
public:
    explicit MarketDataParser(ReplayConfig config = {});
    ~MarketDataParser();

    void start();
    void stop();
    void wait();
    bool processNext(MarketData& data);
    [[nodiscard]] ReplayStats stats() const;

private:
    void replayData();
    void processData();

    ReplayConfig config_;
    std::atomic<bool> running;
    std::atomic<bool> producerDone;
    MemoryPool pool;
    LockFreeQueue dataQueue;
    std::thread producerThread;
    std::thread consumerThread;

    std::atomic<uint64_t> parsed;
    std::atomic<uint64_t> pushed;
    std::atomic<uint64_t> processed;
    std::atomic<uint64_t> parse_errors;
    std::atomic<uint64_t> sequence_gaps;
    std::atomic<uint64_t> duplicates;
    std::atomic<uint64_t> out_of_order;
    std::atomic<uint64_t> queue_full_retries;
    std::atomic<uint64_t> book_updates;
    std::atomic<uint64_t> feature_updates;
};
