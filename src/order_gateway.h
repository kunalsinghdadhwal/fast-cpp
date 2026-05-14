#pragma once

#include "latency_metrics.h"
#include "logger.h"
#include "risk.h"
#include <cstdint>
#include <string>

enum class OrderLifecycleEvent : uint8_t {
    NewOrder,
    Ack,
    PartialFill,
    Fill,
    Cancel,
    Reject,
    Replace
};

struct GatewayConfig {
    uint64_t exchange_latency_ns = 75000ULL;
    bool verbose = false;
    bool fast_mode = true;
    uint64_t verbose_limit = 64;
};

struct GatewayStats {
    uint64_t new_orders = 0;
    uint64_t acked = 0;
    uint64_t partial_fills = 0;
    uint64_t fills = 0;
    uint64_t cancels = 0;
    uint64_t rejects = 0;
    uint64_t replaces = 0;
    uint64_t total_queue_position = 0;
    uint64_t max_queue_position = 0;
};

class OrderGatewaySimulator {
public:
    explicit OrderGatewaySimulator(GatewayConfig config = {}) : config_(config) {}

    void submitAccepted(const OrderIntent& order) {
        const uint64_t order_id = ++next_order_id_;
        const uint32_t queue_position = queuePosition(order, order_id);
        if (config_.fast_mode && !config_.verbose) {
            submitAcceptedFast(order, queue_position);
            return;
        }

        recordQueuePosition(queue_position);
        emit(OrderLifecycleEvent::NewOrder, order, order_id, queue_position);
        emit(OrderLifecycleEvent::Ack, order, order_id, queue_position);

        if (order.style == OrderStyle::Aggressive || queue_position <= 25) {
            emit(OrderLifecycleEvent::Fill, order, order_id, queue_position);
        } else if (queue_position <= 250) {
            emit(OrderLifecycleEvent::PartialFill, order, order_id, queue_position);
            emit(OrderLifecycleEvent::Replace, order, order_id, queue_position / 2 + 1);
            emit(OrderLifecycleEvent::Fill, order, order_id, queue_position / 2 + 1);
        } else {
            emit(OrderLifecycleEvent::Replace, order, order_id, queue_position - 100);
            emit(OrderLifecycleEvent::Cancel, order, order_id, queue_position - 100);
        }
    }

    void submitRejected(const OrderIntent& order) {
        const uint64_t order_id = ++next_order_id_;
        if (config_.fast_mode && !config_.verbose) {
            submitRejectedFast(order);
            return;
        }

        emit(OrderLifecycleEvent::NewOrder, order, order_id, 0);
        emit(OrderLifecycleEvent::Reject, order, order_id, 0);
    }

    [[nodiscard]] const GatewayStats& stats() const {
        return stats_;
    }

    [[nodiscard]] LatencySummary orderSendLatency() const {
        return order_send_latency_.summary();
    }

    [[nodiscard]] LatencySummary exchangeAckLatency() const {
        return exchange_ack_latency_.summary();
    }

private:
    static uint32_t queuePosition(const OrderIntent& order, uint64_t order_id) {
        uint64_t hash = SymbolKeyHash{}(order.symbol);
        hash ^= static_cast<uint64_t>(order.price) + 0x9e3779b97f4a7c15ULL + (hash << 6) + (hash >> 2);
        hash ^= static_cast<uint64_t>(order.quantity) + order_id;
        const uint32_t base = order.style == OrderStyle::Aggressive ? 1 : 1 + static_cast<uint32_t>(hash % 1000);
        return base;
    }

    void recordQueuePosition(uint32_t queue_position) {
        stats_.total_queue_position += queue_position;
        if (queue_position > stats_.max_queue_position) {
            stats_.max_queue_position = queue_position;
        }
    }

    void observeNewOrderLatency(const OrderIntent& order) {
        if (order.order_send_ts_ns >= order.decision_ts_ns) {
            order_send_latency_.observe(order.order_send_ts_ns - order.decision_ts_ns);
        }
    }

    void submitAcceptedFast(const OrderIntent& order, uint32_t queue_position) {
        ++stats_.new_orders;
        ++stats_.acked;
        observeNewOrderLatency(order);
        exchange_ack_latency_.observe(config_.exchange_latency_ns);
        recordQueuePosition(queue_position);

        if (order.style == OrderStyle::Aggressive || queue_position <= 25) {
            ++stats_.fills;
        } else if (queue_position <= 250) {
            ++stats_.partial_fills;
            ++stats_.replaces;
            ++stats_.fills;
        } else {
            ++stats_.replaces;
            ++stats_.cancels;
        }
    }

    void submitRejectedFast(const OrderIntent& order) {
        ++stats_.new_orders;
        ++stats_.rejects;
        observeNewOrderLatency(order);
    }

    void emit(OrderLifecycleEvent event, const OrderIntent& order, uint64_t order_id, uint32_t queue_position) {
        switch (event) {
            case OrderLifecycleEvent::NewOrder:
                ++stats_.new_orders;
                observeNewOrderLatency(order);
                break;
            case OrderLifecycleEvent::Ack:
                ++stats_.acked;
                exchange_ack_latency_.observe(config_.exchange_latency_ns);
                break;
            case OrderLifecycleEvent::PartialFill:
                ++stats_.partial_fills;
                break;
            case OrderLifecycleEvent::Fill:
                ++stats_.fills;
                break;
            case OrderLifecycleEvent::Cancel:
                ++stats_.cancels;
                break;
            case OrderLifecycleEvent::Reject:
                ++stats_.rejects;
                break;
            case OrderLifecycleEvent::Replace:
                ++stats_.replaces;
                break;
        }

        if (config_.verbose && verbose_count_++ < config_.verbose_limit) {
            Logger::getInstance().log("gateway_event=" + eventName(event) +
                " order_id=" + std::to_string(order_id) +
                " qty=" + std::to_string(order.quantity) +
                " px=" + std::to_string(order.price) +
                " qpos=" + std::to_string(queue_position));
        }
    }

    static std::string eventName(OrderLifecycleEvent event) {
        switch (event) {
            case OrderLifecycleEvent::NewOrder: return "NewOrder";
            case OrderLifecycleEvent::Ack: return "Ack";
            case OrderLifecycleEvent::PartialFill: return "PartialFill";
            case OrderLifecycleEvent::Fill: return "Fill";
            case OrderLifecycleEvent::Cancel: return "Cancel";
            case OrderLifecycleEvent::Reject: return "Reject";
            case OrderLifecycleEvent::Replace: return "Replace";
        }
        return "Unknown";
    }

    GatewayConfig config_;
    GatewayStats stats_{};
    LatencyHistogram order_send_latency_{};
    LatencyHistogram exchange_ack_latency_{};
    uint64_t next_order_id_ = 0;
    uint64_t verbose_count_ = 0;
};
