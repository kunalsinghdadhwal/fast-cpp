#pragma once

#include "types.h"
#include <array>
#include <cstdint>
#include <cstdlib>
#include <unordered_map>

enum class StrategyId : uint8_t {
    MarketMaking,
    Momentum,
    MeanReversion,
    Imbalance
};

enum class OrderStyle : uint8_t {
    Passive,
    Aggressive
};

enum class RiskRejectReason : uint8_t {
    None,
    KillSwitch,
    StaleMarketData,
    MaxOrderSize,
    MaxOrderNotional,
    MaxPosition,
    SymbolPositionLimit
};

struct OrderIntent {
    SymbolKey symbol{};
    StrategyId strategy = StrategyId::MarketMaking;
    OrderStyle style = OrderStyle::Passive;
    Side side = Side::Unknown;
    int64_t price = 0;
    int32_t quantity = 0;
    uint64_t decision_ts_ns = 0;
    uint64_t order_send_ts_ns = 0;
    uint64_t effective_ts_ns = 0;
};

struct RiskConfig {
    bool kill_switch = false;
    int32_t max_position = 25000;
    int32_t per_symbol_max_position = 10000;
    int32_t max_order_size = 1000;
    int64_t max_order_notional = 1000000000000LL;
    uint64_t max_market_data_age_ns = 5000000ULL;
    uint64_t simulated_latency_ns = 50000ULL;
};

struct RiskStats {
    uint64_t accepted = 0;
    uint64_t rejected = 0;
    uint64_t stale_rejects = 0;
    uint64_t kill_switch_rejects = 0;
    uint64_t size_rejects = 0;
    uint64_t notional_rejects = 0;
    uint64_t position_rejects = 0;
    uint64_t symbol_position_rejects = 0;
    int64_t net_position = 0;
};

class RiskManager {
public:
    explicit RiskManager(RiskConfig config = {}) : config_(config) {}

    RiskRejectReason submit(const OrderIntent& order, const MarketData& data) {
        const RiskRejectReason reason = validate(order, data);
        if (reason != RiskRejectReason::None) {
            recordReject(reason);
            return reason;
        }

        accept(order);
        return RiskRejectReason::None;
    }

    void submitPrechecked(const OrderIntent& order) {
        accept(order);
    }

    [[nodiscard]] const RiskStats& stats() const {
        return stats_;
    }

    [[nodiscard]] int32_t admissibleQuantity(const OrderIntent& order, const MarketData& data) const {
        if (config_.kill_switch || order.quantity <= 0 || order.price <= 0) return 0;
        if (order.quantity > config_.max_order_size) return 0;

        const uint64_t check_ts_ns = order.effective_ts_ns > data.ts_recv_ns
            ? order.effective_ts_ns
            : data.ts_recv_ns;
        const uint64_t age_ns = check_ts_ns >= data.ts_exchange_ns
            ? check_ts_ns - data.ts_exchange_ns
            : 0;
        if (age_ns > config_.max_market_data_age_ns) return 0;

        const int64_t max_notional_qty = config_.max_order_notional / order.price;
        if (max_notional_qty <= 0) return 0;

        const int64_t side_sign = isSellSide(order.side) ? -1 : 1;
        const int64_t net_capacity = side_sign > 0
            ? static_cast<int64_t>(config_.max_position) - net_position_
            : static_cast<int64_t>(config_.max_position) + net_position_;
        if (net_capacity <= 0) return 0;

        const SymbolRisk* symbol = symbols_.find(order.symbol);
        const int32_t current_symbol_pos = symbol != nullptr ? symbol->position : 0;
        const int64_t symbol_capacity = side_sign > 0
            ? static_cast<int64_t>(config_.per_symbol_max_position) - current_symbol_pos
            : static_cast<int64_t>(config_.per_symbol_max_position) + current_symbol_pos;
        if (symbol_capacity <= 0) return 0;

        int64_t quantity = order.quantity;
        if (quantity > max_notional_qty) quantity = max_notional_qty;
        if (quantity > net_capacity) quantity = net_capacity;
        if (quantity > symbol_capacity) quantity = symbol_capacity;
        return quantity > 0 ? static_cast<int32_t>(quantity) : 0;
    }

    void setKillSwitch(bool enabled) {
        config_.kill_switch = enabled;
    }

private:
    struct SymbolRisk {
        int32_t position = 0;
    };

