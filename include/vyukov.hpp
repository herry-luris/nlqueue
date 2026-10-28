#pragma once
#ifndef NLQUEUE_MPMC_HPP
#define NLQUEUE_MPMC_HPP
#include <type_traits>
#include <optional>
#include <vector>
#include <span>
#include <atomic>

#if defined(__x86_64__) || defined(__i386__)
#include <immintrin.h>
#endif

/**
 * @brief Brief CPU relaxation hint used by VyukovMpmc's spin loops.
 *
 * `_mm_pause()` on x86, `yield` on ARM, `std::this_thread::yield()`
 * elsewhere.
 */
inline void cpuRelax() {
#if defined(__x86_64__) || defined(__i386__)
    _mm_pause();
#elif defined(__aarch64__) || defined(__arm__)
    asm volatile("yield" ::: "memory");
#else
    std::this_thread::yield();
#endif
}

namespace nlqueue {

/**
 * @brief Bounded MPMC queue using Vyukov's slot-counter design.
 *
 * Multi-producer, multi-consumer, lock-free, fixed capacity `N`. Each Cell
 * carries a generation counter (`slot`) that tells producer and consumer
 * whether the cell is free, occupied, or already claimed by another thread.
 * Producers and consumers each claim a position with a single CAS on
 * `tail_` / `head_`, then write or read the cell independently.
 *
 * Constraints:
 *   - `N` must be a power of two.
 *   - `T` must be nothrow move constructible AND nothrow move assignable
 *     (static_assert). Both the single-pop path (`T data = std::move(...)`)
 *     and the bulk paths (`cell.data = std::move(...)`) rely on this.
 *   - Bounded: full pushes return false; caller must retry or back off.
 *
 * Element lifetime: each Cell holds a `std::optional<T>`. The destructor
 * calls `delete[] cells_`, which runs `~optional<T>` and therefore `~T` on
 * any still-engaged cell. Remaining elements are destroyed; drain the
 * queue first if you want the destruction to happen at a specific point.
 *
 * Bulk exception safety: `try_push_bulk` claims positions first, then
 * fills cells. If a `T` constructor could throw mid-batch, the queue may
 * be left inconsistent. The nothrow requirements above make that path
 * unreachable.
 *
 * Snapshot APIs: `isEmpty()` / `isFull()` / `size()` read `head_` and
 * `tail_` directly. The result is immediately stale under concurrency.
 * Do not use them for correctness decisions.
 *
 * @tparam T Element type.
 * @tparam N Capacity, power of two, non-zero.
 */
template <typename T, size_t N> class VyukovMpmc {
    static_assert(N != 0 && (N & (N - 1)) == 0, "the N must be pow of 2");
    static_assert(std::is_nothrow_move_constructible_v<T> && std::is_nothrow_move_assignable_v<T>,
                  "the mpmc element type must be movable");
    struct Cell {
        alignas(64) std::atomic_size_t slot;
        std::optional<T> data;
    };

  public:
    /// Allocates `N` Cells and initializes `cells_[i].slot = i`.
    VyukovMpmc() {
        cells_ = new Cell[N];
        for (int i = 0; i < N; ++i) {
            cells_[i].slot.store(i, std::memory_order_relaxed);
            cells_[i].data = std::nullopt;
        }
    }

    /// Frees the cell array. `delete[]` runs `~optional<T>` on every Cell,
    /// so any still-engaged element is destroyed here.
    ~VyukovMpmc() { delete[] cells_; }

    VyukovMpmc(const VyukovMpmc&) = delete;
    auto operator=(const VyukovMpmc&) -> VyukovMpmc& = delete;
    VyukovMpmc(VyukovMpmc&&) = delete;
    auto operator=(VyukovMpmc&&) -> VyukovMpmc& = delete;

    /**
     * @brief Construct an element. Safe to call from any number of producer
     *        threads.
     *
     * @return true on success; false if the queue is full.
     * @note If `T` is nothrow-constructible from `Args...`, the construction
     *       path is branch-free. Otherwise the construction is wrapped in
     *       `try/catch`; on exception, `cell.data` is reset and `slot` is
     *       advanced to `pos + 1` before rethrowing.
     */
    template <typename... Args> auto try_emplace(Args&&... data) -> bool {
        size_t pos = tail_.load(std::memory_order_relaxed);
        while (true) {
            Cell& cell = cells_[pos & (N - 1)];
            size_t slot = cell.slot.load(std::memory_order_acquire);
            intptr_t dif = static_cast<intptr_t>(slot) - static_cast<intptr_t>(pos);
            if (dif == 0) {
                if (tail_.compare_exchange_weak(pos, pos + 1, std::memory_order_relaxed)) {
                    if constexpr (std::is_nothrow_constructible_v<T, Args...>) {
                        cell.data.emplace(std::forward<Args>(data)...);
                    } else {
                        try {
                            cell.data.emplace(std::forward<Args>(data)...);
                        } catch (...) {
                            cell.data.reset();
                            cell.slot.store(pos + 1, std::memory_order_release);
                            throw;
                        }
                    }
                    cell.slot.store(pos + 1, std::memory_order_release);
                    return true;
                }
                cpuRelax();
                continue;
            } else if (dif < 0) {
                return false;
            }
            pos = tail_.load(std::memory_order_relaxed);
        }
    }

    /// @brief Move-push convenience wrapper around `try_emplace`
    auto try_push(T&& data) -> bool { return try_emplace(std::move(data)); }

    /// @brief Copy-push convenience wrapper around `try_emplace`.
    auto try_push(const T& data) -> bool { return try_emplace(data); }

    /**
     * @brief Pop one element. Safe to call from any number of consumer
     *        threads.
     *
     * @return The element on success; `std::nullopt` if the queue is empty.
     * @note The returned `optional` owns the element.
     */
    auto try_pop() -> std::optional<T> {
        size_t pos = head_.load(std::memory_order_relaxed);
        while (true) {
            Cell& cell = cells_[pos & (N - 1)];
            size_t slot = cell.slot.load(std::memory_order_acquire);
            intptr_t dif = static_cast<intptr_t>(slot) - static_cast<intptr_t>(pos + 1);
            if (dif == 0) {
                if (head_.compare_exchange_weak(pos, pos + 1, std::memory_order_relaxed)) {
                    if (!cell.data) {
                        cell.slot.store(pos + N, std::memory_order_release);
                        continue;
                    }
                    T data = std::move(*cell.data);
                    cell.data.reset();
                    cell.slot.store(pos + N, std::memory_order_release);
                    return data;
                }
                cpuRelax();
                continue;
            } else if (dif < 0) {
                return std::nullopt;
            }
            pos = head_.load(std::memory_order_relaxed);
        }
    }

    /**
     * @brief Push `data.size()` elements in one batch.
     *
     * Claims `data.size()` consecutive positions with a single CAS on
     * `tail_`, then writes each cell. `slot` is advanced per cell, so the
     * consumer side remains consistent.
     *
     * @return false if `data.size() == 0`, `data.size() >= N`, or the
     *         claim fails (queue full).
     * @note Exception safety relies on the class-level nothrow
     *       requirements. Do not use with a `T` whose construction can
     *       throw.
     */
    auto try_push_bulk(std::span<T> data) -> bool {
        const size_t len = data.size();
        if (len >= N || len == 0) {
            return false;
        }
        size_t pos = tail_.load(std::memory_order_relaxed);
        while (true) {
            bool ready = true;
            for (size_t i = 0; i < len; ++i) {
                Cell& cell = cells_[(pos + i) & (N - 1)];
                intptr_t dif = static_cast<intptr_t>(cell.slot.load(std::memory_order_acquire)) -
                               static_cast<intptr_t>(pos + i);
                if (dif < 0) {
                    return false;
                } else if (dif > 0) {
                    ready = false;
                    cpuRelax();
                    pos = tail_.load(std::memory_order_relaxed);
                    break;
                }
            }
            if (ready && tail_.compare_exchange_strong(pos, pos + len, std::memory_order_relaxed)) {
                for (size_t i = 0; i < len; ++i) {
                    Cell& cell = cells_[(pos + i) & (N - 1)];
                    cell.data = std::move(data[i]);
                    cell.slot.store(pos + i + 1, std::memory_order_release);
                }
                return true;
            }
        }
    }

    /**
     * @brief Pop up to `len` elements in one batch.
     *
     * Claims `len` consecutive positions with a single CAS on `head_`,
     * then reads each cell.
     *
     * @return A freshly allocated `std::vector<T>`. Empty if `len == 0`,
     *         `len >= N`, or the claim fails (queue empty).
     */
    auto try_pop_bulk(size_t len) -> std::vector<T> {
        if (len >= N || len == 0) {
            return {};
        }
        std::vector<T> bulk{};
        bulk.reserve(len);
        size_t pos = head_.load(std::memory_order_relaxed);
        while (true) {
            bool ready = true;
            for (size_t i = 0; i < len; ++i) {
                Cell& cell = cells_[(pos + i) & (N - 1)];
                intptr_t dif = static_cast<intptr_t>(cell.slot.load(std::memory_order_acquire)) -
                               static_cast<intptr_t>(pos + 1 + i);
                if (dif < 0) {
                    return {};
                } else if (dif > 0) {
                    ready = false;
                    cpuRelax();
                    pos = head_.load(std::memory_order_relaxed);
                    break;
                }
            }

            if (ready && head_.compare_exchange_strong(pos, pos + len, std::memory_order_relaxed)) {
                for (size_t i = 0; i < len; ++i) {
                    Cell& cell = cells_[(pos + i) & (N - 1)];
                    if (!cell.data) [[unlikely]] {
                        cell.slot.store(pos + i + N, std::memory_order_release);
                        continue;
                    }
                    bulk.emplace_back(std::move(*cell.data));
                    cell.data.reset();
                    cell.slot.store(pos + i + N, std::memory_order_release);
                }
                return bulk;
            }
            continue;
        }
    }

    /**
     * @brief Pop every element that is currently readable.
     *
     * Scans forward from the current head until it finds a cell that is
     * not yet readable, then claims the whole prefix with one CAS.
     *
     * @return A `std::vector<T>` of the drained elements, or an empty
     *         vector if nothing is readable.
     */
    auto try_pop_till_empty() -> std::vector<T> {
        std::vector<T> res{};
        while (true) {
            size_t pos = head_.load(std::memory_order_relaxed);
            size_t len{0};
            bool continue_flags = false;
            while (len <= N) {
                const intptr_t dif = static_cast<intptr_t>(cells_[(pos + len) & (N - 1)].slot.load(
                                         std::memory_order_acquire)) -
                                     static_cast<intptr_t>(pos + len + 1);
                if (dif == 0) {
                    len++;
                } else if (dif < 0) {
                    break;
                } else {
                    continue_flags = true;
                    break;
                }
            }
            if (continue_flags) {
                continue;
            }
            if (len == 0 || len > N) {
                return {};
            }
            if (res.capacity() < len) {
                res.reserve(len);
            }
            if (head_.compare_exchange_strong(pos, pos + len, std::memory_order_relaxed)) {
                for (size_t i = 0; i < len; ++i) {
                    Cell& cell = cells_[(pos + i) & (N - 1)];
                    if (!cell.data) [[unlikely]] {
                        cell.slot.store(pos + i + N, std::memory_order_release);
                        continue;
                    }
                    res.emplace_back(std::move(cell.data.value()));
                    cell.data.reset();
                    cell.slot.store(pos + i + N, std::memory_order_release);
                }
                return res;
            }
        }
    }

    /// @brief Snapshot: `size() == 0`. Not a live value under concurrency.
    [[nodiscard]] auto isEmpty() const -> bool { return size() == 0; }

    /// @brief Snapshot: `size() == N`. Not a live value under concurrency.
    [[nodiscard]] auto isFull() const -> bool { return size() == N; }

    /// @brief Snapshot: `tail_ - head_`. Not a live value under concurrency
    [[nodiscard]] auto size() const -> intptr_t {
        return static_cast<intptr_t>(tail_.load(std::memory_order_relaxed)) -
               static_cast<intptr_t>(head_.load(std::memory_order_relaxed));
    }

  private:
    Cell* cells_{};
    alignas(64) std::atomic_size_t head_{0};
    alignas(64) std::atomic_size_t tail_{0};
};
}; // namespace nlqueue
#endif
