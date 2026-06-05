#include "market_data.h"
#include "feature_engine.h"
#include "logger.h"
#include "strategy.h"
#include "thread_affinity.h"
#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <string_view>
#include <unordered_map>

namespace {

using Clock = std::chrono::steady_clock;

uint64_t steadyNowNs() {
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now().time_since_epoch()).count());
}

struct CsvFields {
    std::array<std::string_view, 16> values{};
    size_t count = 0;
};

struct SymbolState {
    LimitOrderBook book;
    FeatureEngine features;
};

class SymbolStateTable {
public:
    SymbolState& getOrCreate(const SymbolKey& key) {
        const size_t start = SymbolKeyHash{}(key) & Mask;
        for (size_t probe = 0; probe < Capacity; ++probe) {
            const size_t slot = (start + probe) & Mask;
            if (!occupied_[slot]) {
                occupied_[slot] = true;
                keys_[slot] = key;
                return states_[slot];
            }
            if (keys_[slot] == key) {
                return states_[slot];
            }
        }

        return overflow_[key];
    }

private:
    static constexpr size_t Capacity = 128;
    static constexpr size_t Mask = Capacity - 1;
    std::array<SymbolKey, Capacity> keys_{};
    std::array<SymbolState, Capacity> states_{};
    std::array<bool, Capacity> occupied_{};
    std::unordered_map<SymbolKey, SymbolState, SymbolKeyHash> overflow_{};
};

std::string_view trim(std::string_view value) {
    while (!value.empty() && (value.front() == ' ' || value.front() == '\t' || value.front() == '\r')) {
        value.remove_prefix(1);
    }
    while (!value.empty() && (value.back() == ' ' || value.back() == '\t' || value.back() == '\r')) {
        value.remove_suffix(1);
    }
    return value;
}

CsvFields splitCsvLine(std::string_view line) {
    CsvFields fields{};
    size_t start = 0;
    while (start <= line.size()) {
        const size_t comma = line.find(',', start);
        if (comma == std::string_view::npos) {
            if (fields.count < fields.values.size()) {
                fields.values[fields.count++] = trim(line.substr(start));
            }
            break;
        }
        if (fields.count < fields.values.size()) {
            fields.values[fields.count++] = trim(line.substr(start, comma - start));
        }
        start = comma + 1;
    }
    return fields;
}

template <typename T>
bool parseInteger(std::string_view text, T& out) {
    text = trim(text);
    if (text.empty()) return false;
    T value{};
    const auto* first = text.data();
    const auto* last = text.data() + text.size();
    auto [ptr, ec] = std::from_chars(first, last, value);
    if (ec != std::errc{} || ptr != last) return false;
    out = value;
    return true;
}

void copyFixed(char* dst, size_t dst_size, std::string_view src) {
    std::memset(dst, 0, dst_size);
    const size_t copy_len = std::min(dst_size - 1, src.size());
    std::memcpy(dst, src.data(), copy_len);
}

SymbolKey makeSymbolKey(const char* symbol) {
    SymbolKey key{};
    std::memcpy(key.value.data(), symbol, key.value.size());
    return key;
}

EventType parseEventType(std::string_view value) {
    if (value.empty()) return EventType::Unknown;
    switch (value.front()) {
        case 'A':
            return value == "ADD" ? EventType::Add : EventType::Unknown;
        case 'C':
            return value == "CANCEL" ? EventType::Cancel : EventType::Unknown;
        case 'M':
            return value == "MODIFY" ? EventType::Modify : EventType::Unknown;
        case 'Q':
            return value == "QUOTE" ? EventType::Quote : EventType::Unknown;
        case 'S':
            return value == "SNAPSHOT" ? EventType::Snapshot : EventType::Unknown;
        case 'T':
            return value == "TRADE" ? EventType::Trade : EventType::Unknown;
        default:
            return EventType::Unknown;
    }
}

Side parseSide(std::string_view value) {
    if (value.empty()) return Side::Unknown;
    switch (value.front()) {
        case 'A':
            return value == "ASK" ? Side::Ask : Side::Unknown;
        case 'B':
            if (value == "BID") return Side::Bid;
            if (value == "BUY") return Side::Buy;
            return Side::Unknown;
        case 'N':
            return value == "NONE" ? Side::None : Side::Unknown;
        case 'S':
            return value == "SELL" ? Side::Sell : Side::Unknown;
        default:
            return Side::Unknown;
    }
}

