#include "market_data.h"
#include "logger.h"
#include <cstring>
#include <iomanip>
#include <iostream>
#include <string>

namespace {

ReplayMode parseMode(const std::string& value) {
    if (value == "realtime") return ReplayMode::Realtime;
    if (value == "fixed") return ReplayMode::FixedRate;
    return ReplayMode::MaxSpeed;
}

void printUsage(const char* program) {
    std::cout << "Usage: " << program
              << " [path=data/mock_market_data.csv] [mode=max|fixed|realtime] [fixed_rate_per_sec] [verbose]\n";
}

void printCounter(const char* name, uint64_t value) {
    std::cout << "  " << std::left << std::setw(28) << name << value << "\n";
}

void printSignedCounter(const char* name, int64_t value) {
    std::cout << "  " << std::left << std::setw(28) << name << value << "\n";
}

void printLatency(const char* name, const LatencySummary& summary) {
    std::cout << "  " << std::left << std::setw(28) << name
              << "count=" << summary.count
              << " min=" << summary.min_ns
              << " mean=" << summary.mean_ns
              << " p50=" << summary.p50_ns
              << " p95=" << summary.p95_ns
              << " p99=" << summary.p99_ns
              << " p999=" << summary.p999_ns
              << " max=" << summary.max_ns << "\n";
}

} // namespace

int main(int argc, char** argv) {
    if (argc > 1 && (std::strcmp(argv[1], "--help") == 0 || std::strcmp(argv[1], "-h") == 0)) {
        printUsage(argv[0]);
        return 0;
    }

    ReplayConfig config{};
    if (argc > 1) config.path = argv[1];
    if (argc > 2) config.mode = parseMode(argv[2]);
    if (argc > 3) config.fixed_rate_per_sec = std::stoull(argv[3]);
    if (argc > 4 && std::strcmp(argv[4], "verbose") == 0) config.verbose = true;

    std::cout << "Starting market data replay\n";
    MarketDataParser parser(config);
    parser.start();
    parser.wait();
    Logger::getInstance().flush();

    const ReplayStats stats = parser.stats();
    std::cout << "\nReplay complete\n\n";

    std::cout << "Replay Health\n";
    printCounter("parsed", stats.parsed);
    printCounter("pushed", stats.pushed);
    printCounter("processed", stats.processed);
    printCounter("parse_errors", stats.parse_errors);
    printCounter("sequence_gaps", stats.sequence_gaps);
    printCounter("duplicates", stats.duplicates);
    printCounter("out_of_order", stats.out_of_order);
    printCounter("queue_full_retries", stats.queue_full_retries);
    printCounter("book_updates", stats.book_updates);
    printCounter("feature_updates", stats.feature_updates);

    std::cout << "\nStrategy / Risk\n";
    printCounter("strategy_orders", stats.strategy_orders);
    printCounter("strategy_accepted", stats.strategy_accepted);
    printCounter("strategy_rejected", stats.strategy_rejected);
    printCounter("pre_risk_skipped", stats.strategy_pre_risk_skipped);
    printCounter("pre_risk_resized", stats.strategy_pre_risk_resized);
    printCounter("market_making_orders", stats.market_making_orders);
    printCounter("momentum_orders", stats.momentum_orders);
    printCounter("mean_reversion_orders", stats.mean_reversion_orders);
    printCounter("imbalance_orders", stats.imbalance_orders);
    printCounter("stale_rejects", stats.stale_rejects);
    printCounter("position_rejects", stats.position_rejects);
    printSignedCounter("net_position", stats.net_position);

    std::cout << "\nGateway\n";
    printCounter("new", stats.gateway_new_orders);
    printCounter("ack", stats.gateway_acks);
    printCounter("partial_fill", stats.gateway_partial_fills);
    printCounter("fill", stats.gateway_fills);
    printCounter("cancel", stats.gateway_cancels);
    printCounter("reject", stats.gateway_rejects);
    printCounter("replace", stats.gateway_replaces);
    printCounter("max_queue_position", stats.gateway_max_queue_position);

    std::cout << "\nLatency (ns)\n";
    printLatency("feed", stats.feed_latency);
    printLatency("queue", stats.queue_latency);
    printLatency("decision", stats.strategy_decision_latency);
    printLatency("strategy_pipeline", stats.strategy_pipeline_latency);
    printLatency("order_send", stats.order_send_latency);
    printLatency("exchange_ack", stats.exchange_ack_latency);
    return 0;
}
