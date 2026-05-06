#pragma once

#include <cstdint>
#include <cstddef>
#include <array>
#include <type_traits>

enum class EventType : uint8_t {
    Quote,
    Add,
    Modify,
    Cancel,
    Trade,
    Snapshot,
    Unknown
};

enum class Side : uint8_t {
    None,
    Bid,
    Ask,
    Buy,
    Sell,
    Unknown
};

enum class ReplayMode : uint8_t {
    Realtime,
    FixedRate,
    MaxSpeed
};

struct ReplayConfig {
    const char* path = "data/mock_market_data.csv";
    ReplayMode mode = ReplayMode::MaxSpeed;
    uint64_t fixed_rate_per_sec = 100000;
    size_t queue_capacity = 65536;
    bool verbose = false;
};

struct alignas(64) MarketData {
    uint64_t ts_exchange_ns = 0;
    uint64_t ts_recv_ns = 0;
    uint64_t sequence = 0;
    uint64_t order_id = 0;
    uint64_t trade_id = 0;
    uint64_t local_enqueue_ns = 0;
    uint64_t local_dequeue_ns = 0;

    int64_t price = 0;
    int64_t bid_price = 0;
    int64_t ask_price = 0;

    int32_t quantity = 0;
    int32_t bid_quantity = 0;
    int32_t ask_quantity = 0;

    char symbol[16] = {};
    char venue[8] = {};

    uint16_t flags = 0;
    EventType event_type = EventType::Unknown;
    Side side = Side::Unknown;
    uint8_t reserved[4] = {};
};

static_assert(alignof(MarketData) == 64);
static_assert(sizeof(MarketData) == 128);
static_assert(std::is_trivially_copyable_v<MarketData>);

struct SymbolKey {
    std::array<char, 16> value{};

    bool operator==(const SymbolKey& other) const {
        return value == other.value;
    }
};

struct SymbolKeyHash {
    size_t operator()(const SymbolKey& key) const {
        uint64_t hash = 1469598103934665603ULL;
        for (char ch : key.value) {
            hash ^= static_cast<uint8_t>(ch);
            hash *= 1099511628211ULL;
        }
        return static_cast<size_t>(hash);
    }
};