uint16_t parseFlags(std::string_view value) {
    if (value.empty()) return 0;
    switch (value.front()) {
        case 'A':
            return value == "AUCTION" ? static_cast<uint16_t>(1u << 4) : 0;
        case 'C':
            return value == "CLOSE" ? static_cast<uint16_t>(1u << 2) : 0;
        case 'H':
            return value == "HALT_RESUME" ? static_cast<uint16_t>(1u << 5) : 0;
        case 'O':
            if (value == "OPEN") return 1u << 1;
            if (value == "ODDLOT") return 1u << 3;
            return 0;
        case 'R':
            return value == "REG" ? static_cast<uint16_t>(1u << 0) : 0;
        default:
            return 0;
    }
}

bool isHeader(const std::string& line) {
    return line.rfind("ts_exchange_ns", 0) == 0;
}

bool parseExtendedMarketData(const CsvFields& fields, MarketData& out) {
    if (fields.count < 16) return false;
    MarketData data{};
    if (!parseInteger(fields.values[0], data.ts_exchange_ns)) return false;
    if (!parseInteger(fields.values[1], data.ts_recv_ns)) return false;
    copyFixed(data.venue, sizeof(data.venue), fields.values[2]);
    copyFixed(data.symbol, sizeof(data.symbol), fields.values[3]);
    if (!parseInteger(fields.values[4], data.sequence)) return false;
    data.event_type = parseEventType(fields.values[5]);
    data.side = parseSide(fields.values[6]);
    if (!parseInteger(fields.values[7], data.order_id)) return false;
    if (!parseInteger(fields.values[8], data.price)) return false;
    if (!parseInteger(fields.values[9], data.quantity)) return false;
    if (!parseInteger(fields.values[10], data.bid_price)) return false;
    if (!parseInteger(fields.values[11], data.bid_quantity)) return false;
    if (!parseInteger(fields.values[12], data.ask_price)) return false;
    if (!parseInteger(fields.values[13], data.ask_quantity)) return false;
    if (!parseInteger(fields.values[14], data.trade_id)) return false;
    data.flags = parseFlags(fields.values[15]);
    out = data;
    return data.event_type != EventType::Unknown && data.side != Side::Unknown;
}

void applyReplayPacing(
    const MarketData& data,
    ReplayMode mode,
    uint64_t fixed_rate_per_sec,
    bool& has_previous_ts,
    uint64_t& previous_ts_exchange_ns,
    Clock::time_point& next_fixed_deadline) {
    if (mode == ReplayMode::MaxSpeed) return;

    if (mode == ReplayMode::Realtime) {
        if (has_previous_ts && data.ts_exchange_ns > previous_ts_exchange_ns) {
            const uint64_t delta = std::min<uint64_t>(data.ts_exchange_ns - previous_ts_exchange_ns, 1000000000ULL);
            std::this_thread::sleep_for(std::chrono::nanoseconds(delta));
        }
        previous_ts_exchange_ns = data.ts_exchange_ns;
        has_previous_ts = true;
        return;
    }

    const uint64_t rate = std::max<uint64_t>(1, fixed_rate_per_sec);
    next_fixed_deadline += std::chrono::nanoseconds(1000000000ULL / rate);
    std::this_thread::sleep_until(next_fixed_deadline);
}

} // namespace

MarketDataParser::MarketDataParser(ReplayConfig config)
    : config_(config),
      running(false),
      producerDone(false),
      pool(config.queue_capacity),
      dataQueue(config.queue_capacity, pool),
      parsed(0),
      pushed(0),
      processed(0),
      parse_errors(0),
      sequence_gaps(0),
      duplicates(0),
      out_of_order(0),
      queue_full_retries(0),
      book_updates(0),
      feature_updates(0),
      strategy_orders(0),
      strategy_accepted(0),
      strategy_rejected(0),
      strategy_pre_risk_skipped(0),
      strategy_pre_risk_resized(0),
      market_making_orders(0),
      momentum_orders(0),
      mean_reversion_orders(0),
      imbalance_orders(0),
      stale_rejects(0),
      position_rejects(0),
      net_position(0),
      gateway_new_orders(0),
      gateway_acks(0),
      gateway_partial_fills(0),
      gateway_fills(0),
      gateway_cancels(0),
      gateway_rejects(0),
      gateway_replaces(0),
      gateway_max_queue_position(0) {}

MarketDataParser::~MarketDataParser() {
    stop();
}

void MarketDataParser::start() {
    running.store(true, std::memory_order_release);
    producerDone.store(false, std::memory_order_release);
    Logger::getInstance().log("Starting market data replay from " + std::string(config_.path), true);
    producerThread = std::thread(&MarketDataParser::replayData, this);
    consumerThread = std::thread(&MarketDataParser::processData, this);
}

void MarketDataParser::stop() {
    running.store(false, std::memory_order_release);
    wait();
}

