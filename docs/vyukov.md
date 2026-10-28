# VyukovMpmc

A bounded, multi-producer/multi-consumer queue based on Dmitry Vyukov's
slot-counter design.

- Header: `vyukov.hpp`
- Namespace: `nlqueue`
- Class: `VyukovMpmc<T, N>`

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
struct Cell {
    alignas(64) std::atomic_size_t slot;   // generation counter
    std::optional<T> data;                  // element storage
};

Cell* cells_;                                // new Cell[N]
alignas(64) std::atomic_size_t head_{0};
alignas(64) std::atomic_size_t tail_{0};
```

Each `Cell` is `alignas(64)` on the `slot` field, so a `Cell` does not
share a cache line with its neighbours. `head_` and `tail_` are each
`alignas(64)`, so the two shared indices also live on separate cache
lines.

### Slot-counter mechanism

Each `Cell::slot` holds a "generation" value:

- Initially, `cells_[i].slot == i`.
- After a producer writes an element into position `pos`, `slot` advances
  from `pos` to `pos + 1`.
- After a consumer removes the element from position `pos`, `slot`
  advances from `pos + 1` to `pos + N`.

Both sides detect the state of a cell by comparing `slot` to their own
position:

**Producer** at `pos`:

| `slot - pos` | meaning |
|---|---|
| `== 0` | cell is free, may write |
| `< 0` | queue is full |
| `> 0` | another producer has already claimed this cell |

**Consumer** at `pos`:

| `slot - (pos + 1)` | meaning |
|---|---|
| `== 0` | cell holds an element, may read |
| `< 0` | queue is empty |
| `> 0` | another consumer has already claimed this cell |

This scheme lets multiple producers and multiple consumers each claim a
position via a single `compare_exchange_weak` on `tail_` or `head_`, then
write or read the cell independently.

### Producer (`try_emplace`), in order

1. `pos = tail_.load(relaxed)`.
2. Loop:
   - `slot = cells_[pos & (N-1)].slot.load(acquire)`.
   - If `slot - pos == 0`, try `tail_.compare_exchange_weak(pos, pos+1,
     relaxed)`:
     - On success, construct `T` into `cell.data`, then
       `cell.slot.store(pos + 1, release)`, return `true`.
     - On failure, `cpuRelax()`, retry with the updated `pos`.
   - If `slot - pos < 0`, return `false` (queue full).
   - Otherwise, reload `pos = tail_.load(relaxed)`.

### Consumer (`try_pop`), in order

1. `pos = head_.load(relaxed)`.
2. Loop:
   - `slot = cells_[pos & (N-1)].slot.load(acquire)`.
   - If `slot - (pos+1) == 0`, try `head_.compare_exchange_weak(pos,
     pos+1, relaxed)`:
     - On success, move `*cell.data` into a local `T`, reset
       `cell.data`, `cell.slot.store(pos + N, release)`, return the
       element.
     - On failure, `cpuRelax()`, retry.
   - If `slot - (pos+1) < 0`, return `std::nullopt` (queue empty).
   - Otherwise, reload `pos = head_.load(relaxed)`.

`cpuRelax()` is `_mm_pause()` on x86, `yield` on ARM, `std::this_thread::yield()`
elsewhere.

### Bulk APIs

`try_push_bulk` and `try_pop_bulk` claim `len` consecutive positions with
a single `compare_exchange_strong` on `tail_` / `head_`, then fill or
drain the cells one by one. The generation counter is still advanced
per-cell, so the two sides remain consistent.

`try_pop_till_empty` scans forward from the current head until it finds a
cell that is not yet readable, then claims the whole prefix with one CAS.

---

## Quick Start

```cpp
#include "vyukov.hpp"

nlqueue::VyukovMpmc<size_t, 4096> q{};

// Any number of producer threads:
while (!q.try_emplace(42)) {
    // queue full; retry
}

// Any number of consumer threads:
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

Constructs an element. Returns `false` if the queue is full.

If `T` is nothrow-constructible from `Args...`, the construction path is
branch-free; otherwise the implementation wraps the construction in
`try/catch` and, on exception, resets `cell.data` and advances `slot` to
`pos + 1` before rethrowing.

### `bool try_push(T&& data)` / `bool try_push(const T& data)`

Convenience wrappers around `try_emplace`.

### `std::optional<T> try_pop()`

Returns `std::nullopt` if the queue is empty.

### `bool try_push_bulk(std::span<T> data)`

Claims `data.size()` consecutive positions and moves each element in.
Returns `false` if `data.size() == 0`, `data.size() >= N`, or if the
claim fails (queue full).

