// Benchmarks for nlqueue::LamportQueue.
//
// Measures per-element producer and consumer latency for:
//   - size_t            (trivial T, no heap)
//   - std::string(8)    (SSO, no heap)
//   - std::string(45)   (heap, local free)
//   - size_t bulk       (try_push_bulk / try_pop_bulk, batch = 32)
//
// The queue is bounded; the producer busy-retries on full and the consumer
// busy-waits on empty. Run with `taskset -c 0,1` to pin the threads.

#include "lamport.hpp"
#include "bench_help.hpp"

#include <algorithm>
#include <cstddef>
#include <span>
#include <string>
#include <thread>
#include <vector>

namespace {

constexpr std::size_t Capacity = 4096;

void run_int_bench() {
    constexpr std::size_t N = 10'000'000;
    nlqueue::LamportQueue<size_t, Capacity> q{};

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

    if (producer.joinable()) {
        producer.join();
    }

    nlbench::print_header("lamport<size_t, 4096>");
    nlbench::print_result("producer", producer_ns, N);
    nlbench::print_result("consumer", consumer_ns, N);
}

void run_string_bench(const char* label, std::size_t len) {
    constexpr std::size_t N = 1'000'000;
    nlqueue::LamportQueue<std::string, Capacity> q{};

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

    if (producer.joinable())
        producer.join();

    nlbench::print_header(label);
    nlbench::print_result("producer", producer_ns, N);
    nlbench::print_result("consumer", consumer_ns, N);
}

void run_bulk_bench() {
    constexpr std::size_t N = 10'000'000;
    constexpr std::size_t Batch = 32;
    nlqueue::LamportQueue<size_t, Capacity> q{};

    std::uint64_t producer_ns = 0;
    std::thread producer{[&] {
        std::vector<size_t> buf(Batch);
        nlbench::Timer t;
        t.start();
        std::size_t produced = 0;
        while (produced < N) {
            const std::size_t todo = std::min(Batch, N - produced);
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
        const std::size_t want = std::min(Batch, N - consumed);
        auto batch = q.try_pop_bulk(want);
        if (!batch.empty()) {
            consumed += batch.size();
        } else if (q.try_pop().has_value()) {
            ++consumed;
        }
    }
    const std::uint64_t consumer_ns = ct.stop_ns();

    if (producer.joinable()) {
        producer.join();
    }

    nlbench::print_header("lamport<size_t, 4096> bulk (batch = 32)");
    nlbench::print_result("producer", producer_ns, N);
    nlbench::print_result("consumer", consumer_ns, N);
}

void run_warmup() {
    nlqueue::LamportQueue<size_t, Capacity> q{};
    for (std::size_t i = 0; i < 100'000; ++i) {
        while (!q.try_emplace(i)) {
        }
        q.try_pop();
    }
}

} // namespace

int main() {
    run_warmup();

    run_int_bench();
    run_string_bench("lamport<std::string(8), 4096>", 8);
    run_string_bench("lamport<std::string(45), 4096>", 45);
    run_bulk_bench();

    nlbench::print_note();
    return 0;
}