void MarketDataParser::wait() {
    if (producerThread.joinable()) {
        producerThread.join();
    }
    if (consumerThread.joinable()) {
        consumerThread.join();
    }
}

bool MarketDataParser::processNext(MarketData& data) {
    return dataQueue.pop(data);
}

ReplayStats MarketDataParser::stats() const {
    ReplayStats result{};
    result.parsed = parsed.load(std::memory_order_relaxed);
    result.pushed = pushed.load(std::memory_order_relaxed);
    result.processed = processed.load(std::memory_order_relaxed);
    result.parse_errors = parse_errors.load(std::memory_order_relaxed);
    result.sequence_gaps = sequence_gaps.load(std::memory_order_relaxed);
    result.duplicates = duplicates.load(std::memory_order_relaxed);
    result.out_of_order = out_of_order.load(std::memory_order_relaxed);
    result.queue_full_retries = queue_full_retries.load(std::memory_order_relaxed);
    result.book_updates = book_updates.load(std::memory_order_relaxed);
    result.feature_updates = feature_updates.load(std::memory_order_relaxed);
    result.strategy_orders = strategy_orders.load(std::memory_order_relaxed);
    result.strategy_accepted = strategy_accepted.load(std::memory_order_relaxed);
    result.strategy_rejected = strategy_rejected.load(std::memory_order_relaxed);
    result.strategy_pre_risk_skipped = strategy_pre_risk_skipped.load(std::memory_order_relaxed);
    result.strategy_pre_risk_resized = strategy_pre_risk_resized.load(std::memory_order_relaxed);
    result.market_making_orders = market_making_orders.load(std::memory_order_relaxed);
    result.momentum_orders = momentum_orders.load(std::memory_order_relaxed);
    result.mean_reversion_orders = mean_reversion_orders.load(std::memory_order_relaxed);
    result.imbalance_orders = imbalance_orders.load(std::memory_order_relaxed);
    result.stale_rejects = stale_rejects.load(std::memory_order_relaxed);
    result.position_rejects = position_rejects.load(std::memory_order_relaxed);
    result.net_position = net_position.load(std::memory_order_relaxed);
    result.gateway_new_orders = gateway_new_orders.load(std::memory_order_relaxed);
    result.gateway_acks = gateway_acks.load(std::memory_order_relaxed);
    result.gateway_partial_fills = gateway_partial_fills.load(std::memory_order_relaxed);
    result.gateway_fills = gateway_fills.load(std::memory_order_relaxed);
    result.gateway_cancels = gateway_cancels.load(std::memory_order_relaxed);
    result.gateway_rejects = gateway_rejects.load(std::memory_order_relaxed);
    result.gateway_replaces = gateway_replaces.load(std::memory_order_relaxed);
    result.gateway_max_queue_position = gateway_max_queue_position.load(std::memory_order_relaxed);
    result.feed_latency = feed_latency_summary;
    result.queue_latency = queue_latency_summary;
    result.strategy_decision_latency = strategy_decision_latency_summary;
    result.strategy_pipeline_latency = strategy_pipeline_latency_summary;
    result.order_send_latency = order_send_latency_summary;
    result.exchange_ack_latency = exchange_ack_latency_summary;
    return result;
}

