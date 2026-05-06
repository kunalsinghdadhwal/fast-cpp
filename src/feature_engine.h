#pragma once

#include "order_book.h"
#include "types.h"
#include <array>
#include <cmath>
#include <cstdint>

struct MarketFeatures {
    double mid = 0.0;
    int64_t spread = 0;
    double microprice = 0.0;
    double imbalance = 0.0;
    double rolling_vwap = 0.0;
    double rolling_volatility = 0.0;
    double trade_intensity = 0.0;
    int64_t signed_volume = 0;
    double return_n_ticks = 0.0;
    bool valid = false;
};

class FeatureEngine {
public:
    MarketFeatures update(const MarketData& data, const LimitOrderBook& book) {
        const BookMetrics metrics = book.metrics();
        if (!metrics.valid) return {};

        updateMid(metrics.mid);
        if (data.event_type == EventType::Trade && data.quantity > 0 && data.price > 0) {
            updateTrade(data);
        }
        expireTradeIntensity(data.ts_exchange_ns);

        const auto& bids = book.bids();
        const auto& asks = book.asks();
        const int64_t top_qty = static_cast<int64_t>(bids[0].quantity) + asks[0].quantity;

        MarketFeatures features{};
        features.mid = metrics.mid;
        features.spread = metrics.spread;
        features.microprice = top_qty > 0
            ? ((static_cast<double>(asks[0].price) * bids[0].quantity) +
               (static_cast<double>(bids[0].price) * asks[0].quantity)) / static_cast<double>(top_qty)
            : metrics.mid;
        features.imbalance = depthImbalance(book);
        features.rolling_vwap = rolling_qty_ > 0
            ? rolling_notional_ / static_cast<double>(rolling_qty_)
            : 0.0;
        features.rolling_volatility = volatility();
        features.trade_intensity = static_cast<double>(active_trade_count_);
        features.signed_volume = signed_volume_sum_;
        features.return_n_ticks = returnNTicks(metrics.mid);
        features.valid = true;
        last_ = features;
        return last_;
    }

    [[nodiscard]] const MarketFeatures& last() const {
        return last_;
    }

private:
    static constexpr size_t TradeWindow = 256;
    static constexpr size_t ReturnWindow = 128;
    static constexpr size_t MidWindow = ReturnWindow + 1;
    static constexpr uint64_t IntensityWindowNs = 1000000000ULL;

    struct TradeSample {
        uint64_t ts_exchange_ns = 0;
        int64_t notional = 0;
        int32_t quantity = 0;
        int32_t signed_quantity = 0;
    };

    static double depthImbalance(const LimitOrderBook& book) {
        int64_t bid_qty = 0;
        int64_t ask_qty = 0;
        for (const PriceLevel& level : book.bids()) bid_qty += level.quantity;
        for (const PriceLevel& level : book.asks()) ask_qty += level.quantity;
        const int64_t total = bid_qty + ask_qty;
        return total > 0
            ? static_cast<double>(bid_qty - ask_qty) / static_cast<double>(total)
            : 0.0;
    }

    void updateTrade(const MarketData& data) {
        TradeSample& slot = trades_[trade_head_];
        if (trade_count_ == TradeWindow && trade_head_ == intensity_tail_ && active_trade_count_ > 0) {
            --active_trade_count_;
            intensity_tail_ = (intensity_tail_ + 1) % TradeWindow;
        }
        rolling_notional_ -= static_cast<double>(slot.notional);
        rolling_qty_ -= slot.quantity;
        signed_volume_sum_ -= slot.signed_quantity;

        const int32_t signed_qty = data.side == Side::Sell ? -data.quantity : data.quantity;
        slot = {
            data.ts_exchange_ns,
            data.price * static_cast<int64_t>(data.quantity),
            data.quantity,
            signed_qty,
        };

        rolling_notional_ += static_cast<double>(slot.notional);
        rolling_qty_ += slot.quantity;
        signed_volume_sum_ += signed_qty;
        trade_head_ = (trade_head_ + 1) % TradeWindow;
        if (trade_count_ < TradeWindow) ++trade_count_;
        ++active_trade_count_;
    }

    void updateMid(double mid) {
        if (mid <= 0.0) return;

        if (last_mid_ > 0.0) {
            const double ret = std::log(mid / last_mid_);
            double& slot = returns_[return_head_];
            return_sum_ -= slot;
            return_sq_sum_ -= slot * slot;
            slot = ret;
            return_sum_ += ret;
            return_sq_sum_ += ret * ret;
            return_head_ = (return_head_ + 1) % ReturnWindow;
            if (return_count_ < ReturnWindow) ++return_count_;
        }

        mids_[mid_head_] = mid;
        mid_head_ = (mid_head_ + 1) % MidWindow;
        if (mid_count_ < MidWindow) ++mid_count_;
        last_mid_ = mid;
    }

    [[nodiscard]] double volatility() const {
        if (return_count_ < 2) return 0.0;
        const double mean = return_sum_ / static_cast<double>(return_count_);
        const double variance = (return_sq_sum_ / static_cast<double>(return_count_)) - (mean * mean);
        return std::sqrt(variance > 0.0 ? variance : 0.0);
    }

    void expireTradeIntensity(uint64_t now_ns) {
        while (active_trade_count_ > 0) {
            const TradeSample& oldest = trades_[intensity_tail_];
            if (oldest.ts_exchange_ns == 0 || now_ns < oldest.ts_exchange_ns ||
                now_ns - oldest.ts_exchange_ns <= IntensityWindowNs) {
                break;
            }
            intensity_tail_ = (intensity_tail_ + 1) % TradeWindow;
            --active_trade_count_;
        }
    }

    [[nodiscard]] double returnNTicks(double mid) const {
        if (mid <= 0.0 || mid_count_ <= ReturnWindow) return 0.0;
        const size_t oldest = mid_head_;
        const double previous = mids_[oldest];
        return previous > 0.0 ? (mid / previous) - 1.0 : 0.0;
    }

    std::array<TradeSample, TradeWindow> trades_{};
    std::array<double, ReturnWindow> returns_{};
    std::array<double, MidWindow> mids_{};

    size_t trade_head_ = 0;
    size_t trade_count_ = 0;
    size_t intensity_tail_ = 0;
    size_t active_trade_count_ = 0;
    size_t return_head_ = 0;
    size_t return_count_ = 0;
    size_t mid_head_ = 0;
    size_t mid_count_ = 0;

    double rolling_notional_ = 0.0;
    int64_t rolling_qty_ = 0;
    int64_t signed_volume_sum_ = 0;
    double return_sum_ = 0.0;
    double return_sq_sum_ = 0.0;
    double last_mid_ = 0.0;
    MarketFeatures last_{};
};
