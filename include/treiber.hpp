#pragma once
#include <atomic>
#include <type_traits>
#include <optional>

namespace nlqueue {
// techique to prevent node empty-reference:
// 		EBR(epoch-based reclaimation)
// 		RCU(read-copy-update)
// 		HP(harzed pointer)

template <typename T> class TreiberStack {
  public:
    TreiberStack() = default;
    ~TreiberStack() {
        Node* head = head_.load(std::memory_order_acquire);
        while (head) {
            Node* pre = head;
            head = head->next;
            post_clean(pre);
        }
    }

    template <typename U>
    void push(U&& data)
        requires(std::is_same_v<std::decay_t<U>, T>)
    {
        Node* node = new Node{.data = std::forward<U>(data), .next = nullptr};
        while (true) {
            Node* cur = head_.load(std::memory_order_acquire);
            node->next.store(cur, std::memory_order_relaxed);
            if (head_.compare_exchange_strong(cur, node, std::memory_order_acq_rel)) {
                return;
            }
        }
    }

    auto try_pop() -> std::optional<T> {
        while (true) {
            Node* cur = head_.load(std::memory_order_acquire);
            if (cur == nullptr) {
                return std::nullopt;
            }
            Node* next = cur->next.load(std::memory_order_acquire);
            if (head_.compare_exchange_strong(cur, next, std::memory_order_acq_rel)) {
                std::optional<T> data{};
                try {
                    if constexpr (std::is_move_constructible_v<T>) {
                        data.emplace(std::move(cur->data));
                    } else {
                        data.emplace(cur->data);
                    }
                } catch (...) {
                    post_clean(cur);
                    throw;
                }
                post_clean(cur);
                return data;
            }
        }
    }

  private:
    struct Node {
        T data;
        std::atomic<Node*> next;
    };
    std::atomic<Node*> head_{nullptr};

    void post_clean(Node* node) {}
};

} // namespace nlqueue
