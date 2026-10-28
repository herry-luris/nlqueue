// Tests for nlqueue::LamportQueue (bounded SPSC ring buffer).
// Covers: try_emplace / try_pop, is_empty / is_full / size, wrap-around,
//         try_push_bulk / try_pop_bulk, try_pop_till_empty, SPSC concurrency.

#include "lamport.hpp"
#include "test_help.hpp"

#include <span>
#include <thread>
#include <vector>

// Basic round-trip on a 16-slot queue.
static void test_basic() {
    nlqueue::LamportQueue<size_t, 16> q{};

    ASSERT(q.is_empty());
    ASSERT(!q.is_full());
    ASSERT(q.size() == 0);
    ASSERT(!q.try_pop().has_value());

    for (size_t i = 0; i < 16; ++i) {
        ASSERT(q.try_emplace(i));
    }
    ASSERT(q.is_full());
    ASSERT(q.size() == 16);
    // Full queue rejects another push.
    ASSERT(!q.try_emplace(99));

    for (size_t i = 0; i < 16; ++i) {
        auto v = q.try_pop();
        ASSERT(v.has_value());
        ASSERT(*v == i);
    }
    ASSERT(q.is_empty());
    ASSERT(!q.try_pop().has_value());
}

// Wrap-around: the ring must reuse slots correctly after crossing index N.
static void test_wrap_around() {
    nlqueue::LamportQueue<size_t, 8> q{};
    for (size_t round = 0; round < 200; ++round) {
        for (size_t i = 0; i < 8; ++i) {
            ASSERT(q.try_emplace(round * 8 + i));
        }
        for (size_t i = 0; i < 8; ++i) {
            auto v = q.try_pop();
            ASSERT(v.has_value());
            ASSERT(*v == round * 8 + i);
        }
    }
}

// try_push_bulk / try_pop_bulk.
static void test_bulk() {
    nlqueue::LamportQueue<size_t, 16> q{};

    std::vector<size_t> in{1, 2, 3, 4, 5};
    ASSERT(q.try_push_bulk(std::span<size_t>(in)));
    ASSERT(q.size() == 5);

    auto out = q.try_pop_bulk(5);
    ASSERT(out.size() == 5);
    for (size_t i = 0; i < 5; ++i) ASSERT(out[i] == i + 1);
    ASSERT(q.is_empty());

    // Requesting more than available returns empty.
    ASSERT(q.try_pop_bulk(3).empty());

    // Pushing more than N is rejected.
    std::vector<size_t> too_big(32, 0);
    ASSERT(!q.try_push_bulk(std::span<size_t>(too_big)));
}

// try_pop_till_empty drains whatever the local cache sees.
static void test_pop_till_empty() {
    nlqueue::LamportQueue<size_t, 16> q{};
    for (size_t i = 0; i < 10; ++i) ASSERT(q.try_emplace(i));

    auto out = q.try_pop_till_empty();
    ASSERT(out.size() == 10);
    for (size_t i = 0; i < 10; ++i) ASSERT(out[i] == i);
    ASSERT(q.is_empty());

    // Already empty -> empty vector.
    ASSERT(q.try_pop_till_empty().empty());
}

// SPSC concurrency on a small bounded queue. Producer busy-retries on full,
// consumer busy-waits on empty. Strict FIFO ordering must hold.
static void test_spsc_concurrent() {
    constexpr size_t N = 500'000;
    nlqueue::LamportQueue<size_t, 1024> q{};

    std::thread producer{[&] {
        for (size_t i = 0; i < N; ++i) {
            while (!q.try_emplace(i)) {}
        }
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
}

int main() {
    TEST(test_basic);
    TEST(test_wrap_around);
    TEST(test_bulk);
    TEST(test_pop_till_empty);
    TEST(test_spsc_concurrent);
    return report();
}