void MarketDataParser::replayData() {
    Logger& logger = Logger::getInstance();
    try {
        setThreadAffinity(std::this_thread::get_id(), 0);
    } catch (const std::exception& e) {
        logger.log("Producer affinity skipped: " + std::string(e.what()));
    }

    std::ifstream input(config_.path);
    if (!input.is_open()) {
        logger.log("Failed to open market data file: " + std::string(config_.path), true);
        running.store(false, std::memory_order_release);
        producerDone.store(true, std::memory_order_release);
        return;
    }

    std::unordered_map<SymbolKey, uint64_t, SymbolKeyHash> last_sequence_by_symbol;
    last_sequence_by_symbol.reserve(64);
    std::string line;
    uint64_t line_number = 0;
    bool has_previous_ts = false;
    uint64_t previous_ts_exchange_ns = 0;
    auto next_fixed_deadline = Clock::now();

    while (running.load(std::memory_order_acquire) && std::getline(input, line)) {
        ++line_number;
        if (line.empty() || isHeader(line)) continue;

        const auto fields = splitCsvLine(line);
        MarketData data{};
        const bool ok = parseExtendedMarketData(fields, data);
        if (!ok) {
            parse_errors.fetch_add(1, std::memory_order_relaxed);
            continue;
        }

        parsed.fetch_add(1, std::memory_order_relaxed);

        const SymbolKey symbol = makeSymbolKey(data.symbol);
        const auto it = last_sequence_by_symbol.find(symbol);
        if (it != last_sequence_by_symbol.end()) {
            if (data.sequence == it->second) {
                duplicates.fetch_add(1, std::memory_order_relaxed);
            } else if (data.sequence < it->second) {
                out_of_order.fetch_add(1, std::memory_order_relaxed);
            } else if (data.sequence > it->second + 1) {
                sequence_gaps.fetch_add(1, std::memory_order_relaxed);
            }
            if (data.sequence > it->second) {
                it->second = data.sequence;
            }
        } else {
            last_sequence_by_symbol.emplace(symbol, data.sequence);
        }

        applyReplayPacing(
            data,
            config_.mode,
            config_.fixed_rate_per_sec,
            has_previous_ts,
            previous_ts_exchange_ns,
            next_fixed_deadline);

        data.local_enqueue_ns = steadyNowNs();
        while (running.load(std::memory_order_acquire) && !dataQueue.push(data)) {
            queue_full_retries.fetch_add(1, std::memory_order_relaxed);
            std::this_thread::yield();
        }
        if (!running.load(std::memory_order_acquire)) {
            break;
        }
        pushed.fetch_add(1, std::memory_order_relaxed);

        if ((line_number & 0xFFFFF) == 0) {
            logger.log("Replay progress lines=" + std::to_string(line_number) +
                       " pushed=" + std::to_string(pushed.load(std::memory_order_relaxed)));
        }
    }

    producerDone.store(true, std::memory_order_release);
    running.store(false, std::memory_order_release);
    logger.log("Producer replay finished, pushed=" + std::to_string(pushed.load(std::memory_order_relaxed)));
}

