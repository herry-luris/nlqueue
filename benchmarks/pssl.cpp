// Benchmarks for nlqueue::PooledSentinelSpscList.
//
// Measures per-element producer and consumer latency for:
//   - size_t            (trivial T, no heap)
//   - std::string(8)    (SSO, no heap)
//   - std::string(45)   (heap, local free)
//
// Run with `taskset -c 0,1` to pin the two threads to distinct cores.

#include "pssl.hpp"
#include "bench_help.hpp"

#include <cstddef>
#include <string>
#include <thread>
#include <vector>

namespace {

void run_int_bench() {
    constexpr std::size_t N = 10'000'000;
    nlqueue::PooledSentinelSpscList<size_t> q{};

    std::uint64_t producer_ns = 0;
    std::thread producer{[&] {
        nlbench::Timer t;
        t.start();
        for (std::size_t i = 0; i < N; ++i) {
            q.emplace(i);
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

    nlbench::print_header("pssl<size_t>");
    nlbench::print_result("producer", producer_ns, N);
    nlbench::print_result("consumer", consumer_ns, N);
}

void run_string_bench(const char* label, std::size_t len) {
    constexpr std::size_t N = 1'000'000;
    nlqueue::PooledSentinelSpscList<std::string> q{};

    // Payloads are built on the main (consumer) thread; the producer only
    // moves them into the queue. Each std::string's character buffer is
    // therefore allocated and freed on the same thread.
    std::vector<std::string> payloads(N, std::string(len, 'a'));

    std::uint64_t producer_ns = 0;
    std::thread producer{[&] {
        nlbench::Timer t;
        t.start();
        for (std::size_t i = 0; i < N; ++i) {
            q.emplace(std::move(payloads[i]));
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

void run_warmup() {
    nlqueue::PooledSentinelSpscList<size_t> q{};
    for (std::size_t i = 0; i < 100'000; ++i) {
        q.emplace(i);
        q.try_pop();
    }
}

} // namespace

int main() {
    run_warmup();

    run_int_bench();
    run_string_bench("pssl<std::string(8)>", 8);
    run_string_bench("pssl<std::string(45)>", 45);

    nlbench::print_note();
    return 0;
}
