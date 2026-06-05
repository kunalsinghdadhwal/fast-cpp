#pragma once

#include "types.h"
#include <array>
#include <cstdint>
#include <unordered_map>

struct PriceLevel {
    int64_t price = 0;
    int32_t quantity = 0;
};

struct BookMetrics {
    int64_t best_bid = 0;
    int64_t best_ask = 0;
    int64_t spread = 0;
    double mid = 0.0;
    double imbalance = 0.0;
    bool valid = false;
};

class LimitOrderBook {
public:
    void apply(const MarketData& data) {
        switch (data.event_type) {
            case EventType::Quote:
            case EventType::Snapshot:
                applyQuote(data);
                break;
            case EventType::Add:
                addOrder(data);
                break;
            case EventType::Modify:
                modifyOrder(data);
                break;
            case EventType::Cancel:
                cancelOrder(data);
                break;
            case EventType::Trade:
                applyTrade(data);
                break;
            default:
                break;
        }
    }

    [[nodiscard]] BookMetrics metrics() const {
        BookMetrics result{};
        const PriceLevel& bid = bids_[0];
        const PriceLevel& ask = asks_[0];
        if (bid.price <= 0 || ask.price <= 0 || bid.price >= ask.price) {
            return result;
        }

        const int64_t total_qty = static_cast<int64_t>(bid.quantity) + ask.quantity;
        result.best_bid = bid.price;
        result.best_ask = ask.price;
        result.spread = ask.price - bid.price;
        result.mid = (static_cast<double>(bid.price) + static_cast<double>(ask.price)) * 0.5;
        result.imbalance = total_qty > 0
            ? static_cast<double>(bid.quantity - ask.quantity) / static_cast<double>(total_qty)
            : 0.0;
        result.valid = true;
        return result;
    }

    [[nodiscard]] const std::array<PriceLevel, 3>& bids() const {
        return bids_;
    }

    [[nodiscard]] const std::array<PriceLevel, 3>& asks() const {
        return asks_;
    }

private:
    struct OrderEntry {
        int64_t price = 0;
        int32_t quantity = 0;
        Side side = Side::Unknown;
    };

    void applyQuote(const MarketData& data) {
        pruneBetterThan(bids_, data.bid_price, true);
        pruneBetterThan(asks_, data.ask_price, false);
        setLevel(bids_, data.bid_price, data.bid_quantity, true);
        setLevel(asks_, data.ask_price, data.ask_quantity, false);
    }

    void addOrder(const MarketData& data) {
        reserveOrders();
        if (data.order_id != 0) {
            orders_[data.order_id] = {data.price, data.quantity, data.side};
        }
        updateSide(data.side, data.price, data.quantity);
    }

    void modifyOrder(const MarketData& data) {
        reserveOrders();
        const auto it = orders_.find(data.order_id);
        if (it != orders_.end()) {
            updateSide(it->second.side, it->second.price, -it->second.quantity);
            it->second = {data.price, data.quantity, data.side};
        } else if (data.order_id != 0) {
            orders_[data.order_id] = {data.price, data.quantity, data.side};
        }
        updateSide(data.side, data.price, data.quantity);
    }

    void cancelOrder(const MarketData& data) {
        reserveOrders();
        const auto it = orders_.find(data.order_id);
        if (it != orders_.end()) {
            updateSide(it->second.side, it->second.price, -it->second.quantity);
            orders_.erase(it);
            return;
        }
        updateSide(data.side, data.price, -data.quantity);
    }

    void applyTrade(const MarketData& data) {
        if (data.side == Side::Buy) {
            updateSide(Side::Ask, data.price > 0 ? data.price : asks_[0].price, -data.quantity);
        } else if (data.side == Side::Sell) {
            updateSide(Side::Bid, data.price > 0 ? data.price : bids_[0].price, -data.quantity);
        }
    }

    void updateSide(Side side, int64_t price, int32_t delta_quantity) {
        if (side == Side::Bid) {
            updateLevel(bids_, price, delta_quantity, true);
        } else if (side == Side::Ask) {
            updateLevel(asks_, price, delta_quantity, false);
        }
    }

    static void setLevel(std::array<PriceLevel, 3>& levels, int64_t price, int32_t quantity, bool descending) {
        if (price <= 0 || quantity <= 0) return;
        for (PriceLevel& level : levels) {
            if (level.price == price) {
                level.quantity = quantity;
                sortLevels(levels, descending);
                return;
            }
        }
        updateLevel(levels, price, quantity, descending);
    }

    static void updateLevel(std::array<PriceLevel, 3>& levels, int64_t price, int32_t delta_quantity, bool descending) {
        if (price <= 0 || delta_quantity == 0) return;

        for (PriceLevel& level : levels) {
            if (level.price == price) {
                const int64_t next_qty = static_cast<int64_t>(level.quantity) + delta_quantity;
                if (next_qty <= 0) {
                    level = {};
                } else {
                    level.quantity = static_cast<int32_t>(next_qty);
                }
                sortLevels(levels, descending);
                return;
            }
        }

        if (delta_quantity < 0) return;

        for (PriceLevel& level : levels) {
            if (level.price == 0) {
                level = {price, delta_quantity};
                sortLevels(levels, descending);
                return;
            }
        }

        PriceLevel& worst = levels.back();
        if ((descending && price > worst.price) || (!descending && price < worst.price)) {
            worst = {price, delta_quantity};
            sortLevels(levels, descending);
        }
    }

    static void sortLevels(std::array<PriceLevel, 3>& levels, bool descending) {
        for (size_t i = 1; i < levels.size(); ++i) {
            PriceLevel current = levels[i];
            size_t j = i;
            while (j > 0 && better(current, levels[j - 1], descending)) {
                levels[j] = levels[j - 1];
                --j;
            }
            levels[j] = current;
        }
    }

    static bool better(const PriceLevel& lhs, const PriceLevel& rhs, bool descending) {
        if (lhs.price == 0) return false;
        if (rhs.price == 0) return true;
        return descending ? lhs.price > rhs.price : lhs.price < rhs.price;
    }

    static void pruneBetterThan(std::array<PriceLevel, 3>& levels, int64_t best_price, bool descending) {
        if (best_price <= 0) return;
        for (PriceLevel& level : levels) {
            if (level.price == 0) continue;
            if ((descending && level.price > best_price) || (!descending && level.price < best_price)) {
                level = {};
            }
        }
        sortLevels(levels, descending);
    }

    void reserveOrders() {
        if (orders_reserved_) return;
        orders_.max_load_factor(0.7F);
        orders_.reserve(32768);
        orders_reserved_ = true;
    }

    std::array<PriceLevel, 3> bids_{};
    std::array<PriceLevel, 3> asks_{};
    std::unordered_map<uint64_t, OrderEntry> orders_;
    bool orders_reserved_ = false;
};
