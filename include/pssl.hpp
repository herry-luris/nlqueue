#pragma once

#include <utility>
#include <optional>
#include <atomic>

namespace nlqueue {
/**
 * @brief Pooled Sentinel SPSC List (PSSL).
 *
 * Unbounded, lock-free SPSC linked-list queue with steady-state zero Node
 * allocation. Nodes recycle through a role-reversed bounded SPSC ring buffer.
 *
 * Must-know constraints:
 *   - Strictly SPSC. One producer thread calls emplace(), one consumer
 *     thread calls try_pop(). Not safe for multiple producers/consumers.
 *   - Unbounded in-flight size. Capacity bounds only the idle-node pool,
 *     not the queue length. Backpressure is the caller's responsibility.
 *   - Destroy only after both producer and consumer have stopped.
 *   - Sweet spot: small trivial T (~13-14 ns/element for size_t).
 *
 * Non-trivial T (std::string, std::vector, ...): the queue recycles only
 * Node, not T's internal buffers. Allocate and free T on the SAME thread,
 * otherwise glibc cross-thread free makes it ~10x slower. See docs/pssl.md.
 *
 * @tparam T         Element type. Small trivial types preferred.
 * @tparam Capacity  Idle-node pool size, power of two. Not a queue length
 *                   limit.
 */
template <typename T, size_t Capacity = 1024> class PooledSentinelSpscList {
    static_assert((Capacity & (Capacity - 1)) == 0, "Capacity must be pow of two");
    struct Node {
        std::atomic<Node *> next{nullptr};
        alignas(T) std::byte data[sizeof(T)];
    };

    class NodeBuffers {
      public:
        bool try_push(Node *node) noexcept {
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
        Node *try_pop() noexcept {
            if (cur_head == cache_tail) {
                cache_tail = tail_.load(std::memory_order_acquire);
                if (cache_tail == cur_head) {
                    return nullptr;
                }
            }
            Node *res = buffer_[cur_head & (Capacity - 1)];
            buffer_[cur_head & (Capacity - 1)] = nullptr;
            cur_head += 1;
            head_.store(cur_head, std::memory_order_release);
            return res;
        }
        ~NodeBuffers() {
            size_t head = head_.load(std::memory_order_acquire);
            size_t tail = tail_.load(std::memory_order_acquire);
            while (head < tail) {
                Node *node = buffer_[head & (Capacity - 1)];
                if (node) {
                    delete node;
                }
                head++;
            }
        }

      private:
        Node *buffer_[Capacity]{};
        alignas(64) std::atomic_size_t head_{0};
        size_t cur_head{0}; // only allow in pop
        size_t cache_tail{0};
        alignas(64) std::atomic_size_t tail_{0};
        size_t cur_tail{0}; // only allow in push
        size_t cache_head{0};
    };

  public:
    explicit PooledSentinelSpscList() {
        Node *sentinel = new Node{};
        head_ = sentinel;
        tail_ = sentinel;
    }
    ~PooledSentinelSpscList() {
        Node *node = head_->next.load(std::memory_order_acquire);
        while (node) {
            reinterpret_cast<T *>(head_->data)->~T();
            delete head_;
            head_ = node;
            node = head_->next.load(std::memory_order_acquire);
        }
        delete head_;
    }
    PooledSentinelSpscList(const PooledSentinelSpscList &) = delete;
    PooledSentinelSpscList(PooledSentinelSpscList &&) = delete;
    PooledSentinelSpscList &operator=(const PooledSentinelSpscList &) = delete;
    PooledSentinelSpscList &operator=(PooledSentinelSpscList &&) = delete;

    /**
     * @brief Construct a T in place from the producer thread.
     *
     * Throws if T's constructor throws; the queue stays consistent (the
     * reserved Node is recycled or deleted, tail_ is not advanced).
     * Not a "try_" API: no success flag is returned.
     */
    template <typename... Args> void emplace(Args &&...args) {
        Node *node = buffer_.try_pop();
        if (!node) {
            node = new Node{};

        } else {
            // reset node pointer take out from buffer_;
            node->next.store(nullptr, std::memory_order_relaxed);
            new_count_++;
        }
        try {
            ::new (static_cast<void *>(tail_->data)) T{std::forward<Args>(args)...};
        } catch (...) {
            if (!buffer_.try_push(node)) {
                delete node;
            }
            throw;
        }
        tail_->next.store(node, std::memory_order_release);
        tail_ = node;
    }

    /**
     * @brief Pop the front element from the consumer thread.
     *
     * Returns std::nullopt if the queue is empty. The returned optional owns
     * the element; its destructor runs on the consumer thread. For
     * non-trivial T, that is where T's internal buffers (if any) are freed —
     * see the class-level note on same-thread allocate/free.
     */
    std::optional<T> try_pop() noexcept {
        Node *next = head_->next.load(std::memory_order_acquire);
        if (next == nullptr) {
            return std::nullopt;
        }
        T res = std::move(*reinterpret_cast<T *>(head_->data));
        reinterpret_cast<T *>(head_->data)->~T();

        if (!buffer_.try_push(head_)) {
            delete head_;
            delete_count_++;
        }
        head_ = next;
        return res;
    }

    size_t delete_count() const noexcept { return delete_count_; }
    size_t new_count() const noexcept { return new_count_; }

  private:
    Node *head_{nullptr};
    Node *tail_{nullptr};
    NodeBuffers buffer_{};
    size_t delete_count_{0};
    size_t new_count_{0};
};

}; // namespace nlqueue
