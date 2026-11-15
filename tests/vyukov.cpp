// Tests for nlqueue::VyukovMpmc and VyukovMpsc.
// Covers: try_emplace / try_push (both overloads) / try_pop, try_push_bulk /
//         try_pop_bulk, try_pop_till_empty, isEmpty / isFull / size,
//         SPSC and MPMC / MPSC concurrency.

#include "vyukov.hpp"
#include "test_help.hpp"

#include <algorithm>
#include <atomic>
#include <span>
#include <thread>
#include <vector>

// ============================================================================
// VyukovMpmc Tests
// ============================================================================

// Basic round-trip on a 16-slot queue.
static void test_mpmc_basic() {
    nlqueue::VyukovMpmc<size_t, 16> q{};

    ASSERT(q.is_empty());
    ASSERT(!q.is_full());
    ASSERT(q.size() == 0);
    ASSERT(!q.try_pop().has_value());

    for (size_t i = 0; i < 16; ++i) {
        ASSERT(q.try_emplace(i));
    }
    ASSERT(q.is_full());
    ASSERT(q.size() == 16);
    ASSERT(!q.try_emplace(99));

    for (size_t i = 0; i < 16; ++i) {
        auto v = q.try_pop();
        ASSERT(v.has_value());
        ASSERT(*v == i);
    }
    ASSERT(q.is_empty());
    ASSERT(!q.try_pop().has_value());
}

// try_push has both T&& and const T& overloads; both must land elements
// in FIFO order.
static void test_mpmc_push_overloads() {
    nlqueue::VyukovMpmc<size_t, 8> q{};

    size_t a = 1;
    ASSERT(q.try_push(std::move(a))); // T&& overload

    size_t b = 2;
    ASSERT(q.try_push(b)); // const T& overload

    auto v1 = q.try_pop();
    auto v2 = q.try_pop();
    ASSERT(v1.has_value() && *v1 == 1);
    ASSERT(v2.has_value() && *v2 == 2);
}

// try_push_bulk / try_pop_bulk.
static void test_mpmc_bulk() {
    nlqueue::VyukovMpmc<size_t, 16> q{};

    std::vector<size_t> in{1, 2, 3, 4, 5};
    ASSERT(q.try_push_bulk(std::span<size_t>(in)));
    ASSERT(q.size() == 5);

    auto out = q.try_pop_bulk(5);
    ASSERT(out.size() == 5);
    for (size_t i = 0; i < 5; ++i)
        ASSERT(out[i] == i + 1);
    ASSERT(q.is_empty());

    // Requesting more than available returns empty.
    ASSERT(q.try_pop_bulk(3).empty());

    // Pushing more than N is rejected.
    std::vector<size_t> too_big(32, 0);
    ASSERT(!q.try_push_bulk(std::span<size_t>(too_big)));
}

// try_pop_till_empty.
static void test_mpmc_pop_till_empty() {
    nlqueue::VyukovMpmc<size_t, 16> q{};
    for (size_t i = 0; i < 10; ++i)
        ASSERT(q.try_emplace(i));

    auto out = q.try_pop_till_empty();
    ASSERT(out.size() == 10);
    for (size_t i = 0; i < 10; ++i)
        ASSERT(out[i] == i);
    ASSERT(q.is_empty());
}

