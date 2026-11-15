#pragma once

#include <type_traits>
#include <utility>
#include <optional>
#include <atomic>

namespace nlqueue {
/**
 * @brief Pooled Sentinel SPSC List (PSSL).
 *
 * Unbounded, lock-free SPSC linked-list queue with steady-state zero Node
 * allocation. Nodes recycle through a role-reversed bounded SPSC ring.
 *
 * Constraints:
 *   - Strictly SPSC: one producer, one consumer, no exceptions.
 *   - Unbounded in-flight size; `Capacity` bounds only the idle pool.
 *   - Destroy only after both threads have stopped.
 *   - Best for small trivial `T`; non-trivial `T` must allocate/free on
 *     the same thread (glibc cross-thread free is slow).
 */
template <typename T, size_t Capacity = 1024> class PooledSentinelSpscList {
    static_assert((Capacity & (Capacity - 1)) == 0, "Capacity must be pow of two");
    static_assert(std::is_nothrow_move_assignable_v<T> && std::is_nothrow_move_constructible_v<T>);
    struct Node {
        std::atomic<Node*> next{nullptr};
        alignas(T) std::byte data[sizeof(T)];
    };

    /// @brief 	Role-reversed SPSC ring: consumer returns Nodes, producer takes.
    class NodeBuffers {
      public:
        /// @brief 	Return a Node to the pool (consumer side).
        /// @return false if pool full; caller must delete the Node.
        bool try_push(Node* node) noexcept {
            if (cur_tail - cache_head >= Capacity) {
                cache_head = head_.load(std::memory_order_acquire);
                if (cur_tail - cache_head >= Capacity) {
                    return false;
                }
            }
            buffer_[cur_tail & (Capacity - 1)] = node;
            cur_tail += 1;
            tail_.store(cur_tail, std::memory_order_release);
            return true;
        }
        /// @brief 	Take a Node from the pool (producer side).
        /// @return Node, or nullptr if empty. `next` is not reset here.
        Node* try_pop() noexcept {
            if (cur_head == cache_tail) {
                cache_tail = tail_.load(std::memory_order_acquire);
                if (cache_tail == cur_head) {
                    return nullptr;
                }
            }
            Node* res = buffer_[cur_head & (Capacity - 1)];
            buffer_[cur_head & (Capacity - 1)] = nullptr;
            cur_head += 1;
            head_.store(cur_head, std::memory_order_release);
            return res;
        }
        /// @brief 	Delete Nodes left in the pool. Call after both threads stop.
        ~NodeBuffers() {
            size_t head = head_.load(std::memory_order_acquire);
            size_t tail = tail_.load(std::memory_order_acquire);
            while (head < tail) {
                Node* node = buffer_[head & (Capacity - 1)];
                if (node) {
                    delete node;
                }
                head++;
            }
        }

      private:
        Node* buffer_[Capacity]{};
        alignas(64) std::atomic_size_t head_{0};
        size_t cur_head{0}; // only allow in pop
        size_t cache_tail{0};
        alignas(64) std::atomic_size_t tail_{0};
        size_t cur_tail{0}; // only allow in push
        size_t cache_head{0};
    };

  public:
    /// @brief 	Allocates the sentinel; `head_ == tail_ == sentinel`.
    /// @note 	Sentinel's `data` is intentionally left unconstructed.
    explicit PooledSentinelSpscList() {
        Node* sentinel = new Node{};
        head_ = sentinel;
        tail_ = sentinel;
    }

    /// @brief 	Destroys remaining `T`s, all Nodes, and the sentinel.
    /// @note 	Invariant: `tail_->data` is never constructed; the loop stops
    ///       	at `head_ == tail_` and skips its `data` on purpose.
    ~PooledSentinelSpscList() {
        Node* node = head_->next.load(std::memory_order_acquire);
        while (node) {
            reinterpret_cast<T*>(head_->data)->~T();
            delete head_;
            head_ = node;
            node = head_->next.load(std::memory_order_acquire);
        }
        delete head_;
    }
    PooledSentinelSpscList(const PooledSentinelSpscList&) = delete;
    PooledSentinelSpscList(PooledSentinelSpscList&&) = delete;
    PooledSentinelSpscList& operator=(const PooledSentinelSpscList&) = delete;
    PooledSentinelSpscList& operator=(PooledSentinelSpscList&&) = delete;

    /// @brief 	Construct a `T` in place (producer only).
    /// @note 	Not a "try_" API: unbounded, so only failure is an exception.
    /// @note 	On exception the reserved Node is recycled/deleted and `tail_`
    ///       	is not advanced.
    template <typename... Args> void emplace(Args&&... args) {
        Node* node = buffer_.try_pop();
        if (!node) {
            node = new Node{};
        } else {
            // reset node pointer take out from buffer_;
            node->next.store(nullptr, std::memory_order_relaxed);
        }
        try {
            ::new (static_cast<void*>(tail_->data)) T{std::forward<Args>(args)...};
        } catch (...) {
            if (!buffer_.try_push(node)) {
                delete node;
            }
            throw;
        }
        tail_->next.store(node, std::memory_order_release);
        tail_ = node;
    }

    /// @brief 	Pop front element (consumer only).
    /// @return The element; `nullopt` if empty.
    /// @note 	Returned optional owns the element; `~T` runs on consumer.
    std::optional<T> try_pop() noexcept {
        Node* next = head_->next.load(std::memory_order_acquire);
        if (next == nullptr) {
            return std::nullopt;
        }
        T res = std::move(*reinterpret_cast<T*>(head_->data));
        reinterpret_cast<T*>(head_->data)->~T();

        if (!buffer_.try_push(head_)) {
            delete head_;
        }
        head_ = next;
        return res;
    }

  private:
    Node* head_{nullptr};
    Node* tail_{nullptr};
    NodeBuffers buffer_{};
};

}; // namespace nlqueue