### `std::vector<T> try_pop_bulk(size_t len)`

Claims up to `len` consecutive positions and moves the elements out.
Returns an empty vector if `len == 0`, `len >= N`, or if the claim
fails (queue empty).

### `std::vector<T> try_pop_till_empty()`

Scans forward from the current head and claims every cell that is already
readable. Returns an empty vector if nothing is readable.

### `bool isEmpty() / isFull()`

Snapshot of `tail_ - head_` compared to `0` / `N`. **Not a live value**
under concurrent access.

### `intptr_t size()`

`tail_.load(relaxed) - head_.load(relaxed)`. Snapshot; **not a live
value** under concurrent access.

### Non-copyable, non-movable.

---

## Usage Constraints

### Bounded

`N` must be a power of two and non-zero (`static_assert` enforces this).

### `T` requirements

- `std::is_nothrow_move_constructible_v<T>`
- `std::is_nothrow_move_assignable_v<T>`

Both enforced by `static_assert`. The bulk paths write `cell.data =
std::move(data[i])` and the single-pop path uses `T data =
std::move(*cell.data)`; both must not throw.

### Snapshot semantics

`isEmpty()` / `isFull()` / `size()` read `head_` and `tail_` directly and
return a value that is immediately stale under concurrent access. Do not
use them for correctness decisions.

### Bulk exception safety

`try_push_bulk` claims the positions first, then fills each cell. If a
`T` constructor throws partway through, the remaining cells in the batch
are never advanced, and the queue may be left inconsistent. The header
comment states this explicitly:

> the bulk condition may not work if there has exception throw in the push

Use `try_push_bulk` only with `T` whose move constructor is `noexcept`
(enforced) and whose move assignment is `noexcept` (also enforced). Under
those constraints the exception path is unreachable.

### Lifetime

- `cells_` is allocated with `new Cell[N]` in the constructor and freed
  with `delete[]` in the destructor.
- The destructor does **not** drain remaining elements; any element still
  in the queue at destruction time is simply dropped (its `T` destructor
  is not run). Drain the queue before destroying it if `T` owns resources.
- Do not destroy while any producer or consumer is still running.

---

## Performance Reference

All numbers below were measured on the same machine as `pssl.md`.
**The benchmark did not force CPU affinity**, so the numbers include
whatever scheduling the kernel chose. Use them for relative comparison,
not as absolute latencies.

### SPSC (1 producer, 1 consumer)

| `T` | Producer | Consumer |
|---|---|---|
| `size_t` | ~15.56 ns | ~15.56 ns |
| `std::string(8, '-')` | ~20.19 ns | ~20.25 ns |
| `std::string(45, '-')` | ~34.76 ns | ~34.84 ns |

### SPSC bulk

| `T` | Batch | Producer | Consumer |
|---|---|---|---|
| `size_t` | 8 | ~8.08 ns | ~8.08 ns |
| `size_t` | 32 | ~6.01 ns | ~6.01 ns |

### MPMC aggregate

| Configuration | Elements | Total wall-clock | Aggregate per element |
|---|---|---|---|
| 2 producers + 2 consumers | 2,000,000 | ~164.7 ms | ~82.35 ns |
| 4 producers + 4 consumers | 4,000,000 | ~475.0 ms | ~118.76 ns |

### Notes

- SPSC `size_t` at ~15.56 ns is slower than `LamportQueue`'s ~2.77 ns
  on the same hardware. `VyukovMpmc` uses CAS on `tail_`/`head_` even
  when there is only one writer per index; `LamportQueue` uses
  single-writer stores. CAS is the difference.
- Bulk SPSC drops from ~15.56 ns (batch 1) to ~8.08 ns (batch 8) to
  ~6.01 ns (batch 32). One CAS claims the whole batch, so the per-element
  cost of the CAS is amortized.
- MPMC aggregate is much slower than SPSC because the `tail_` / `head_`
  CAS is contended across threads. More threads → more contention →
  higher aggregate latency.
- The aggregate column is total wall-clock time divided by total elements
  produced across all producers. It is not the per-thread latency.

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

## When not to use VyukovMpmc

- **Single-producer, single-consumer.** `LamportQueue` is faster because
  it avoids the CAS on `head_`/`tail_`.
- **Unbounded traffic.** Use `PooledSentinelSpscList` for SPSC, or another
  unbounded structure for MPMC.
- **`T` with a throwing move constructor or throwing move assignment.**
  Rejected by `static_assert`.
- **`T` with non-trivial destruction that must be drained at shutdown.**
  The destructor drops remaining elements without running `~T()`; drain
  before destroying.
