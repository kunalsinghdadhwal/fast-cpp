#include "market_data.h"
#include "logger.h"
#include <cstring>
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
              << " [path=data/mock_market_data.csv] [mode=max|fixed|realtime] [fixed_rate_per_sec]\n";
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

    std::cout << "Starting market data replay\n";
    MarketDataParser parser(config);
    parser.start();
    parser.wait();
    Logger::getInstance().flush();

    const ReplayStats stats = parser.stats();
    std::cout << "Replay complete\n"
              << "parsed=" << stats.parsed
              << " pushed=" << stats.pushed
              << " processed=" << stats.processed
              << " parse_errors=" << stats.parse_errors
              << " gaps=" << stats.sequence_gaps
              << " duplicates=" << stats.duplicates
              << " out_of_order=" << stats.out_of_order
              << " queue_full_retries=" << stats.queue_full_retries
              << " book_updates=" << stats.book_updates
              << " feature_updates=" << stats.feature_updates
              << " strategy_orders=" << stats.strategy_orders
              << " strategy_accepted=" << stats.strategy_accepted
              << " strategy_rejected=" << stats.strategy_rejected
              << " mm_orders=" << stats.market_making_orders
              << " momentum_orders=" << stats.momentum_orders
              << " mean_reversion_orders=" << stats.mean_reversion_orders
              << " imbalance_orders=" << stats.imbalance_orders
              << " stale_rejects=" << stats.stale_rejects
              << " position_rejects=" << stats.position_rejects
              << " net_position=" << stats.net_position
              << "\n";
    return 0;
}