// SPSC concurrency (exercises the same hot path under single-producer load).
static void test_mpmc_spsc_concurrent() {
    constexpr size_t N = 500'000;
    nlqueue::VyukovMpmc<size_t, 1024> q{};

    std::thread producer{[&] {
        for (size_t i = 0; i < N; ++i) {
            while (!q.try_emplace(i)) {
            }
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

// MPMC concurrency. Each producer writes a unique value range; consumers
// collect into per-thread vectors (no shared state). After joining, all
// values must be present exactly once.
static void test_mpmc_mpmc_concurrent() {
    constexpr size_t NumProducers = 4;
    constexpr size_t NumConsumers = 4;
    constexpr size_t PerProducer = 50'000;
    constexpr size_t Total = NumProducers * PerProducer;

    nlqueue::VyukovMpmc<size_t, 1024> q{};
    std::atomic<size_t> consumed{0};

    std::vector<std::thread> producers;
    for (size_t p = 0; p < NumProducers; ++p) {
        producers.emplace_back([&, p] {
            for (size_t i = 0; i < PerProducer; ++i) {
                const size_t v = p * PerProducer + i;
                while (!q.try_emplace(v)) {
                }
            }
        });
    }

    std::vector<std::vector<size_t>> per_consumer(NumConsumers);
    std::vector<std::thread> consumers;
    for (size_t c = 0; c < NumConsumers; ++c) {
        consumers.emplace_back([&, c] {
            auto& local = per_consumer[c];
            while (consumed.load(std::memory_order_relaxed) < Total) {
                if (auto v = q.try_pop()) {
                    local.push_back(*v);
                    consumed.fetch_add(1, std::memory_order_relaxed);
                }
            }
        });
    }

    for (auto& t : producers)
        t.join();
    for (auto& t : consumers)
        t.join();

    std::vector<size_t> all;
    all.reserve(Total);
    for (auto& local : per_consumer) {
        all.insert(all.end(), local.begin(), local.end());
    }
    ASSERT(all.size() == Total);

    std::sort(all.begin(), all.end());
    for (size_t i = 0; i < Total; ++i) {
        ASSERT(all[i] == i);
    }
}

// ============================================================================
// VyukovMpsc Tests
// ============================================================================

static void test_mpsc_basic() {
    nlqueue::VyukovMpsc<size_t, 16> q{};

    ASSERT(q.is_empty());
    ASSERT(!q.is_full());
    ASSERT(!q.try_pop().has_value());

    for (size_t i = 0; i < 16; ++i) {
        ASSERT(q.try_emplace(i));
    }
    ASSERT(q.is_full());
    ASSERT(!q.try_emplace(99));

    for (size_t i = 0; i < 16; ++i) {
        auto v = q.try_pop();
        ASSERT(v.has_value());
        ASSERT(*v == i);
    }
    ASSERT(q.is_empty());
}

static void test_mpsc_bulk() {
    nlqueue::VyukovMpsc<size_t, 16> q{};

    std::vector<size_t> in{1, 2, 3, 4, 5};
    ASSERT(q.try_push_bulk(std::span<size_t>(in)));

    auto out = q.try_pop_bulk(5);
    ASSERT(out.size() == 5);
    for (size_t i = 0; i < 5; ++i)
        ASSERT(out[i] == i + 1);

    // Requesting more than available returns empty.
    ASSERT(q.try_pop_bulk(3).empty());
}

static void test_mpsc_pop_till_empty() {
    nlqueue::VyukovMpsc<size_t, 16> q{};
    for (size_t i = 0; i < 10; ++i)
        ASSERT(q.try_emplace(i));

    auto out = q.try_pop_till_empty();
    ASSERT(out.size() == 10);
    for (size_t i = 0; i < 10; ++i)
        ASSERT(out[i] == i);
    ASSERT(q.is_empty());
}

// MPSC concurrency. Multiple producers, one consumer.
static void test_mpsc_concurrent() {
    constexpr size_t NumProducers = 4;
    constexpr size_t PerProducer = 50'000;
    constexpr size_t Total = NumProducers * PerProducer;

    nlqueue::VyukovMpsc<size_t, 1024> q{};

    std::vector<std::thread> producers;
    for (size_t p = 0; p < NumProducers; ++p) {
        producers.emplace_back([&, p] {
            for (size_t i = 0; i < PerProducer; ++i) {
                const size_t v = p * PerProducer + i;
                while (!q.try_emplace(v)) {
                }
            }
        });
    }

    std::vector<size_t> all;
    all.reserve(Total);
    size_t consumed = 0;

    // Single consumer (main thread)
    while (consumed < Total) {
        if (auto v = q.try_pop()) {
            all.push_back(*v);
            consumed++;
        }
    }

    for (auto& t : producers)
        t.join();

    ASSERT(all.size() == Total);
    std::sort(all.begin(), all.end());
    for (size_t i = 0; i < Total; ++i) {
        ASSERT(all[i] == i);
    }
}

int main() {
    TEST(test_mpmc_basic);
    TEST(test_mpmc_push_overloads);
    TEST(test_mpmc_bulk);
    TEST(test_mpmc_pop_till_empty);
    TEST(test_mpmc_spsc_concurrent);
    TEST(test_mpmc_mpmc_concurrent);

    TEST(test_mpsc_basic);
    TEST(test_mpsc_bulk);
    TEST(test_mpsc_pop_till_empty);
    TEST(test_mpsc_concurrent);
    return report();
}
