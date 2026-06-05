#pragma once

#include "lock_free_queue.h"
#include "latency_metrics.h"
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
    uint64_t strategy_orders = 0;
    uint64_t strategy_accepted = 0;
    uint64_t strategy_rejected = 0;
    uint64_t strategy_pre_risk_skipped = 0;
    uint64_t strategy_pre_risk_resized = 0;
    uint64_t market_making_orders = 0;
    uint64_t momentum_orders = 0;
    uint64_t mean_reversion_orders = 0;
    uint64_t imbalance_orders = 0;
    uint64_t stale_rejects = 0;
    uint64_t position_rejects = 0;
    int64_t net_position = 0;
    uint64_t gateway_new_orders = 0;
    uint64_t gateway_acks = 0;
    uint64_t gateway_partial_fills = 0;
    uint64_t gateway_fills = 0;
    uint64_t gateway_cancels = 0;
    uint64_t gateway_rejects = 0;
    uint64_t gateway_replaces = 0;
    uint64_t gateway_max_queue_position = 0;
    LatencySummary feed_latency;
    LatencySummary queue_latency;
    LatencySummary strategy_decision_latency;
    LatencySummary strategy_pipeline_latency;
    LatencySummary order_send_latency;
    LatencySummary exchange_ack_latency;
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
    std::atomic<uint64_t> strategy_orders;
    std::atomic<uint64_t> strategy_accepted;
    std::atomic<uint64_t> strategy_rejected;
    std::atomic<uint64_t> strategy_pre_risk_skipped;
    std::atomic<uint64_t> strategy_pre_risk_resized;
    std::atomic<uint64_t> market_making_orders;
    std::atomic<uint64_t> momentum_orders;
    std::atomic<uint64_t> mean_reversion_orders;
    std::atomic<uint64_t> imbalance_orders;
    std::atomic<uint64_t> stale_rejects;
    std::atomic<uint64_t> position_rejects;
    std::atomic<int64_t> net_position;
    std::atomic<uint64_t> gateway_new_orders;
    std::atomic<uint64_t> gateway_acks;
    std::atomic<uint64_t> gateway_partial_fills;
    std::atomic<uint64_t> gateway_fills;
    std::atomic<uint64_t> gateway_cancels;
    std::atomic<uint64_t> gateway_rejects;
    std::atomic<uint64_t> gateway_replaces;
    std::atomic<uint64_t> gateway_max_queue_position;
    LatencySummary feed_latency_summary;
    LatencySummary queue_latency_summary;
    LatencySummary strategy_decision_latency_summary;
    LatencySummary strategy_pipeline_latency_summary;
    LatencySummary order_send_latency_summary;
    LatencySummary exchange_ack_latency_summary;
};
