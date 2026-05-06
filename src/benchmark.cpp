#include "lock_free_queue.h"
#include "memory_pool.h"
#include "types.h"
#include <atomic>
#include <chrono>
#include <cstddef>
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

void print_result(const std::string& name, size_t iterations, std::chrono::microseconds duration) {
    const auto micros = duration.count() > 0 ? duration.count() : 1;
    std::cout << name << ": " << iterations << " items, "
              << micros / 1000.0 << " ms, "
              << (iterations * 1000000.0 / micros) << " items/sec\n";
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
    static void run_mutex_queue(size_t iterations) {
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
        print_result("Mutex Queue", iterations, std::chrono::duration_cast<std::chrono::microseconds>(end - start));
    }

    static void run_current_spsc_queue(size_t iterations) {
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
        print_result("Current SPSC Ring", iterations, std::chrono::duration_cast<std::chrono::microseconds>(end - start));
    }

    static void run_boost_spsc_queue(size_t iterations) {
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
        print_result("Boost lockfree SPSC", iterations, std::chrono::duration_cast<std::chrono::microseconds>(end - start));
#else
        std::cout << "Boost lockfree SPSC: skipped (header not found)\n";
#endif
    }

    static void run_moodycamel_queue(size_t iterations) {
#if HFT_HAS_MOODYCAMEL
        moodycamel::ConcurrentQueue<MarketData> queue(QueueCapacity);
        std::atomic<size_t> processed{0};

        auto producer = [&]() {
            for (size_t i = 0; i < iterations; ++i) {
                MarketData data = make_test_data(i + 1);
                while (!queue.enqueue(data)) {
                    std::this_thread::yield();
                }
            }
        };

        auto consumer = [&]() {
            MarketData data;
            while (processed.load(std::memory_order_relaxed) < iterations) {
                if (queue.try_dequeue(data)) {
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
        print_result("MoodyCamel ConcurrentQueue", iterations, std::chrono::duration_cast<std::chrono::microseconds>(end - start));
#else
        std::cout << "MoodyCamel ConcurrentQueue: skipped (header not found)\n";
#endif
    }

    static void run_bounded_mpsc_queue(size_t iterations, size_t producer_count) {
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
        print_result("Bounded MPSC Ring (" + std::to_string(producer_count) + " producers)", iterations,
            std::chrono::duration_cast<std::chrono::microseconds>(end - start));
    }

    static void run_allocation_benchmark(size_t iterations) {
        auto start = std::chrono::high_resolution_clock::now();
        for (size_t i = 0; i < iterations; ++i) {
            MarketData* data = new MarketData(make_test_data(i + 1));
            delete data;
        }
        auto end = std::chrono::high_resolution_clock::now();
        print_result("Standard Allocation", iterations, std::chrono::duration_cast<std::chrono::microseconds>(end - start));

        MemoryPool pool(iterations);
        start = std::chrono::high_resolution_clock::now();
        for (size_t i = 0; i < iterations; ++i) {
            MarketData* data = pool.allocate();
            pool.deallocate(data);
        }
        end = std::chrono::high_resolution_clock::now();
        print_result("Memory Pool Allocation", iterations, std::chrono::duration_cast<std::chrono::microseconds>(end - start));
    }
};

int main() {
    const size_t iterations = 1'000'000;
    std::cout << "sizeof(MarketData): " << sizeof(MarketData) << " bytes\n";
    Benchmark::run_mutex_queue(iterations);
    Benchmark::run_current_spsc_queue(iterations);
    Benchmark::run_boost_spsc_queue(iterations);
    Benchmark::run_moodycamel_queue(iterations);
    Benchmark::run_bounded_mpsc_queue(iterations, 4);
    Benchmark::run_allocation_benchmark(iterations);
    return 0;
}
