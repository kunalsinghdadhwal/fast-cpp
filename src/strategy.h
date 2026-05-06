#pragma once

#include "feature_engine.h"
#include "order_book.h"
#include "risk.h"
#include "types.h"
#include <array>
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
};

struct StrategyStats {
    uint64_t generated = 0;
    uint64_t accepted = 0;
    uint64_t rejected = 0;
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
        const MarketFeatures& features) const {
        OrderBatch batch{};
        if (!features.valid) return batch;

        const BookMetrics metrics = book.metrics();
        if (!metrics.valid) return batch;

        addMarketMaking(symbol, data, metrics, batch);
        addMomentum(symbol, data, metrics, features, batch);
        addMeanReversion(symbol, data, metrics, features, batch);
        addImbalance(symbol, data, metrics, features, batch);
        return batch;
    }

    [[nodiscard]] const StrategyConfig& config() const {
        return config_;
    }

private:
    void addMarketMaking(
        const SymbolKey& symbol,
        const MarketData& data,
        const BookMetrics& metrics,
        OrderBatch& batch) const {
        if (metrics.spread < config_.market_making_min_spread) return;

        batch.add(makeOrder(symbol, StrategyId::MarketMaking, OrderStyle::Passive,
            Side::Buy, metrics.best_bid, config_.base_order_quantity, data));
        batch.add(makeOrder(symbol, StrategyId::MarketMaking, OrderStyle::Passive,
            Side::Sell, metrics.best_ask, config_.base_order_quantity, data));
    }

    void addMomentum(
        const SymbolKey& symbol,
        const MarketData& data,
        const BookMetrics& metrics,
        const MarketFeatures& features,
        OrderBatch& batch) const {
        if (features.return_n_ticks > config_.momentum_return_threshold) {
            batch.add(makeOrder(symbol, StrategyId::Momentum, OrderStyle::Aggressive,
                Side::Buy, metrics.best_ask, config_.base_order_quantity, data));
        } else if (features.return_n_ticks < -config_.momentum_return_threshold) {
            batch.add(makeOrder(symbol, StrategyId::Momentum, OrderStyle::Aggressive,
                Side::Sell, metrics.best_bid, config_.base_order_quantity, data));
        }
    }

    void addMeanReversion(
        const SymbolKey& symbol,
        const MarketData& data,
        const BookMetrics& metrics,
        const MarketFeatures& features,
        OrderBatch& batch) const {
        if (features.rolling_vwap <= 0.0) return;

        const double threshold = static_cast<double>(config_.tick_size) * config_.mean_reversion_ticks;
        const double deviation = features.mid - features.rolling_vwap;
        if (deviation > threshold) {
            batch.add(makeOrder(symbol, StrategyId::MeanReversion, OrderStyle::Aggressive,
                Side::Sell, metrics.best_bid, config_.base_order_quantity, data));
        } else if (deviation < -threshold) {
            batch.add(makeOrder(symbol, StrategyId::MeanReversion, OrderStyle::Aggressive,
                Side::Buy, metrics.best_ask, config_.base_order_quantity, data));
        }
    }

    void addImbalance(
        const SymbolKey& symbol,
        const MarketData& data,
        const BookMetrics& metrics,
        const MarketFeatures& features,
        OrderBatch& batch) const {
        if (features.imbalance > config_.imbalance_threshold) {
            batch.add(makeOrder(symbol, StrategyId::Imbalance, OrderStyle::Aggressive,
                Side::Buy, metrics.best_ask, config_.base_order_quantity, data));
        } else if (features.imbalance < -config_.imbalance_threshold) {
            batch.add(makeOrder(symbol, StrategyId::Imbalance, OrderStyle::Aggressive,
                Side::Sell, metrics.best_bid, config_.base_order_quantity, data));
        }
    }

    OrderIntent makeOrder(
        const SymbolKey& symbol,
        StrategyId strategy,
        OrderStyle style,
        Side side,
        int64_t price,
        int32_t quantity,
        const MarketData& data) const {
        OrderIntent order{};
        order.symbol = symbol;
        order.strategy = strategy;
        order.style = style;
        order.side = side;
        order.price = price;
        order.quantity = quantity;
        order.decision_ts_ns = data.ts_recv_ns;
        order.effective_ts_ns = config_.latency_aware_backtest
            ? data.ts_recv_ns + config_.simulated_latency_ns
            : data.ts_recv_ns;
        return order;
    }

    StrategyConfig config_;
};

class StrategySandbox {
public:
    StrategySandbox(StrategyConfig strategy_config = {}, RiskConfig risk_config = {})
        : strategy_(strategy_config), risk_(risk_config) {}

    void onFeatures(
        const SymbolKey& symbol,
        const MarketData& data,
        const LimitOrderBook& book,
        const MarketFeatures& features) {
        const OrderBatch batch = strategy_.generate(symbol, data, book, features);
        for (size_t i = 0; i < batch.count; ++i) {
            const OrderIntent& order = batch.orders[i];
            recordGenerated(order.strategy);
            const RiskRejectReason reject = risk_.submit(order, data);
            if (reject == RiskRejectReason::None) {
                ++stats_.accepted;
            } else {
                ++stats_.rejected;
            }
        }
    }

    [[nodiscard]] const StrategyStats& stats() const {
        return stats_;
    }

    [[nodiscard]] const RiskStats& riskStats() const {
        return risk_.stats();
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
    StrategyStats stats_{};
};
