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
 * Lock-free, fixed capacity `N`. Each side caches the peer's index, so in
 * steady state `head_`/`tail_` are rarely read across cores.
 *
 * Constraints:
 *   - Strictly SPSC: one producer, one consumer, no exceptions.
 *   - `N` must be a power of two; `T` must be nothrow move constructible.
 *   - Bounded: full pushes return false; caller retries or backs off.
 *
 * Element lifetime: raw storage, `construct_at`/`destroy_at`. `T` need not
 * be default constructible.
 */
template <typename T, size_t N> class LamportQueue {
    static_assert(N != 0 && (N & (N - 1)) == 0, "the N must be pow of 2 and not be 0");
    static_assert(std::is_nothrow_move_constructible_v<T>,
                  "SPSC requires nothrow move constructible T");

  public:
    /// @brief 	Allocates raw storage; no `T` constructed.
    LamportQueue() { datas_ = static_cast<T*>(::operator new(sizeof(T) * N)); }

    /// @brief 	Destroys remaining elements in `[head_, tail_)`, frees storage.
    /// @note 	Call only after both threads have stopped.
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

    /// @brief 	Construct an element (producer only).
    /// @return true on success; false if full.
    /// @note 	If `T`'s ctor throws, indices are unchanged; queue stays consistent.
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

    /// @brief 	Pop one element (consumer only).
    /// @return The element; `nullopt` if empty.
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

    /// @brief 	Move-push a batch (producer only).
    /// @param 	datas Input elements; moved-from on success.
    /// @return false if `datas.size() == 0 || > N`, or not enough space.
    ///         On failure nothing is written.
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

    /// @brief 	Pop exactly `n` elements (consumer only).
    /// @param 	n Requested count.
    /// @return A vector of `n` elements; empty if `n == 0 || n > N`, or
    ///         fewer than `n` elements are visible.
    /// @note 	All-or-nothing.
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

    /// @brief 	Drain everything visible through cached `tail_`.
    /// @return Drained elements; empty if nothing visible.
    /// @note 	Non-blocking; stops at the producer's published boundary.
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

    /// @brief 	Snapshot. Stale immediately under concurrency.
    [[nodiscard]] auto is_empty() const noexcept -> bool { return size() <= 0; }

    /// @brief 	Snapshot. Stale immediately under concurrency.
    [[nodiscard]] auto is_full() const noexcept -> bool { return size() >= N; }

    /// @brief 	Snapshot; may be negative transiently. Stale immediately.
    [[nodiscard]] auto size() const noexcept -> intptr_t {
        return static_cast<intptr_t>(tail_.load(std::memory_order_acquire)) -
               static_cast<intptr_t>(head_.load(std::memory_order_acquire));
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
