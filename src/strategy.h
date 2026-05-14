#pragma once

#include "feature_engine.h"
#include "order_gateway.h"
#include "order_book.h"
#include "risk.h"
#include "types.h"
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>

struct StrategyConfig {
    bool latency_aware_backtest = true;
    int32_t base_order_quantity = 100;
    int64_t tick_size = 10000;
    int64_t market_making_min_spread = 20000;
    double momentum_return_threshold = 0.00015;
    double imbalance_threshold = 0.35;
    double mean_reversion_ticks = 3.0;
    uint64_t simulated_latency_ns = 50000ULL;
    bool top_signal_only = true;
};

struct StrategyStats {
    uint64_t generated = 0;
    uint64_t accepted = 0;
    uint64_t rejected = 0;
    uint64_t pre_risk_skipped = 0;
    uint64_t pre_risk_resized = 0;
    uint64_t market_making_orders = 0;
    uint64_t momentum_orders = 0;
    uint64_t mean_reversion_orders = 0;
    uint64_t imbalance_orders = 0;
};

struct OrderBatch {
    std::array<OrderIntent, 6> orders{};
    size_t count = 0;

    void add(const OrderIntent& order) {
        if (count < orders.size()) {
            orders[count++] = order;
        }
    }
};

class StrategyEngine {
public:
    explicit StrategyEngine(StrategyConfig config = {}) : config_(config) {}

    [[nodiscard]] OrderBatch generate(
        const SymbolKey& symbol,
        const MarketData& data,
        const LimitOrderBook& book,
        const MarketFeatures& features,
        uint64_t decision_ts_ns) const {
        OrderBatch batch{};
        if (!features.valid) return batch;

        const BookMetrics metrics = book.metrics();
        if (!metrics.valid) return batch;

        if (config_.top_signal_only) {
            addTopSignal(symbol, data, metrics, features, decision_ts_ns, batch);
            return batch;
        }

        addMarketMaking(symbol, data, metrics, decision_ts_ns, batch);
        addMomentum(symbol, data, metrics, features, decision_ts_ns, batch);
        addMeanReversion(symbol, data, metrics, features, decision_ts_ns, batch);
        addImbalance(symbol, data, metrics, features, decision_ts_ns, batch);
        return batch;
    }

    [[nodiscard]] const StrategyConfig& config() const {
        return config_;
    }

private:
    void addTopSignal(
        const SymbolKey& symbol,
        const MarketData& data,
        const BookMetrics& metrics,
        const MarketFeatures& features,
        uint64_t decision_ts_ns,
        OrderBatch& batch) const {
        const double momentum_score = std::abs(features.return_n_ticks) / config_.momentum_return_threshold;
        const double imbalance_score = std::abs(features.imbalance) / config_.imbalance_threshold;
        const double mean_reversion_threshold = static_cast<double>(config_.tick_size) * config_.mean_reversion_ticks;
        const double mean_reversion_score = features.rolling_vwap > 0.0
            ? std::abs(features.mid - features.rolling_vwap) / mean_reversion_threshold
            : 0.0;

        if (momentum_score >= imbalance_score && momentum_score >= mean_reversion_score && momentum_score >= 1.0) {
            const Side side = features.return_n_ticks > 0.0 ? Side::Buy : Side::Sell;
            const int64_t price = side == Side::Buy ? metrics.best_ask : metrics.best_bid;
            batch.add(makeOrder(symbol, StrategyId::Momentum, OrderStyle::Aggressive,
                side, price, config_.base_order_quantity, data, decision_ts_ns));
            return;
        }

        if (imbalance_score >= mean_reversion_score && imbalance_score >= 1.0) {
            const Side side = features.imbalance > 0.0 ? Side::Buy : Side::Sell;
            const int64_t price = side == Side::Buy ? metrics.best_ask : metrics.best_bid;
            batch.add(makeOrder(symbol, StrategyId::Imbalance, OrderStyle::Aggressive,
                side, price, config_.base_order_quantity, data, decision_ts_ns));
            return;
        }

        if (mean_reversion_score >= 1.0) {
            const Side side = features.mid > features.rolling_vwap ? Side::Sell : Side::Buy;
            const int64_t price = side == Side::Buy ? metrics.best_ask : metrics.best_bid;
            batch.add(makeOrder(symbol, StrategyId::MeanReversion, OrderStyle::Aggressive,
                side, price, config_.base_order_quantity, data, decision_ts_ns));
            return;
        }

        addMarketMaking(symbol, data, metrics, decision_ts_ns, batch);
    }

    void addMarketMaking(
        const SymbolKey& symbol,
        const MarketData& data,
        const BookMetrics& metrics,
        uint64_t decision_ts_ns,
        OrderBatch& batch) const {
        if (metrics.spread < config_.market_making_min_spread) return;

        batch.add(makeOrder(symbol, StrategyId::MarketMaking, OrderStyle::Passive,
            Side::Buy, metrics.best_bid, config_.base_order_quantity, data, decision_ts_ns));
        batch.add(makeOrder(symbol, StrategyId::MarketMaking, OrderStyle::Passive,
            Side::Sell, metrics.best_ask, config_.base_order_quantity, data, decision_ts_ns));
    }

