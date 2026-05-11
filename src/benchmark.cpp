#include "lock_free_queue.h"
#include "memory_pool.h"
#include "types.h"
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstddef>
#include <iomanip>
#include <iostream>
#include <mutex>
#include <queue>
#include <string>
#include <thread>
#include <vector>

#if __has_include(<boost/lockfree/spsc_queue.hpp>)
#include <boost/lockfree/spsc_queue.hpp>
#define HFT_HAS_BOOST_SPSC 1
#else
#define HFT_HAS_BOOST_SPSC 0
#endif

#if __has_include(<moodycamel/concurrentqueue.h>)
#include <moodycamel/concurrentqueue.h>
#define HFT_HAS_MOODYCAMEL 1
#elif __has_include("concurrentqueue.h")
#include "concurrentqueue.h"
#define HFT_HAS_MOODYCAMEL 1
#else
#define HFT_HAS_MOODYCAMEL 0
#endif

namespace {

constexpr size_t QueueCapacity = 65536;

MarketData make_test_data(uint64_t sequence) {
    MarketData data{};
    data.ts_exchange_ns = sequence;
    data.ts_recv_ns = sequence;
    data.sequence = sequence;
    data.price = 100000000;
    data.quantity = 100;
    data.bid_price = 99990000;
    data.ask_price = 100010000;
    data.bid_quantity = 1000;
    data.ask_quantity = 1000;
    data.event_type = EventType::Trade;
    data.side = Side::Buy;
    data.symbol[0] = 'T';
    data.symbol[1] = 'E';
    data.symbol[2] = 'S';
    data.symbol[3] = 'T';
    data.venue[0] = 'S';
    data.venue[1] = 'I';
    data.venue[2] = 'M';
    return data;
}

struct BenchResult {
    std::string name;
    double ns_per_op = 0.0;
    double ops_per_sec = 0.0;
    double millis = 0.0;
};

BenchResult make_result(const std::string& name, size_t iterations, std::chrono::microseconds duration) {
    const auto micros = duration.count() > 0 ? duration.count() : 1;
    BenchResult result{};
    result.name = name;
    result.millis = micros / 1000.0;
    result.ops_per_sec = iterations * 1000000.0 / micros;
    result.ns_per_op = micros * 1000.0 / iterations;
    return result;
}

void print_result(const BenchResult& result, double baseline_ns = 0.0) {
    std::cout << std::left << std::setw(34) << result.name
              << " ns/op=" << std::right << std::setw(9) << std::fixed << std::setprecision(2) << result.ns_per_op
              << " throughput=" << std::setw(12) << std::setprecision(0) << result.ops_per_sec << " ops/sec"
              << " elapsed=" << std::setw(9) << std::setprecision(3) << result.millis << " ms";
    if (baseline_ns > 0.0) {
        std::cout << " speedup=" << std::setprecision(2) << (baseline_ns / result.ns_per_op) << "x";
    }
    std::cout << "\n";
}

class BoundedMpscQueue {
public:
    explicit BoundedMpscQueue(size_t capacity)
        : mask_(capacity - 1), buffer_(capacity) {
        for (size_t i = 0; i < capacity; ++i) {
            buffer_[i].sequence.store(i, std::memory_order_relaxed);
        }
    }

    bool enqueue(const MarketData& data) {
        Cell* cell = nullptr;
        size_t pos = enqueue_pos_.load(std::memory_order_relaxed);
        for (;;) {
            cell = &buffer_[pos & mask_];
            const size_t seq = cell->sequence.load(std::memory_order_acquire);
            const intptr_t diff = static_cast<intptr_t>(seq) - static_cast<intptr_t>(pos);
            if (diff == 0) {
                if (enqueue_pos_.compare_exchange_weak(pos, pos + 1, std::memory_order_relaxed)) {
                    break;
                }
            } else if (diff < 0) {
                return false;
            } else {
                pos = enqueue_pos_.load(std::memory_order_relaxed);
            }
        }

        cell->data = data;
        cell->sequence.store(pos + 1, std::memory_order_release);
        return true;
    }

    bool dequeue(MarketData& data) {
        Cell& cell = buffer_[dequeue_pos_ & mask_];
        const size_t seq = cell.sequence.load(std::memory_order_acquire);
        const intptr_t diff = static_cast<intptr_t>(seq) - static_cast<intptr_t>(dequeue_pos_ + 1);
        if (diff != 0) return false;

        data = cell.data;
        cell.sequence.store(dequeue_pos_ + mask_ + 1, std::memory_order_release);
        ++dequeue_pos_;
        return true;
    }

private:
    struct Cell {
        std::atomic<size_t> sequence{};
        MarketData data{};
    };

