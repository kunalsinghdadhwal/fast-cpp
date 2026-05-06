#pragma once

#include <array>
#include <cstdint>
#include <string>

struct LatencySummary {
    uint64_t count = 0;
    uint64_t min_ns = 0;
    uint64_t mean_ns = 0;
    uint64_t p50_ns = 0;
    uint64_t p95_ns = 0;
    uint64_t p99_ns = 0;
    uint64_t p999_ns = 0;
    uint64_t max_ns = 0;
};

class LatencyHistogram {
public:
    void observe(uint64_t ns) {
        const size_t bucket = bucketFor(ns);
        ++buckets_[bucket];
        ++count_;
        sum_ns_ += ns;
        if (count_ == 1 || ns < min_ns_) min_ns_ = ns;
        if (ns > max_ns_) max_ns_ = ns;
    }

    [[nodiscard]] LatencySummary summary() const {
        LatencySummary result{};
        result.count = count_;
        if (count_ == 0) return result;

        result.min_ns = min_ns_;
        result.mean_ns = static_cast<uint64_t>(sum_ns_ / count_);
        result.p50_ns = percentile(500);
        result.p95_ns = percentile(950);
        result.p99_ns = percentile(990);
        result.p999_ns = percentile(999);
        result.max_ns = max_ns_;
        return result;
    }

private:
    static constexpr uint64_t BucketWidthNs = 1000;
    static constexpr size_t BucketCount = 65536;

    static size_t bucketFor(uint64_t ns) {
        const uint64_t bucket = ns / BucketWidthNs;
        return bucket < BucketCount ? static_cast<size_t>(bucket) : BucketCount - 1;
    }

    static uint64_t bucketValue(size_t bucket) {
        return static_cast<uint64_t>(bucket) * BucketWidthNs;
    }

    [[nodiscard]] uint64_t percentile(uint64_t permille) const {
        const uint64_t target = (count_ * permille + 999) / 1000;
        uint64_t seen = 0;
        for (size_t i = 0; i < buckets_.size(); ++i) {
            seen += buckets_[i];
            if (seen >= target) return bucketValue(i);
        }
        return max_ns_;
    }

    std::array<uint64_t, BucketCount> buckets_{};
    uint64_t count_ = 0;
    uint64_t min_ns_ = 0;
    uint64_t max_ns_ = 0;
    long double sum_ns_ = 0.0L;
};

inline std::string formatLatencySummary(const char* name, const LatencySummary& summary) {
    return std::string(name) +
        "{count=" + std::to_string(summary.count) +
        ",min=" + std::to_string(summary.min_ns) +
        ",mean=" + std::to_string(summary.mean_ns) +
        ",p50=" + std::to_string(summary.p50_ns) +
        ",p95=" + std::to_string(summary.p95_ns) +
        ",p99=" + std::to_string(summary.p99_ns) +
        ",p999=" + std::to_string(summary.p999_ns) +
        ",max=" + std::to_string(summary.max_ns) + "}";
}
