#pragma once
#include <cstdint>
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

namespace nlqueue {

namespace details {

/// @brief 	Spin-loop relaxation hint.
/// @note 	x86: `_mm_pause()`. ARM: `yield`. Other: `std::this_thread::yield()`.
inline void cpuRelax() {
#if defined(__x86_64__) || defined(__i386__)
    _mm_pause();
#elif defined(__aarch64__) || defined(__arm__)
    asm volatile("yield");
#else
    std::this_thread::yield();
#endif
}

/**
 * @brief Shared producer side and storage for VyukovMpmc / VyukovMpsc.
 *
 * @note `T` must be nothrow move constructible and assignable.
 * @note Producer side is always MPMC (multi-producer CAS on `tail_`).
 *       Consumer side is provided by the derived class.
 */
template <typename T, size_t N> class VyukovBase {
    static_assert(N >= 2 && (N & (N - 1)) == 0, "the N must be pow of 2");
    static_assert(std::is_nothrow_move_constructible_v<T> && std::is_nothrow_move_assignable_v<T>,
                  "the mpmc element type must be movable");

  protected:
    struct alignas(64) Cell {
        std::atomic_size_t slot;
        std::optional<T> data;
    };

    Cell* cells_{};
    alignas(64) std::atomic_size_t head_{0};
    alignas(64) std::atomic_size_t tail_{0};

  public:
    VyukovBase() {
        cells_ = new Cell[N];
        for (int i = 0; i < N; ++i) {
            cells_[i].slot.store(i, std::memory_order_relaxed);
        }
    }
    ~VyukovBase() { delete[] cells_; }

    /// @brief 	Construct an element in place at the tail.
    /// @param 	data Forwarded to `T`'s constructor.
    /// @return `true` on success; `false` if the queue is full.
    /// @note 	Thread-safe for concurrent producers.
    /// @note 	If `T`'s constructor throws, the cell is released as an empty
    ///       	slot (consumers skip it) and the exception is rethrown.
    template <typename... Args> auto try_emplace(Args&&... data) -> bool {
        while (true) {
            size_t pos = tail_.load(std::memory_order_relaxed);
            Cell& cell = cells_[pos & (N - 1)];
            size_t slot = cell.slot.load(std::memory_order_acquire);
            intptr_t dif = static_cast<intptr_t>(slot) - static_cast<intptr_t>(pos);
            if (dif == 0) {
                if (tail_.compare_exchange_weak(pos, pos + 1, std::memory_order_relaxed)) {
                    try {
                        cell.data.emplace(std::forward<Args>(data)...);
                    } catch (...) {
                        cell.data.reset();
                        cell.slot.store(pos + 1, std::memory_order_release);
                        throw;
                    }
                    cell.slot.store(pos + 1, std::memory_order_release);
                    return true;
                }
            } else if (dif < 0) {
                return false;
            }
            cpuRelax();
        }
    }

    /// @brief	a simplification for `emplace<T>`, accepting move and copy
    template <typename U>
        requires(std::is_same_v<std::decay_t<U>, T>)
    auto try_push(U&& data) -> bool {
        return try_emplace(std::forward<U>(data));
    }

    /// @brief 	Push `data.size()` elements with a single tail claim.
    /// @param 	data Elements to push; `data.size()` must be in `[1, N)`.
    /// @return `true` on success; `false` if `data.size()` is 0 or `>= N`,
    ///         or if fewer than `data.size()` consecutive cells are free.
    /// @note 	Thread-safe for concurrent producers.
    /// 		All-or-nothing: either all elements are pushed or none.
    auto try_push_bulk(std::span<T> data) -> bool {
        const size_t len = data.size();
        if (len >= N || len == 0) {
            return false;
        }
        while (true) {
            size_t pos = tail_.load(std::memory_order_relaxed);
            size_t end = pos;
            for (size_t i = 0; i < len; ++i) {
                Cell& cell = cells_[(pos + i) & (N - 1)];
                intptr_t dif = static_cast<intptr_t>(cell.slot.load(std::memory_order_acquire)) -
                               static_cast<intptr_t>(pos + i);
                if (dif < 0) {
                    return false;
                } else if (dif > 0) {
                    break;
                }
                end++;
            }
            if (end - pos == data.size() &&
                tail_.compare_exchange_strong(pos, pos + len, std::memory_order_relaxed)) {
                for (size_t i = 0; i < len; ++i) {
                    Cell& cell = cells_[(pos + i) & (N - 1)];
                    cell.data = std::move(data[i]);
                    cell.slot.store(pos + i + 1, std::memory_order_release);
                }
                return true;
            }
            cpuRelax();
        }
    }

    /// @brief 	Snapshot: queue appears empty.
    /// @return `true` if `size() <= 0`.
    /// @note 	Snapshot only; stale immediately under concurrency.
    ///       	Do NOT use for correctness decisions.
    auto is_empty() const -> bool { return size() <= 0; }

    /// @brief 	Snapshot: queue appears full.
    /// @return `true` if `size() >= N`.
    /// @note 	Snapshot only; stale immediately under concurrency.
    auto is_full() const -> bool { return size() >= N; }

    /// @brief 	Snapshot: approximate element count.
    /// @return `tail_ - head_`; may be negative transiently under concurrency.
    /// @note 	Snapshot only; stale immediately.
    auto size() const -> intptr_t {
        return static_cast<intptr_t>(tail_.load(std::memory_order_relaxed)) -
               static_cast<intptr_t>(head_.load(std::memory_order_relaxed));
    }
};
}; // namespace details

/**
 * @brief Bounded MPMC queue using Vyukov's slot-counter design.
 *
 * @note `T` must be nothrow move constructible and assignable.
 * @note `N` is capacity; must be a power of two and `>= 2`.
 */
template <typename T, size_t N = 1024> class VyukovMpmc : public details::VyukovBase<T, N> {
  public:
    VyukovMpmc() = default;

    ~VyukovMpmc() = default;

    /// @brief 	Pop one element from the head.
    /// @return The element on success; `std::nullopt` if the queue is empty.
    /// @note 	Thread-safe for concurrent consumers (MPMC).
    /// @note 	Empty slots left by a throwing `try_emplace` are skipped.
    auto try_pop() -> std::optional<T> {
        while (true) {
            size_t pos = this->head_.load(std::memory_order_relaxed);
            auto& cell = this->cells_[pos & (N - 1)];
            size_t slot = cell.slot.load(std::memory_order_acquire);
            intptr_t dif = static_cast<intptr_t>(slot) - static_cast<intptr_t>(pos + 1);
            if (dif == 0) {
                if (this->head_.compare_exchange_weak(pos, pos + 1, std::memory_order_relaxed)) {
                    if (!cell.data) {
                        cell.slot.store(pos + N, std::memory_order_release);
                        continue;
                    }
                    T data = std::move(*cell.data);
                    cell.data.reset();
                    cell.slot.store(pos + N, std::memory_order_release);
                    return data;
                }
            } else if (dif < 0) {
                return std::nullopt;
            }
            details::cpuRelax();
        }
    }

    /// @brief 	Pop up to `len` elements with a single head claim.
    /// @param 	len Requested count; must be in `[1, N)`.
    /// @return A vector of up to `len` elements. Empty if `len` is 0 or
    ///         `>= N`, or if fewer than `len` consecutive cells are readable.
    /// @note 	Thread-safe for concurrent consumers (MPMC).
    /// @note 	Returned size may be `< len` due to empty slots; `head_` still
    ///       	advances by exactly `len`.
    auto try_pop_bulk(size_t len) -> std::vector<T> {
        if (len >= N || len == 0) {
            return {};
        }
        std::vector<T> bulk{};
        bulk.reserve(len);
        while (true) {
            size_t pos = this->head_.load(std::memory_order_relaxed);
            bool ready = true;
            for (size_t i = 0; i < len; ++i) {
                const auto& cell = this->cells_[(pos + i) & (N - 1)];
                intptr_t dif = static_cast<intptr_t>(cell.slot.load(std::memory_order_acquire)) -
                               static_cast<intptr_t>(pos + 1 + i);
                if (dif < 0) {
                    return {};
                } else if (dif > 0) {
                    ready = false;
                    break;
                }
            }
            if (ready &&
                this->head_.compare_exchange_strong(pos, pos + len, std::memory_order_relaxed)) {
                for (size_t i = 0; i < len; ++i) {
                    auto& cell = this->cells_[(pos + i) & (N - 1)];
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
            details::cpuRelax();
        }
    }

    /// @brief 	Drain every currently readable element.
    /// @return All currently readable elements in FIFO order. Empty if the
    ///         queue is empty or the head cell is not yet published.
    /// @note 	Thread-safe for concurrent consumers (MPMC).
    /// @note 	Non-blocking: stops at the first unreadable cell.
    /// @note 	Returned size may be less than the number of cells claimed,
    ///       	because empty slots are skipped.
    auto try_pop_till_empty() -> std::vector<T> {
        std::vector<T> res{};
        while (true) {
            size_t pos = this->head_.load(std::memory_order_relaxed);
            size_t end = pos;
            size_t count = 0;
            bool retry = false;
            while (end - pos < N) {
                const auto& cell = this->cells_[end & (N - 1)];
                const size_t slot = cell.slot.load(std::memory_order_acquire);
                const intptr_t dif = static_cast<intptr_t>(slot) - static_cast<intptr_t>(end + 1);
                if (dif == 0) {
                    if (cell.data.has_value()) {
                        count++;
                    }
                    end++;
                } else if (dif < 0) {
                    break;
                } else {
                    retry = true;
                    break;
                }
            }
            if (end == pos) {
                return {};
            }
            if (!retry) {
                res.reserve(count);
                if (this->head_.compare_exchange_strong(pos, end, std::memory_order_relaxed)) {
                    for (size_t i = pos; i < end; ++i) {
                        auto& cell = this->cells_[i & (N - 1)];
                        if (cell.data) {
                            res.emplace_back(std::move(*cell.data));
                            cell.data.reset();
                        }
                        cell.slot.store(i + N, std::memory_order_release);
                    }
                    return res;
                }
            }
            details::cpuRelax();
        }
    }
};

/**
 * @brief Bounded MPSC queue sharing the same cell layout as VyukovMpmc.
 *
 * @note Producer side is multi-producer; consumer side must be exactly one
 *       thread. Concurrent consumers are NOT supported.
 * @note `T` must be nothrow move constructible and assignable.
 * @note `N` is capacity; must be a power of two and `>= 2`.
 */
template <typename T, size_t N = 1024> class VyukovMpsc : public details::VyukovBase<T, N> {
  public:
    VyukovMpsc() = default;
    ~VyukovMpsc() = default;

    /// @brief 	Pop one element from the head.
    /// @return The element on success; `std::nullopt` if the queue is empty.
    /// @note 	Single-consumer only.
    /// @note 	Empty slots left by a throwing `try_emplace` are skipped.
    auto try_pop() -> std::optional<T> {
        while (true) {
            const size_t cur = this->head_.load(std::memory_order_relaxed);
            auto& cell = this->cells_[cur & (N - 1)];
            intptr_t dif = static_cast<intptr_t>(cell.slot.load(std::memory_order_acquire)) -
                           static_cast<intptr_t>(cur + 1);
            if (dif == 0) {
                this->head_.store(cur + 1, std::memory_order_relaxed);
                if (!cell.data.has_value()) {
                    cell.slot.store(cur + N, std::memory_order_release);
                    continue;
                }
                std::optional<T> data{};
                cell.data.swap(data);
                cell.slot.store(cur + N, std::memory_order_release);
                return data;
            }
            return std::nullopt;
        }
    }

    /// @brief 	Pop exactly `len` cells with a single head advance.
    /// @param 	len Requested count; must be in `[1, N)`.
    /// @return A vector of up to `len` elements. Empty if fewer than `len`
    ///         consecutive cells are readable, or if `len` is 0 or `>= N`.
    /// @note 	Single-consumer only.
    /// @note 	Returned size may be `< len` due to empty slots; `head_` still
    ///       	advances by exactly `len`.
    auto try_pop_bulk(size_t len) -> std::vector<T> {
        if (len >= N || len == 0) {
            return {};
        }
        const size_t pos = this->head_.load(std::memory_order_relaxed);
        size_t end = pos;
        size_t count = 0;
        while (end - pos < len) {
            const auto& cell = this->cells_[end & (N - 1)];
            const size_t slot = cell.slot.load(std::memory_order_acquire);
            if (static_cast<intptr_t>(slot) - static_cast<intptr_t>(end + 1) != 0) {
                break;
            }
            if (cell.data.has_value()) {
                count++;
            }
            end++;
        }

        if (end - pos != len) {
            return {};
        }
        return generate_vec_with_range(count, pos, end);
    }

    /// @brief 	Drain every currently readable element.
    /// @return All currently readable elements in FIFO order. Empty if
    ///         nothing is readable.
    /// @note 	Single-consumer only.
    /// @note 	Non-blocking: stops at the first unreadable cell.
    auto try_pop_till_empty() -> std::vector<T> {
        const size_t pos = this->head_.load(std::memory_order_relaxed);
        size_t end = pos;
        size_t count = 0;
        while (end - pos < N) {
            const auto& cell = this->cells_[end & (N - 1)];
            const size_t slot = cell.slot.load(std::memory_order_acquire);
            const intptr_t dif = static_cast<intptr_t>(slot) - static_cast<intptr_t>(end + 1);
            if (dif != 0) {
                break;
            }
            if (cell.data) {
                count++;
            }
            end++;
        }
        return generate_vec_with_range(count, pos, end);
    }

  private:
    /// @brief 	Consume cells `[beg, end)` and advance `head_` to `end`.
    /// @param 	count Number of engaged cells in `[beg, end)`; used for reserve.
    /// @note 	Caller has already verified every cell in `[beg, end)` is
    ///       	published (slot == i + 1).
    auto generate_vec_with_range(size_t count, size_t beg, size_t end) -> std::vector<T> {
        std::vector<T> vec{};
        vec.reserve(count);
        for (size_t i = beg; i < end; ++i) {
            this->head_.store(i + 1, std::memory_order_relaxed);
            auto& cell = this->cells_[i & (N - 1)];
            if (cell.data) {
                vec.emplace_back(std::move(*cell.data));
                cell.data.reset();
            }
            cell.slot.store(i + N, std::memory_order_release);
        }
        return vec;
    }
};

}; // namespace nlqueue
#endif
