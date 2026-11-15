// Benchmarks for nlqueue::VyukovMpmc and VyukovMpsc.
//
// Measures:
//   - MPMC SPSC size_t            (1 producer, 1 consumer, single push/pop)
//   - MPMC SPSC std::string(8)    (SSO)
//   - MPMC SPSC std::string(45)   (heap)
//   - MPMC SPSC size_t bulk       (try_push_bulk / try_pop_bulk, batch = 32)
//   - MPMC 2P+2C size_t           (aggregate throughput)
//   - MPMC 4P+4C size_t           (aggregate throughput)
//   - MPSC SPSC size_t            (1 producer, 1 consumer, single push/pop)
//   - MPSC SPSC std::string(8)    (SSO)
//   - MPSC SPSC std::string(45)   (heap)
//   - MPSC SPSC size_t bulk       (try_push_bulk / try_pop_bulk, batch = 32)
//   - MPSC 2P+1C size_t           (aggregate throughput)
//   - MPSC 4P+1C size_t           (aggregate throughput)
//
// Run with `taskset` on distinct physical cores for the SPSC/MPSC cases.

#include "vyukov.hpp"
#include "bench_help.hpp"

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <span>
#include <string>
#include <thread>
#include <vector>

namespace {

constexpr std::size_t Capacity = 4096;

// ============================================================================
// VyukovMpmc Benchmarks
// ============================================================================

void run_mpmc_spsc_int_bench() {
    constexpr std::size_t N = 10'000'000;
    nlqueue::VyukovMpmc<size_t, Capacity> q{};

    std::uint64_t producer_ns = 0;
    std::thread producer{[&] {
        nlbench::Timer t;
        t.start();
        for (std::size_t i = 0; i < N; ++i) {
            while (!q.try_emplace(i)) {
            }
        }
        producer_ns = t.stop_ns();
    }};

    nlbench::Timer ct;
    ct.start();
    std::size_t consumed = 0;
    while (consumed < N) {
        if (q.try_pop().has_value()) {
            ++consumed;
        }
    }
    const std::uint64_t consumer_ns = ct.stop_ns();

    producer.join();

    nlbench::print_header("vyukov mpmc<size_t, 4096> SPSC");
    nlbench::print_result("producer", producer_ns, N);
    nlbench::print_result("consumer", consumer_ns, N);
}

void run_mpmc_spsc_string_bench(const char* label, std::size_t len) {
    constexpr std::size_t N = 1'000'000;
    nlqueue::VyukovMpmc<std::string, Capacity> q{};

    std::vector<std::string> payloads(N, std::string(len, 'a'));

    std::uint64_t producer_ns = 0;
    std::thread producer{[&] {
        nlbench::Timer t;
        t.start();
        for (std::size_t i = 0; i < N; ++i) {
            while (!q.try_emplace(std::move(payloads[i]))) {
            }
        }
        producer_ns = t.stop_ns();
    }};

    nlbench::Timer ct;
    ct.start();
    std::size_t consumed = 0;
    while (consumed < N) {
        if (q.try_pop().has_value()) {
            ++consumed;
        }
    }
    const std::uint64_t consumer_ns = ct.stop_ns();

    producer.join();

    nlbench::print_header(label);
    nlbench::print_result("producer", producer_ns, N);
    nlbench::print_result("consumer", consumer_ns, N);
}

void run_mpmc_bulk_spsc_bench(std::size_t batch) {
    constexpr std::size_t N = 10'000'000;
    nlqueue::VyukovMpmc<size_t, Capacity> q{};

    std::uint64_t producer_ns = 0;
    std::thread producer{[&, batch] {
        std::vector<size_t> buf(batch);
        nlbench::Timer t;
        t.start();
        std::size_t produced = 0;
        while (produced < N) {
            const std::size_t todo = std::min(batch, N - produced);
            for (std::size_t i = 0; i < todo; ++i) {
                buf[i] = produced + i;
            }
            while (!q.try_push_bulk(std::span<size_t>(buf.data(), todo))) {
            }
            produced += todo;
        }
        producer_ns = t.stop_ns();
    }};

    nlbench::Timer ct;
    ct.start();
    std::size_t consumed = 0;
    while (consumed < N) {
        const std::size_t want = std::min(batch, N - consumed);
        auto got = q.try_pop_bulk(want);
        if (!got.empty()) {
            consumed += got.size();
        } else if (q.try_pop().has_value()) {
            ++consumed;
        }
    }
    const std::uint64_t consumer_ns = ct.stop_ns();

    producer.join();

    const std::string label =
        "vyukov mpmc<size_t, 4096> bulk SPSC (batch = " + std::to_string(batch) + ")";
    nlbench::print_header(label);
    nlbench::print_result("producer", producer_ns, N);
    nlbench::print_result("consumer", consumer_ns, N);
}

void run_mpmc_bench(std::size_t num_producers, std::size_t num_consumers, std::size_t total) {
    const std::size_t per_producer = total / num_producers;
    const std::size_t total_elements = per_producer * num_producers;

    nlqueue::VyukovMpmc<size_t, Capacity> q{};
    std::atomic<std::size_t> consumed{0};

    std::vector<std::thread> threads;
    threads.reserve(num_producers + num_consumers);

    nlbench::Timer ct;
    ct.start();

    for (std::size_t p = 0; p < num_producers; ++p) {
        threads.emplace_back([&, p] {
            const std::size_t base = p * per_producer;
            for (std::size_t i = 0; i < per_producer; ++i) {
                while (!q.try_emplace(base + i)) {
                }
            }
        });
    }

    for (std::size_t c = 0; c < num_consumers; ++c) {
        threads.emplace_back([&] {
            while (consumed.load(std::memory_order_relaxed) < total_elements) {
                if (q.try_pop().has_value()) {
                    consumed.fetch_add(1, std::memory_order_relaxed);
                }
            }
        });
    }

    for (auto& t : threads)
        t.join();
    const std::uint64_t elapsed = ct.stop_ns();

    const std::string label = "vyukov mpmc<size_t, 4096> " + std::to_string(num_producers) + "P+" +
                              std::to_string(num_consumers) + "C";

    nlbench::print_header(label);
    nlbench::print_result("aggregate", elapsed, total_elements);
}

// ============================================================================
// VyukovMpsc Benchmarks (SPSC & MPSC)
// ============================================================================

void run_mpsc_spsc_int_bench() {
    constexpr std::size_t N = 10'000'000;
    nlqueue::VyukovMpsc<size_t, Capacity> q{};

    std::uint64_t producer_ns = 0;
    std::thread producer{[&] {
        nlbench::Timer t;
        t.start();
        for (std::size_t i = 0; i < N; ++i) {
            while (!q.try_emplace(i)) {
            }
        }
        producer_ns = t.stop_ns();
    }};

    nlbench::Timer ct;
    ct.start();
    std::size_t consumed = 0;
    while (consumed < N) {
        if (q.try_pop().has_value()) {
            ++consumed;
        }
    }
    const std::uint64_t consumer_ns = ct.stop_ns();

    producer.join();

    nlbench::print_header("vyukov mpsc<size_t, 4096> SPSC");
    nlbench::print_result("producer", producer_ns, N);
    nlbench::print_result("consumer", consumer_ns, N);
}

void run_mpsc_spsc_string_bench(const char* label, std::size_t len) {
    constexpr std::size_t N = 1'000'000;
    nlqueue::VyukovMpsc<std::string, Capacity> q{};

    std::vector<std::string> payloads(N, std::string(len, 'a'));

    std::uint64_t producer_ns = 0;
    std::thread producer{[&] {
        nlbench::Timer t;
        t.start();
        for (std::size_t i = 0; i < N; ++i) {
            while (!q.try_emplace(std::move(payloads[i]))) {
            }
        }
        producer_ns = t.stop_ns();
    }};

    nlbench::Timer ct;
    ct.start();
    std::size_t consumed = 0;
    while (consumed < N) {
        if (q.try_pop().has_value()) {
            ++consumed;
        }
    }
    const std::uint64_t consumer_ns = ct.stop_ns();

    producer.join();

    nlbench::print_header(label);
    nlbench::print_result("producer", producer_ns, N);
    nlbench::print_result("consumer", consumer_ns, N);
}

void run_mpsc_bulk_spsc_bench(std::size_t batch) {
    constexpr std::size_t N = 10'000'000;
    nlqueue::VyukovMpsc<size_t, Capacity> q{};

    std::uint64_t producer_ns = 0;
    std::thread producer{[&, batch] {
        std::vector<size_t> buf(batch);
        nlbench::Timer t;
        t.start();
        std::size_t produced = 0;
        while (produced < N) {
            const std::size_t todo = std::min(batch, N - produced);
            for (std::size_t i = 0; i < todo; ++i) {
                buf[i] = produced + i;
            }
            while (!q.try_push_bulk(std::span<size_t>(buf.data(), todo))) {
            }
            produced += todo;
        }
        producer_ns = t.stop_ns();
    }};

    nlbench::Timer ct;
    ct.start();
    std::size_t consumed = 0;
    while (consumed < N) {
        const std::size_t want = std::min(batch, N - consumed);
        auto got = q.try_pop_bulk(want);
        if (!got.empty()) {
            consumed += got.size();
        } else if (q.try_pop().has_value()) {
            ++consumed;
        }
    }
    const std::uint64_t consumer_ns = ct.stop_ns();

    producer.join();

    const std::string label =
        "vyukov mpsc<size_t, 4096> bulk SPSC (batch = " + std::to_string(batch) + ")";
    nlbench::print_header(label);
    nlbench::print_result("producer", producer_ns, N);
    nlbench::print_result("consumer", consumer_ns, N);
}

void run_mpsc_bench(std::size_t num_producers, std::size_t total) {
    const std::size_t per_producer = total / num_producers;
    const std::size_t total_elements = per_producer * num_producers;

    nlqueue::VyukovMpsc<size_t, Capacity> q{};

    std::vector<std::thread> producers;
    producers.reserve(num_producers);

    nlbench::Timer ct;
    ct.start();

    for (std::size_t p = 0; p < num_producers; ++p) {
        producers.emplace_back([&, p] {
            const std::size_t base = p * per_producer;
            for (std::size_t i = 0; i < per_producer; ++i) {
                while (!q.try_emplace(base + i)) {
                }
            }
        });
    }

    // Single consumer (main thread)
    std::size_t consumed = 0;
    while (consumed < total_elements) {
        if (q.try_pop().has_value()) {
            ++consumed;
        }
    }

    for (auto& t : producers)
        t.join();
    const std::uint64_t elapsed = ct.stop_ns();

    const std::string label =
        "vyukov mpsc<size_t, 4096> " + std::to_string(num_producers) + "P+1C";

    nlbench::print_header(label);
    nlbench::print_result("aggregate", elapsed, total_elements);
}

void run_warmup() {
    nlqueue::VyukovMpmc<size_t, Capacity> q{};
    for (std::size_t i = 0; i < 100'000; ++i) {
        while (!q.try_emplace(i)) {
        }
        q.try_pop();
    }
}

} // namespace

int main() {
    run_warmup();

    // MPMC
    run_mpmc_spsc_int_bench();
    run_mpmc_spsc_string_bench("vyukov mpmc<std::string(8), 4096> SPSC", 8);
    run_mpmc_spsc_string_bench("vyukov mpmc<std::string(45), 4096> SPSC", 45);
    run_mpmc_bulk_spsc_bench(8);
    run_mpmc_bulk_spsc_bench(32);
    run_mpmc_bench(2, 2, 2'000'000);
    run_mpmc_bench(4, 4, 4'000'000);

    // MPSC
    run_mpsc_spsc_int_bench();
    run_mpsc_spsc_string_bench("vyukov mpsc<std::string(8), 4096> SPSC", 8);
    run_mpsc_spsc_string_bench("vyukov mpsc<std::string(45), 4096> SPSC", 45);
    run_mpsc_bulk_spsc_bench(8);
    run_mpsc_bulk_spsc_bench(32);
    run_mpsc_bench(2, 2'000'000);
    run_mpsc_bench(4, 4'000'000);

    nlbench::print_note();
    return 0;
}
