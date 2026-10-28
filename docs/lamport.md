# LamportQueue

A bounded, single-producer/single-consumer ring buffer with cached-index
optimization.

- Header: `lamport.hpp`
- Namespace: `nlqueue`
- Class: `LamportQueue<T, N>`

---

## Table of Contents

- [Architecture](#architecture)
- [Quick Start](#quick-start)
- [API](#api)
- [Usage Constraints](#usage-constraints)
- [Performance Reference](#performance-reference)
- [Test Environment](#test-environment)

---

## Architecture

### Data layout

```cpp
alignas(64) std::atomic_size_t head_{0};   // shared, written by consumer
size_t local_head_{};                       // consumer-private
size_t cache_tail_{};                       // consumer-private cache of tail_
alignas(64) std::atomic_size_t tail_{0};   // shared, written by producer
size_t local_tail_{};                       // producer-private
size_t cache_head_{};                       // producer-private cache of head_
T* datas_{};                                // raw storage, ::operator new
```

`head_` and `tail_` are each aligned to 64 bytes so that the two sides
never share a cache line. Each side has its own local index plus a cached
copy of the peer's index.

### Cached-index optimization

Without cached indices, every push would read `head_` (written by the
consumer) and every pop would read `tail_` (written by the producer). On
x86 that means a cache-line transfer per operation.

With cached indices:

- Producer's `try_emplace` compares `local_tail_` against `cache_head_`. If
  the difference is below `N`, the operation proceeds **without touching
  `head_`**. Only when the cached value suggests the queue might be full
  does the producer reload `cache_head_ = head_.load(acquire)`.
- Consumer's `try_pop` does the symmetric check against `cache_tail_`.

In the balanced steady state, `head_` and `tail_` are read rarely, so the
cross-core cache-line traffic collapses.

### Memory ordering

| Access | Order |
|---|---|
| `tail_.store(local_tail_, release)` after constructing an element | release, publishes the element |
| `head_.store(local_head_, release)` after destroying an element | release, publishes the freed slot |
| `head_.load(acquire)` when the producer refreshes `cache_head_` | acquire, pairs with consumer's release store |
| `tail_.load(acquire)` when the consumer refreshes `cache_tail_` | acquire, pairs with producer's release store |

### Element lifetime

`datas_` is raw storage allocated with `::operator new(sizeof(T) * N)`.
Elements are placed with `std::construct_at` on push and destroyed with
`std::destroy_at` on pop. This avoids requiring `T` to be default
constructible.

The destructor walks the remaining range `[head_, tail_)` and calls
`std::destroy_at` on each non-trivial element before releasing the storage
with `::operator delete`.

---

## Quick Start

```cpp
#include "lamport.hpp"

nlqueue::LamportQueue<size_t, 4096> q{};

// Producer thread
while (!q.try_emplace(42)) {
    // queue full; retry
}

// Consumer thread
if (auto v = q.try_pop(); v.has_value()) {
    // *v == 42
}
```

Bulk:

```cpp
std::vector<size_t> in{1, 2, 3, 4};
q.try_push_bulk(std::span<size_t>(in));

auto out = q.try_pop_bulk(4);              // std::vector<size_t>
auto rest = q.try_pop_till_empty();        // drains what is visible
```

---

## API

### `template <typename... Args> bool try_emplace(Args&&... args)`

Constructs an element in the ring from the producer thread. Returns
`false` if the queue is full (based on the cached `head_`); returns `true`
on success.

### `std::optional<T> try_pop()`

Pops one element from the consumer thread. Returns `std::nullopt` if the
queue is empty (based on the cached `tail_`).

### `bool try_push_bulk(const std::span<T>& datas)`

Constructs `datas.size()` elements at once. Returns `false` if
`datas.size() == 0`, `datas.size() > N`, or if the cached space check
fails.

### `std::vector<T> try_pop_bulk(size_t n)`

Pops up to `n` elements and returns them in a freshly allocated
`std::vector<T>`. Returns an empty vector if `n == 0`, `n > N`, or if the
cached availability check fails.

### `std::vector<T> try_pop_till_empty()`

Pops every element currently visible through the cached `tail_`, returns
them in a `std::vector<T>`. Returns an empty vector if nothing is visible.

### `bool is_empty() const noexcept`

`tail_.load(acquire) == head_.load(acquire)`. Reads both shared indices
directly (not the caches).

### `bool is_full() const noexcept`

`tail_.load(acquire) - head_.load(acquire) >= N`. Reads both shared
indices directly.

### `size_t size() const noexcept`

`tail_.load(acquire) - head_.load(acquire)`. Reads both shared indices
directly.

### Non-copyable, non-movable.

---

## Usage Constraints

### Single-producer, single-consumer

- Exactly one thread may call `try_emplace` / `try_push_bulk`.
- Exactly one **different** thread may call `try_pop` / `try_pop_bulk` /
  `try_pop_till_empty`.
- `is_empty` / `is_full` / `size` read both shared indices directly. They
  may be called from either thread but the returned value is a snapshot.

### Bounded

The queue holds at most `N` elements. `N` must be a power of two and
non-zero (`static_assert` enforces this).

### `T` requirements

- `std::is_nothrow_move_constructible_v<T>` (enforced by `static_assert`).
  The bulk paths and `try_pop` rely on move construction being `noexcept`.
- No default constructor required (raw storage is used).

### Lifetime

- `datas_` is released with `::operator delete` in the destructor.
- Remaining elements in `[head_, tail_)` are destroyed before release.
- Do not destroy while a producer or consumer is still running.

---

## Performance Reference

All numbers below were measured on the test environment described in the
next section. **The benchmark did not force CPU affinity** — the benchmark
binary prints a reminder to run under `taskset -c 0,1` for meaningful
numbers. The figures below therefore include whatever scheduling the
kernel chose. They are still useful for relative comparison between the
three queues on the same machine.

### SPSC

| `T` | Producer | Consumer |
|---|---|---|
| `size_t` | ~2.77 ns | ~2.78 ns |
| `std::string(8, '-')` | ~30.29 ns | ~30.33 ns |
| `std::string(45, '-')` | ~85.56 ns | ~85.65 ns |

### Bulk

| `T` | Batch | Producer | Consumer |
|---|---|---|---|
| `size_t` | 32 | ~1.84 ns | ~1.84 ns |

### Notes on the numbers

- `size_t` at 2.77 ns is the fast path: single-writer `head_`/`tail_`, no
  CAS, cached indices, elements live in `datas_`.
- The jump from `size_t` to `std::string(8)` is roughly 11×. `std::string`
  moves copy the 32-byte SSO local buffer; `size_t` moves are 8-byte
  copies.
- The jump from `std::string(8)` to `std::string(45)` is roughly 2.8×.
  `std::string(45)` exceeds the libstdc++ SSO limit (15 chars), so each
  popped element destroys a heap buffer. Producer and consumer show
  nearly identical times, which indicates the queue is full in steady
  state and the producer is polling on the same cadence as the consumer.
- Bulk batch = 32 drops `size_t` from 2.77 ns to 1.84 ns, because one
  `tail_.store(release)` publishes 32 elements instead of one.

---

## Test Environment

Same machine as `pssl.md`:

| Component | Value |
|---|---|
| CPU | AMD Ryzen 9 7940H (Zen 4, 8C/16T, up to 5.26 GHz) |
| L1 d-cache | 32 KB per core, 8-way |
| L2 cache | 1 MB per core |
| L3 cache | 16 MB shared |
| OS | Arch Linux x86_64 |
| Kernel | Linux 7.2.6-zen2-1-zen |
| Compiler | GCC 15.x (C++20) |
| Standard library | libstdc++ (GCC 15.x) |
| Build | CMake 3.x + Ninja |
| Timer | `std::chrono::steady_clock` inside the program |
| Affinity | **not forced** in the numbers above |

---

## When not to use LamportQueue

- **Multiple producers or consumers.** Use `VyukovMpmc` instead.
- **Unbounded traffic with unpredictable burst sizes.** The queue is
  bounded; the producer must poll when full.
- **`T` with a throwing move constructor.** `static_assert` rejects this.
- **`T` that cannot be destroyed reliably in the destructor.** The
  destructor calls `std::destroy_at` on every remaining element; if `T`'s
  destructor can throw, the destructor is not `noexcept`-safe.