    void addMomentum(
        const SymbolKey& symbol,
        const MarketData& data,
        const BookMetrics& metrics,
        const MarketFeatures& features,
        uint64_t decision_ts_ns,
        OrderBatch& batch) const {
        if (features.return_n_ticks > config_.momentum_return_threshold) {
            batch.add(makeOrder(symbol, StrategyId::Momentum, OrderStyle::Aggressive,
                Side::Buy, metrics.best_ask, config_.base_order_quantity, data, decision_ts_ns));
        } else if (features.return_n_ticks < -config_.momentum_return_threshold) {
            batch.add(makeOrder(symbol, StrategyId::Momentum, OrderStyle::Aggressive,
                Side::Sell, metrics.best_bid, config_.base_order_quantity, data, decision_ts_ns));
        }
    }

    void addMeanReversion(
        const SymbolKey& symbol,
        const MarketData& data,
        const BookMetrics& metrics,
        const MarketFeatures& features,
        uint64_t decision_ts_ns,
        OrderBatch& batch) const {
        if (features.rolling_vwap <= 0.0) return;

        const double threshold = static_cast<double>(config_.tick_size) * config_.mean_reversion_ticks;
        const double deviation = features.mid - features.rolling_vwap;
        if (deviation > threshold) {
            batch.add(makeOrder(symbol, StrategyId::MeanReversion, OrderStyle::Aggressive,
                Side::Sell, metrics.best_bid, config_.base_order_quantity, data, decision_ts_ns));
        } else if (deviation < -threshold) {
            batch.add(makeOrder(symbol, StrategyId::MeanReversion, OrderStyle::Aggressive,
                Side::Buy, metrics.best_ask, config_.base_order_quantity, data, decision_ts_ns));
        }
    }

    void addImbalance(
        const SymbolKey& symbol,
        const MarketData& data,
        const BookMetrics& metrics,
        const MarketFeatures& features,
        uint64_t decision_ts_ns,
        OrderBatch& batch) const {
        if (features.imbalance > config_.imbalance_threshold) {
            batch.add(makeOrder(symbol, StrategyId::Imbalance, OrderStyle::Aggressive,
                Side::Buy, metrics.best_ask, config_.base_order_quantity, data, decision_ts_ns));
        } else if (features.imbalance < -config_.imbalance_threshold) {
            batch.add(makeOrder(symbol, StrategyId::Imbalance, OrderStyle::Aggressive,
                Side::Sell, metrics.best_bid, config_.base_order_quantity, data, decision_ts_ns));
        }
    }

    OrderIntent makeOrder(
        const SymbolKey& symbol,
        StrategyId strategy,
        OrderStyle style,
        Side side,
        int64_t price,
        int32_t quantity,
        const MarketData& data,
        uint64_t decision_ts_ns) const {
        OrderIntent order{};
        order.symbol = symbol;
        order.strategy = strategy;
        order.style = style;
        order.side = side;
        order.price = price;
        order.quantity = quantity;
        order.decision_ts_ns = decision_ts_ns;
        order.order_send_ts_ns = decision_ts_ns + config_.simulated_latency_ns;
        order.effective_ts_ns = config_.latency_aware_backtest
            ? data.ts_recv_ns + config_.simulated_latency_ns
            : data.ts_recv_ns;
        return order;
    }

    StrategyConfig config_;
};

class StrategySandbox {
public:
    StrategySandbox(StrategyConfig strategy_config = {}, RiskConfig risk_config = {}, GatewayConfig gateway_config = {})
        : strategy_(strategy_config), risk_(risk_config), gateway_(gateway_config) {}

    void onFeatures(
        const SymbolKey& symbol,
        const MarketData& data,
        const LimitOrderBook& book,
        const MarketFeatures& features,
        uint64_t decision_ts_ns) {
        const OrderBatch batch = strategy_.generate(symbol, data, book, features, decision_ts_ns);
        for (size_t i = 0; i < batch.count; ++i) {
            OrderIntent order = batch.orders[i];
            const int32_t admissible_qty = risk_.admissibleQuantity(order, data);
            if (admissible_qty <= 0) {
                ++stats_.pre_risk_skipped;
                continue;
            }
            if (admissible_qty < order.quantity) {
                order.quantity = admissible_qty;
                ++stats_.pre_risk_resized;
            }
            recordGenerated(order.strategy);
            const RiskRejectReason reject = risk_.submit(order, data);
            if (reject == RiskRejectReason::None) {
                ++stats_.accepted;
                gateway_.submitAccepted(order);
            } else {
                ++stats_.rejected;
                gateway_.submitRejected(order);
            }
        }
    }

    [[nodiscard]] const StrategyStats& stats() const {
        return stats_;
    }

    [[nodiscard]] const RiskStats& riskStats() const {
        return risk_.stats();
    }

    [[nodiscard]] const GatewayStats& gatewayStats() const {
        return gateway_.stats();
    }

    [[nodiscard]] LatencySummary orderSendLatency() const {
        return gateway_.orderSendLatency();
    }

    [[nodiscard]] LatencySummary exchangeAckLatency() const {
        return gateway_.exchangeAckLatency();
    }

private:
    void recordGenerated(StrategyId strategy) {
        ++stats_.generated;
        switch (strategy) {
            case StrategyId::MarketMaking:
                ++stats_.market_making_orders;
                break;
            case StrategyId::Momentum:
                ++stats_.momentum_orders;
                break;
            case StrategyId::MeanReversion:
                ++stats_.mean_reversion_orders;
                break;
            case StrategyId::Imbalance:
                ++stats_.imbalance_orders;
                break;
        }
    }

    StrategyEngine strategy_;
    RiskManager risk_;
    OrderGatewaySimulator gateway_;
    StrategyStats stats_{};
};