    const size_t mask_;
    std::vector<Cell> buffer_;
    alignas(64) std::atomic<size_t> enqueue_pos_{0};
    alignas(64) size_t dequeue_pos_ = 0;
};

} // namespace

struct Benchmark {
    static BenchResult run_mutex_queue(size_t iterations) {
        std::queue<MarketData> queue;
        std::mutex mutex;
        std::atomic<size_t> processed{0};

        auto producer = [&]() {
            for (size_t i = 0; i < iterations; ++i) {
                MarketData data = make_test_data(i + 1);
                std::lock_guard<std::mutex> lock(mutex);
                queue.push(data);
            }
        };

        auto consumer = [&]() {
            while (processed.load(std::memory_order_relaxed) < iterations) {
                MarketData data;
                bool has_data = false;
                {
                    std::lock_guard<std::mutex> lock(mutex);
                    if (!queue.empty()) {
                        data = queue.front();
                        queue.pop();
                        has_data = true;
                    }
                }
                if (has_data) {
                    processed.fetch_add(1, std::memory_order_relaxed);
                } else {
                    std::this_thread::yield();
                }
            }
        };

        const auto start = std::chrono::high_resolution_clock::now();
        std::thread prod(producer);
        std::thread cons(consumer);
        prod.join();
        cons.join();
        const auto end = std::chrono::high_resolution_clock::now();
        const BenchResult result = make_result("Mutex Queue", iterations, std::chrono::duration_cast<std::chrono::microseconds>(end - start));
        print_result(result);
        return result;
    }

    static BenchResult run_current_spsc_queue(size_t iterations, double baseline_ns) {
        MemoryPool pool(QueueCapacity);
        LockFreeQueue queue(QueueCapacity, pool);
        std::atomic<size_t> processed{0};

        auto producer = [&]() {
            for (size_t i = 0; i < iterations; ++i) {
                MarketData data = make_test_data(i + 1);
                while (!queue.push(data)) {
                    std::this_thread::yield();
                }
            }
        };

        auto consumer = [&]() {
            MarketData data;
            while (processed.load(std::memory_order_relaxed) < iterations) {
                if (queue.pop(data)) {
                    processed.fetch_add(1, std::memory_order_relaxed);
                } else {
                    std::this_thread::yield();
                }
            }
        };

        const auto start = std::chrono::high_resolution_clock::now();
        std::thread prod(producer);
        std::thread cons(consumer);
        prod.join();
        cons.join();
        const auto end = std::chrono::high_resolution_clock::now();
        const BenchResult result = make_result("Current SPSC Ring", iterations, std::chrono::duration_cast<std::chrono::microseconds>(end - start));
        print_result(result, baseline_ns);
        return result;
    }

    static void run_boost_spsc_queue(size_t iterations, double baseline_ns) {
#if HFT_HAS_BOOST_SPSC
        boost::lockfree::spsc_queue<MarketData, boost::lockfree::capacity<QueueCapacity>> queue;
        std::atomic<size_t> processed{0};

        auto producer = [&]() {
            for (size_t i = 0; i < iterations; ++i) {
                MarketData data = make_test_data(i + 1);
                while (!queue.push(data)) {
                    std::this_thread::yield();
                }
            }
        };

        auto consumer = [&]() {
            MarketData data;
            while (processed.load(std::memory_order_relaxed) < iterations) {
                if (queue.pop(data)) {
                    processed.fetch_add(1, std::memory_order_relaxed);
                } else {
                    std::this_thread::yield();
                }
            }
        };

        const auto start = std::chrono::high_resolution_clock::now();
        std::thread prod(producer);
        std::thread cons(consumer);
        prod.join();
        cons.join();
        const auto end = std::chrono::high_resolution_clock::now();
        print_result(make_result("Boost lockfree SPSC", iterations, std::chrono::duration_cast<std::chrono::microseconds>(end - start)), baseline_ns);
#else
        std::cout << "Boost lockfree SPSC: skipped (header not found)\n";
#endif
    }