void MarketDataParser::processData() {
    Logger& logger = Logger::getInstance();
    try {
        setThreadAffinity(std::this_thread::get_id(), 1);
    } catch (const std::exception& e) {
        logger.log("Consumer affinity skipped: " + std::string(e.what()));
    }

    uint64_t local_processed = 0;
    uint64_t local_book_updates = 0;
    uint64_t local_feature_updates = 0;
    size_t empty_count = 0;
    const auto start = Clock::now();
    SymbolStateTable symbol_state;
    StrategyConfig strategy_config{};
    RiskConfig risk_config{};
    risk_config.simulated_latency_ns = strategy_config.simulated_latency_ns;
    GatewayConfig gateway_config{};
    gateway_config.exchange_latency_ns = strategy_config.simulated_latency_ns;
    gateway_config.verbose = config_.verbose;
    StrategySandbox sandbox(strategy_config, risk_config, gateway_config);
    LatencyHistogram feed_latency;
    LatencyHistogram queue_latency;
    LatencyHistogram strategy_decision_latency;
    LatencyHistogram strategy_pipeline_latency;
    constexpr size_t BatchSize = 4;
    std::array<MarketData, BatchSize> batch{};

    auto process_message = [&](MarketData& data, uint64_t dequeue_ts_ns) {
        data.local_dequeue_ns = dequeue_ts_ns;
        if (data.ts_recv_ns >= data.ts_exchange_ns) {
            feed_latency.observe(data.ts_recv_ns - data.ts_exchange_ns);
        }
        if (data.local_dequeue_ns >= data.local_enqueue_ns) {
            queue_latency.observe(data.local_dequeue_ns - data.local_enqueue_ns);
        }
        const SymbolKey symbol = makeSymbolKey(data.symbol);
        SymbolState& state = symbol_state.getOrCreate(symbol);
        state.book.apply(data);
        ++local_book_updates;
        const MarketFeatures features = state.features.update(data, state.book);
        if (features.valid) {
            ++local_feature_updates;
            const uint64_t decision_ts_ns = steadyNowNs();
            strategy_decision_latency.observe(decision_ts_ns - data.local_dequeue_ns);
            sandbox.onFeatures(symbol, data, state.book, features, decision_ts_ns);
            const uint64_t strategy_done_ts_ns = steadyNowNs();
            strategy_pipeline_latency.observe(strategy_done_ts_ns - decision_ts_ns);
        }
        ++local_processed;
    };

    while (running.load(std::memory_order_acquire) || !producerDone.load(std::memory_order_acquire)) {
        size_t batch_count = 0;
        while (batch_count < BatchSize && dataQueue.pop(batch[batch_count])) {
            ++batch_count;
        }

        if (batch_count > 0) {
            const uint64_t dequeue_ts_ns = steadyNowNs();
            for (size_t i = 0; i < batch_count; ++i) {
                process_message(batch[i], dequeue_ts_ns);
            }
            empty_count = 0;
            continue;
        }

        if (++empty_count < 10000) continue;
        if (empty_count < 100000) {
            std::this_thread::yield();
            continue;
        }
        std::this_thread::sleep_for(std::chrono::microseconds(20));
        empty_count = 10000;
    }

    for (;;) {
        size_t batch_count = 0;
        while (batch_count < BatchSize && dataQueue.pop(batch[batch_count])) {
            ++batch_count;
        }
        if (batch_count == 0) break;
        const uint64_t dequeue_ts_ns = steadyNowNs();
        for (size_t i = 0; i < batch_count; ++i) {
            process_message(batch[i], dequeue_ts_ns);
        }
    }

    const StrategyStats strategy_stats = sandbox.stats();
    const RiskStats risk_stats = sandbox.riskStats();
    const GatewayStats gateway_stats = sandbox.gatewayStats();
    processed.store(local_processed, std::memory_order_relaxed);
    book_updates.store(local_book_updates, std::memory_order_relaxed);
    feature_updates.store(local_feature_updates, std::memory_order_relaxed);
    strategy_orders.store(strategy_stats.generated, std::memory_order_relaxed);
    strategy_accepted.store(strategy_stats.accepted, std::memory_order_relaxed);
    strategy_rejected.store(strategy_stats.rejected, std::memory_order_relaxed);
    strategy_pre_risk_skipped.store(strategy_stats.pre_risk_skipped, std::memory_order_relaxed);
    strategy_pre_risk_resized.store(strategy_stats.pre_risk_resized, std::memory_order_relaxed);
    market_making_orders.store(strategy_stats.market_making_orders, std::memory_order_relaxed);
    momentum_orders.store(strategy_stats.momentum_orders, std::memory_order_relaxed);
    mean_reversion_orders.store(strategy_stats.mean_reversion_orders, std::memory_order_relaxed);
    imbalance_orders.store(strategy_stats.imbalance_orders, std::memory_order_relaxed);
    stale_rejects.store(risk_stats.stale_rejects, std::memory_order_relaxed);
    position_rejects.store(risk_stats.position_rejects + risk_stats.symbol_position_rejects, std::memory_order_relaxed);
    net_position.store(risk_stats.net_position, std::memory_order_relaxed);
    gateway_new_orders.store(gateway_stats.new_orders, std::memory_order_relaxed);
    gateway_acks.store(gateway_stats.acked, std::memory_order_relaxed);
    gateway_partial_fills.store(gateway_stats.partial_fills, std::memory_order_relaxed);
    gateway_fills.store(gateway_stats.fills, std::memory_order_relaxed);
    gateway_cancels.store(gateway_stats.cancels, std::memory_order_relaxed);
    gateway_rejects.store(gateway_stats.rejects, std::memory_order_relaxed);
    gateway_replaces.store(gateway_stats.replaces, std::memory_order_relaxed);
    gateway_max_queue_position.store(gateway_stats.max_queue_position, std::memory_order_relaxed);
    feed_latency_summary = feed_latency.summary();
    queue_latency_summary = queue_latency.summary();
    strategy_decision_latency_summary = strategy_decision_latency.summary();
    strategy_pipeline_latency_summary = strategy_pipeline_latency.summary();
    order_send_latency_summary = sandbox.orderSendLatency();
    exchange_ack_latency_summary = sandbox.exchangeAckLatency();
    const auto end = Clock::now();
    const auto micros = std::chrono::duration_cast<std::chrono::microseconds>(end - start).count();
    std::ostringstream oss;
    oss << "Consumer processed " << local_processed << " messages, book_updates="
        << local_book_updates << ", feature_updates=" << local_feature_updates
        << ", strategy_orders=" << strategy_stats.generated
        << ", strategy_accepted=" << strategy_stats.accepted
        << ", strategy_rejected=" << strategy_stats.rejected << " in "
        << micros / 1000.0 << " ms";
    if (micros > 0) {
        oss << ", " << (local_processed * 1000000.0 / micros) << " msg/sec";
    }
    oss << "\nLatency (ns)\n  " << formatLatencyTableHeader()
        << "\n  " << formatLatencySummary("feed", feed_latency_summary)
        << "\n  " << formatLatencySummary("queue", queue_latency_summary)
        << "\n  " << formatLatencySummary("decision", strategy_decision_latency_summary)
        << "\n  " << formatLatencySummary("strategy_pipeline", strategy_pipeline_latency_summary)
        << "\n  " << formatLatencySummary("order_send", order_send_latency_summary)
        << "\n  " << formatLatencySummary("exchange_ack", exchange_ack_latency_summary);
    logger.log(oss.str());
}
