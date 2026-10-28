#pragma once
#ifndef NLQUEUE_SPSC_HPP
#define NLQUEUE_SPSC_HPP

#include <type_traits>
#include <cstddef>
#include <optional>
#include <span>
#include <vector>
#include <atomic>
#include <cassert>

namespace nlqueue {
/**
 * @brief Bounded SPSC ring buffer with cached-index optimization.
 *
 * Single-producer, single-consumer, lock-free, fixed capacity `N`.
 * Each side keeps a private cached copy of the peer's index, so in the
 * balanced steady state `head_` / `tail_` are rarely read across cores.
 *
 * Constraints:
 *   - Strictly SPSC. One thread calls try_emplace / try_push_bulk, one
 *     different thread calls try_pop / try_pop_bulk / try_pop_till_empty.
 *   - `N` must be a power of two.
 *   - `T` must be nothrow move constructible (static_assert).
 *   - Bounded: full pushes return false; caller must retry or back off.
 *
 * Element lifetime: raw storage via `::operator new`, elements placed with
 * `std::construct_at` and destroyed with `std::destroy_at`. `T` does not
 * need a default constructor.
 *
 * @tparam T Element type.
 * @tparam N Capacity, power of two, non-zero.
 */
template <typename T, size_t N> class LamportQueue {
    static_assert(N != 0 && (N & (N - 1)) == 0, "the N must be pow of 2 and not be 0");
    static_assert(std::is_nothrow_move_constructible_v<T>,
                  "SPSC requires nothrow move constructible T");

  public:
    /// Allocates `N * sizeof(T)` raw storage. Does not construct any `T`.
    LamportQueue() { datas_ = static_cast<T*>(::operator new(sizeof(T) * N)); }

    /// Destroys remaining elements in `[head_, tail_)` (if `T` is not
    /// trivially destructible), then releases the raw storage.
    ~LamportQueue() {
        if constexpr (!std::is_trivially_destructible_v<T>) {
            const size_t h = head_.load(std::memory_order_relaxed);
            const size_t t = tail_.load(std::memory_order_relaxed);
            for (size_t i = h; i < t; ++i) {
                std::destroy_at(&datas_[i & (N - 1)]);
            }
        }
        ::operator delete(datas_);
    }
    LamportQueue(LamportQueue&&) = delete;
    LamportQueue(const LamportQueue&) = delete;
    auto operator=(LamportQueue&&) -> LamportQueue& = delete;
    auto operator=(const LamportQueue&) -> LamportQueue& = delete;

    /**
     * @brief Construct an element in the ring from the producer thread.
     *
     * @return true on success; false if the queue is full (based on the
     *         cached `head_`).
     * @note Throws if `T`'s constructor throws. If that happens, neither
     *       `local_tail_` nor `tail_` is advanced, so the queue stays
     *       consistent.
     */
    template <typename... Args> auto try_emplace(Args&&... args) -> bool {
        const size_t t = local_tail_;
        if (t - cache_head_ >= N) {
            cache_head_ = head_.load(std::memory_order_acquire);
            if (t - cache_head_ >= N) {
                return false;
            }
        }
        std::construct_at(&datas_[t & (N - 1)], std::forward<Args>(args)...);
        local_tail_ = t + 1;
        tail_.store(local_tail_, std::memory_order_release);
        return true;
    }

    /**
     * @brief Pop one element from the consumer thread.
     *
     * @return The element on success; `std::nullopt` if the queue is empty
     *         (based on the cached `tail_`).
     * @note The returned `optional` owns the element. Its destructor runs
     *       on the consumer thread.
     */
    auto try_pop() -> std::optional<T> {
        const size_t h = local_head_;
        if (cache_tail_ - h == 0) {
            cache_tail_ = tail_.load(std::memory_order_acquire);
            if (cache_tail_ - h == 0) {
                return std::nullopt;
            }
        }
        T data = std::move(datas_[h & (N - 1)]);
        std::destroy_at(&datas_[h & (N - 1)]);
        local_head_ = h + 1;
        head_.store(local_head_, std::memory_order_release);
        return std::move(data);
    }

    /**
     * @brief Construct `datas.size()` elements in one batch from the
     *        producer thread.
     *
     * @return false if `datas.size() == 0`, `datas.size() > N`, or the
     *         cached space check fails. In all failure cases nothing is
     *         written.
     * @note `tail_` is published once for the whole batch (one release
     *       store instead of `datas.size()`).
     */
    template <typename... Args> auto try_push_bulk(const std::span<T>& datas) -> bool {
        if (datas.size() == 0 || datas.size() > N) {
            return false;
        }
        const size_t t = local_tail_;
        if (t - cache_head_ > N - datas.size()) {
            cache_head_ = head_.load(std::memory_order_acquire);
            if (t - cache_head_ > N - datas.size()) {
                return false;
            }
        }
        for (size_t i = 0; i < datas.size(); ++i) {
            std::construct_at(&datas_[(t + i) & (N - 1)], std::move(datas[i]));
        }
        local_tail_ = t + datas.size();
        tail_.store(local_tail_, std::memory_order_release);
        return true;
    }

    /**
     * @brief Pop up to `n` elements from the consumer thread.
     *
     * @return A freshly allocated `std::vector<T>`. Empty if `n == 0`,
     *         `n > N`, or if fewer than `n` elements are visible through
     *         the cached `tail_`. The vector allocation is part of the
     *         API cost.
     */
    auto try_pop_bulk(size_t n) -> std::vector<T> {
        if (n == 0 || n > N) {
            return {};
        }
        const size_t h = local_head_;
        if (cache_tail_ - h < n) {
            cache_tail_ = tail_.load(std::memory_order_acquire);
            if (cache_tail_ - h < n) {
                return {};
            }
        }
        std::vector<T> datas{};
        datas.reserve(n);
        for (size_t i = 0; i < n; ++i) {
            datas.emplace_back(std::move(datas_[(h + i) & (N - 1)]));
            std::destroy_at(&datas_[(h + i) & (N - 1)]);
        }
        local_head_ = h + n;
        head_.store(local_head_, std::memory_order_release);
        return datas;
    }

    /**
     * @brief Pop every element currently visible through the cached
     *        `tail_`.
     *
     * @return A `std::vector<T>` of the drained elements, or an empty
     *         vector if nothing is visible.
     */
    auto try_pop_till_empty() -> std::vector<T> {
        const size_t h = local_head_;
        size_t left = cache_tail_ - h;
        if (left == 0) {
            cache_tail_ = tail_.load(std::memory_order_acquire);
            left = cache_tail_ - h;
            if (left == 0) {
                return {};
            }
        }
        std::vector<T> datas{};
        datas.reserve(left);
        for (size_t i = 0; i < left; ++i) {
            datas.emplace_back(std::move(datas_[(h + i) & (N - 1)]));
            std::destroy_at(&datas_[(h + i) & (N - 1)]);
        }
        local_head_ = h + left;
        head_.store(cache_tail_, std::memory_order_release);
        return datas;
    }

    /// Snapshot: `tail_ == head_`. Reads both shared indices directly.
    [[nodiscard]] auto is_empty() const noexcept -> bool {
        return tail_.load(std::memory_order_acquire) == head_.load(std::memory_order_acquire);
    }

    /// Snapshot: `tail_ - head_ >= N`. Reads both shared indices directly.
    [[nodiscard]] auto is_full() const noexcept -> bool {
        return tail_.load(std::memory_order_acquire) - head_.load(std::memory_order_acquire) >= N;
    }

    /// Snapshot: `tail_ - head_`. Reads both shared indices directly.
    [[nodiscard]] auto size() const noexcept -> size_t {
        return tail_.load(std::memory_order_acquire) - head_.load(std::memory_order_acquire);
    }

  private:
    alignas(64) std::atomic_size_t head_{0};
    size_t local_head_{};
    size_t cache_tail_{};
    alignas(64) std::atomic_size_t tail_{0};
    size_t local_tail_{};
    size_t cache_head_{};
    T* datas_{};
};

} // namespace nlqueue

#endif
