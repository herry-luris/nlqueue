// Tests for nlqueue::PooledSentinelSpscList (unbounded SPSC linked list).
// Covers: emplace/try_pop, FIFO order, empty queue, node reuse,
//         SPSC concurrency for trivial and non-trivial T.

#include "pssl.hpp"
#include "test_help.hpp"

#include <string>
#include <thread>
#include <vector>

// Basic: emplace N, pop N, check FIFO order, then verify empty.
static void test_basic_int() {
    nlqueue::PooledSentinelSpscList<size_t> q{};

    ASSERT(!q.try_pop().has_value());

    for (size_t i = 0; i < 1000; ++i) {
        q.emplace(i);
    }
    for (size_t i = 0; i < 1000; ++i) {
        auto v = q.try_pop();
        ASSERT(v.has_value());
        ASSERT(*v == i);
    }
    ASSERT(!q.try_pop().has_value());
}

// Node pool reuse: push/pop many rounds. If pool logic were broken,
// we would see corrupted values or crashes under ASan.
static void test_node_reuse() {
    nlqueue::PooledSentinelSpscList<size_t> q{};
    for (size_t round = 0; round < 100; ++round) {
        for (size_t i = 0; i < 2000; ++i) q.emplace(round * 2000 + i);
        for (size_t i = 0; i < 2000; ++i) {
            auto v = q.try_pop();
            ASSERT(v.has_value());
            ASSERT(*v == round * 2000 + i);
        }
    }
    ASSERT(!q.try_pop().has_value());
}

// SPSC with trivial T: strict FIFO ordering must hold.
static void test_spsc_int() {
    constexpr size_t N = 500'000;
    nlqueue::PooledSentinelSpscList<size_t> q{};

    std::thread producer{[&] {
        for (size_t i = 0; i < N; ++i) q.emplace(i);
    }};

    size_t expected = 0;
    size_t consumed = 0;
    while (consumed < N) {
        if (auto v = q.try_pop()) {
            ASSERT(*v == expected);
            ++expected;
            ++consumed;
        }
    }
    producer.join();
    ASSERT(consumed == N);
    ASSERT(!q.try_pop().has_value());
}

// SPSC with non-trivial T. Payloads are pre-built on the consumer (main)
// thread and moved into the queue, so each std::string's internal buffer
// is allocated and freed on the same thread.
static void test_spsc_string() {
    constexpr size_t N = 100'000;
    nlqueue::PooledSentinelSpscList<std::string> q{};

    std::vector<std::string> payloads(N);
    for (size_t i = 0; i < N; ++i) {
        payloads[i] = "msg-" + std::to_string(i);
    }

    std::thread producer{[&] {
        for (size_t i = 0; i < N; ++i) {
            q.emplace(std::move(payloads[i]));
        }
    }};

    size_t expected = 0;
    size_t consumed = 0;
    while (consumed < N) {
        if (auto v = q.try_pop()) {
            ASSERT(*v == "msg-" + std::to_string(expected));
            ++expected;
            ++consumed;
        }
    }
    producer.join();
    ASSERT(consumed == N);
}

int main() {
    TEST(test_basic_int);
    TEST(test_node_reuse);
    TEST(test_spsc_int);
    TEST(test_spsc_string);
    return report();
}
