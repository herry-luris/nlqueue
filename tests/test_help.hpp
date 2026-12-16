#pragma once

#include <atomic>
#include <chrono>
#include <iostream>

struct Timer {
  public:
    Timer() = default;

    void start() noexcept { now_ = std::chrono::steady_clock::now(); }

    size_t stop() const noexcept {
        return static_cast<size_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(
                std::chrono::steady_clock::now() - now_)
                .count());
    }

  private:
    std::chrono::steady_clock::time_point now_{std::chrono::steady_clock::now()};
};

inline std::atomic_size_t success = 0;
inline std::atomic_size_t fail = 0;

/// Records a single boolean assertion. Counts pass/fail; on failure prints
/// file:line and the condition text.
#define ASSERT(cond)                                                                               \
    do {                                                                                           \
        if (cond) {                                                                                \
            success.fetch_add(1, std::memory_order_relaxed);                                       \
        } else {                                                                                   \
            fail.fetch_add(1, std::memory_order_relaxed);                                          \
            std::cerr << "{" << __FILE__ << ":" << __LINE__ << "} ASSERT FAIL\n"                   \
                      << "  condition: " << #cond << "\n";                                         \
        }                                                                                          \
    } while (0)

/// Records a value comparison. Both sides are evaluated once. On failure
/// prints file:line, current value, and desired value.
#define ASSERT_EQUAL(value, desired)                                                               \
    do {                                                                                           \
        const auto& _val_ = (value);                                                               \
        const auto& _exp_ = (desired);                                                             \
        if (_val_ == _exp_) {                                                                      \
            success.fetch_add(1, std::memory_order_relaxed);                                       \
        } else {                                                                                   \
            fail.fetch_add(1, std::memory_order_relaxed);                                          \
            std::cerr << "{" << __FILE__ << ":" << __LINE__ << "} ASSERT_EQUAL FAIL\n"             \
                      << "  current: " << _val_ << "\n"                                            \
                      << "  desired: " << _exp_ << "\n";                                           \
        }                                                                                          \
    } while (0)

/// Runs a test function, prints its name and elapsed time in milliseconds.
#define TEST(func, ...)                                                                            \
    do {                                                                                           \
        std::cout << "[" #func " START]...\n";                                                     \
        Timer _timer_{};                                                                           \
        _timer_.start();                                                                           \
        func(__VA_ARGS__);                                                                         \
        const size_t _delta_ = _timer_.stop();                                                     \
        std::cout << "[" #func " END] " << (_delta_ / 1e6) << " ms\n";                             \
    } while (0)

/// Prints the final summary and returns an exit code suitable for `main`.
inline int report() noexcept {
    if (fail.load() == 0) {
        std::cout << "ALL TESTS PASSED, assertions: " << success.load() << "\n";
        return 0;
    }
    std::cout << "PASS: " << success.load() << ", FAIL: " << fail.load() << "\n";
    return 1;
}