    class SymbolRiskTable {
    public:
        [[nodiscard]] const SymbolRisk* find(const SymbolKey& key) const {
            const size_t start = SymbolKeyHash{}(key) & Mask;
            for (size_t probe = 0; probe < Capacity; ++probe) {
                const size_t slot = (start + probe) & Mask;
                if (!occupied_[slot]) return findOverflow(key);
                if (keys_[slot] == key) return &values_[slot];
            }
            return findOverflow(key);
        }

        SymbolRisk& getOrCreate(const SymbolKey& key) {
            const size_t start = SymbolKeyHash{}(key) & Mask;
            for (size_t probe = 0; probe < Capacity; ++probe) {
                const size_t slot = (start + probe) & Mask;
                if (!occupied_[slot]) {
                    occupied_[slot] = true;
                    keys_[slot] = key;
                    return values_[slot];
                }
                if (keys_[slot] == key) return values_[slot];
            }
            return overflow_[key];
        }

    private:
        [[nodiscard]] const SymbolRisk* findOverflow(const SymbolKey& key) const {
            const auto it = overflow_.find(key);
            return it != overflow_.end() ? &it->second : nullptr;
        }

        static constexpr size_t Capacity = 128;
        static constexpr size_t Mask = Capacity - 1;
        std::array<SymbolKey, Capacity> keys_{};
        std::array<SymbolRisk, Capacity> values_{};
        std::array<bool, Capacity> occupied_{};
        std::unordered_map<SymbolKey, SymbolRisk, SymbolKeyHash> overflow_{};
    };

    RiskRejectReason validate(const OrderIntent& order, const MarketData& data) const {
        if (config_.kill_switch) return RiskRejectReason::KillSwitch;
        if (order.quantity <= 0 || order.quantity > config_.max_order_size) {
            return RiskRejectReason::MaxOrderSize;
        }
        if (order.price <= 0) return RiskRejectReason::MaxOrderNotional;

        const uint64_t check_ts_ns = order.effective_ts_ns > data.ts_recv_ns
            ? order.effective_ts_ns
            : data.ts_recv_ns;
        const uint64_t age_ns = check_ts_ns >= data.ts_exchange_ns
            ? check_ts_ns - data.ts_exchange_ns
            : 0;
        if (age_ns > config_.max_market_data_age_ns) {
            return RiskRejectReason::StaleMarketData;
        }

        const int64_t notional = order.price * static_cast<int64_t>(order.quantity);
        if (notional > config_.max_order_notional) {
            return RiskRejectReason::MaxOrderNotional;
        }

        const int32_t signed_qty = signedQuantity(order);
        const int64_t projected_net = net_position_ + signed_qty;
        if (std::llabs(projected_net) > config_.max_position) {
            return RiskRejectReason::MaxPosition;
        }

        const SymbolRisk* symbol = symbols_.find(order.symbol);
        const int32_t current_symbol_pos = symbol != nullptr ? symbol->position : 0;
        const int64_t projected_symbol = static_cast<int64_t>(current_symbol_pos) + signed_qty;
        if (std::llabs(projected_symbol) > config_.per_symbol_max_position) {
            return RiskRejectReason::SymbolPositionLimit;
        }

        return RiskRejectReason::None;
    }

    static int32_t signedQuantity(const OrderIntent& order) {
        if (isSellSide(order.side)) {
            return -order.quantity;
        }
        return order.quantity;
    }

    static bool isSellSide(Side side) {
        return side == Side::Sell || side == Side::Ask;
    }

    void recordReject(RiskRejectReason reason) {
        ++stats_.rejected;
        switch (reason) {
            case RiskRejectReason::KillSwitch:
                ++stats_.kill_switch_rejects;
                break;
            case RiskRejectReason::StaleMarketData:
                ++stats_.stale_rejects;
                break;
            case RiskRejectReason::MaxOrderSize:
                ++stats_.size_rejects;
                break;
            case RiskRejectReason::MaxOrderNotional:
                ++stats_.notional_rejects;
                break;
            case RiskRejectReason::MaxPosition:
                ++stats_.position_rejects;
                break;
            case RiskRejectReason::SymbolPositionLimit:
                ++stats_.symbol_position_rejects;
                break;
            case RiskRejectReason::None:
                break;
        }
    }

    void accept(const OrderIntent& order) {
        const int32_t signed_qty = signedQuantity(order);
        SymbolRisk& symbol = symbols_.getOrCreate(order.symbol);
        symbol.position += signed_qty;
        net_position_ += signed_qty;
        ++stats_.accepted;
        stats_.net_position = net_position_;
    }

    RiskConfig config_;
    SymbolRiskTable symbols_;
    RiskStats stats_{};
    int64_t net_position_ = 0;
};