    static void run_moodycamel_queue(size_t iterations, size_t producer_count, double baseline_ns) {
#if HFT_HAS_MOODYCAMEL
        moodycamel::ConcurrentQueue<MarketData> queue(QueueCapacity);
        std::vector<moodycamel::ProducerToken> tokens;
        tokens.reserve(producer_count);
        for (size_t i = 0; i < producer_count; ++i) {
            tokens.emplace_back(queue);
        }
        moodycamel::ConsumerToken consumer_token(queue);
        std::atomic<size_t> produced{0};
        std::atomic<size_t> processed{0};

        auto producer = [&](size_t producer_index) {
            moodycamel::ProducerToken& token = tokens[producer_index];
            for (;;) {
                const size_t index = produced.fetch_add(1, std::memory_order_relaxed);
                if (index >= iterations) break;
                MarketData data = make_test_data(index + 1);
                while (!queue.enqueue(token, data)) {
                    std::this_thread::yield();
                }
            }
        };

        auto consumer = [&]() {
            MarketData data;
            while (processed.load(std::memory_order_relaxed) < iterations) {
                if (queue.try_dequeue(consumer_token, data)) {
                    processed.fetch_add(1, std::memory_order_relaxed);
                } else {
                    std::this_thread::yield();
                }
            }
        };

        const auto start = std::chrono::high_resolution_clock::now();
        std::vector<std::thread> producers;
        producers.reserve(producer_count);
        for (size_t i = 0; i < producer_count; ++i) {
            producers.emplace_back(producer, i);
        }
        std::thread cons(consumer);
        for (auto& prod : producers) {
            prod.join();
        }
        cons.join();
        const auto end = std::chrono::high_resolution_clock::now();
        print_result(make_result("MoodyCamel MPSC (" + std::to_string(producer_count) + " producers)", iterations,
            std::chrono::duration_cast<std::chrono::microseconds>(end - start)), baseline_ns);
#else
        std::cout << "MoodyCamel ConcurrentQueue: skipped (header not found)\n";
#endif
    }

    static void run_bounded_mpsc_queue(size_t iterations, size_t producer_count, double baseline_ns) {
        BoundedMpscQueue queue(QueueCapacity);
        std::atomic<size_t> produced{0};
        std::atomic<size_t> processed{0};

        auto producer = [&]() {
            for (;;) {
                const size_t index = produced.fetch_add(1, std::memory_order_relaxed);
                if (index >= iterations) break;
                MarketData data = make_test_data(index + 1);
                while (!queue.enqueue(data)) {
                    std::this_thread::yield();
                }
            }
        };

        auto consumer = [&]() {
            MarketData data;
            while (processed.load(std::memory_order_relaxed) < iterations) {
                if (queue.dequeue(data)) {
                    processed.fetch_add(1, std::memory_order_relaxed);
                } else {
                    std::this_thread::yield();
                }
            }
        };

        const auto start = std::chrono::high_resolution_clock::now();
        std::vector<std::thread> producers;
        producers.reserve(producer_count);
        for (size_t i = 0; i < producer_count; ++i) {
            producers.emplace_back(producer);
        }
        std::thread cons(consumer);
        for (auto& prod : producers) {
            prod.join();
        }
        cons.join();
        const auto end = std::chrono::high_resolution_clock::now();
        print_result(make_result("Bounded MPSC Ring (" + std::to_string(producer_count) + " producers)", iterations,
            std::chrono::duration_cast<std::chrono::microseconds>(end - start)), baseline_ns);
    }

    static void run_allocation_benchmark(size_t iterations) {
        auto start = std::chrono::high_resolution_clock::now();
        for (size_t i = 0; i < iterations; ++i) {
            MarketData* data = new MarketData(make_test_data(i + 1));
            delete data;
        }
        auto end = std::chrono::high_resolution_clock::now();
        print_result(make_result("Standard Allocation", iterations, std::chrono::duration_cast<std::chrono::microseconds>(end - start)));

        MemoryPool pool(iterations);
        start = std::chrono::high_resolution_clock::now();
        for (size_t i = 0; i < iterations; ++i) {
            MarketData* data = pool.allocate();
            pool.deallocate(data);
        }
        end = std::chrono::high_resolution_clock::now();
        print_result(make_result("Memory Pool Allocation", iterations, std::chrono::duration_cast<std::chrono::microseconds>(end - start)));
    }
};

int main(int argc, char** argv) {
    const size_t iterations = argc > 1 ? std::strtoull(argv[1], nullptr, 10) : 1'000'000;
    std::cout << "sizeof(MarketData): " << sizeof(MarketData) << " bytes\n";
    std::cout << "iterations=" << iterations << " queue_capacity=" << QueueCapacity
              << " boost_spsc=" << HFT_HAS_BOOST_SPSC
              << " moodycamel=" << HFT_HAS_MOODYCAMEL << "\n";
    const BenchResult mutex = Benchmark::run_mutex_queue(iterations);
    Benchmark::run_current_spsc_queue(iterations, mutex.ns_per_op);
    Benchmark::run_boost_spsc_queue(iterations, mutex.ns_per_op);
    Benchmark::run_moodycamel_queue(iterations, 4, mutex.ns_per_op);
    Benchmark::run_bounded_mpsc_queue(iterations, 4, mutex.ns_per_op);
    Benchmark::run_allocation_benchmark(iterations);
    return 0;
}
