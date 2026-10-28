# PooledSentinelSpscList (PSSL)

An unbounded, lock-free, single-producer/single-consumer linked-list queue
with steady-state zero `Node` allocation.

- Header: `pssl.hpp`
- Namespace: `nlqueue`
- Class: `PooledSentinelSpscList<T, Capacity = 1024>`

---

## Table of Contents

- [Architecture](#architecture)
- [Quick Start](#quick-start)
- [API](#api)
- [Usage Constraints](#usage-constraints)
- [Choosing T](#choosing-t)
- [Performance Reference](#performance-reference)
- [Test Environment](#test-environment)
- [When Not to Use PSSL](#when-not-to-use-pssl)
- [Further Reading](#further-reading)

---

## Architecture

### Building blocks

PSSL composes four well-known ideas. There is no single published name for
the exact combination.

| Component | Role in PSSL |
|---|---|
| Sentinel-based linked list | `head_` points to the first data-bearing node; `tail_` points to an empty slot whose `data` is not constructed |
| Lamport SPSC | `head_` written only by consumer, `tail_` only by producer; no CAS, no locks, no atomic head/tail |
| Atomic `next` per node (Michael-Scott / Vyukov style) | Cross-thread visibility of newly linked nodes |
| Role-reversed SPSC ring buffer (cached-index Lamport) | Node pool: consumer pushes popped nodes, producer pops reusable nodes |

### Data flow

```
                 Producer thread                          Consumer thread
                      │                                       │
                      │ emplace(std::move(x))                 │ try_pop()
                      ▼                                       ▼

  head_ ──► [ data | next ] ──► [ data | next ] ──► [ empty | next=null ]
              ▲     (head_ is the first        ▲        (tail_ is the empty slot,
              │      data-bearing node)        │         data is NOT constructed)
              │                                │
       consumer-private                    producer-private

  Node pool (role-reversed bounded SPSC ring, Capacity = 1024):

      Producer  ◄── pop ──  [ ][ ][ ][ ] ... [ ]  ◄── push ──  Consumer
      (reader)                ring buffer (Cap)                (writer)
```

### Producer (`emplace`), in order

1. Take a `Node` from the pool, or `new` one. If from the pool, reset
   `node->next` to `nullptr`.
2. Placement-new `T` into `tail_->data`.
3. `tail_->next.store(node, std::memory_order_release)`.
4. `tail_ = node`.

### Consumer (`try_pop`), in order

1. `next = head_->next.load(std::memory_order_acquire)`; if `nullptr`,
   return `std::nullopt`.
2. Move-construct `T` from `head_->data`, then destroy `head_->data`.
3. Push the old `head_` into the pool (or `delete` it if the pool is full).
4. `head_ = next`.

### Why this is safe

- The data list and the pool never own the same `Node` at the same time.
  A node enters the pool only after it has been detached from the data list
  (`head_` has already advanced past it).
- A node taken from the pool by the producer cannot still be referenced by
  the data list: the consumer pushed it only after detaching it.
- `next` is reset on reuse, so an empty slot never looks non-empty to the
  consumer.

### Node pool

The pool is itself an SPSC ring buffer, with roles reversed: consumer is
the writer, producer is the reader. It uses the same cached-index trick as
the main queue (`cache_head` / `cache_tail`) to avoid reading the peer's
index on every operation.

- Pool full when consumer returns a node → node is `delete`d.
- Pool empty when producer needs a node → `new Node` is allocated.
- Steady state (producer and consumer roughly balanced) → neither happens.

### Element lifetime

- The queue owns `Node` lifetime. Every node is freed either by the pool's
  destructor or by the queue's destructor.
- The queue does **not** own `T`'s internal resources. For non-trivial `T`
  the caller decides where allocation and free happen. See
  [Choosing T](#choosing-t).

---

## Quick Start

### `size_t` example

```cpp
#include "pssl.hpp"

nlqueue::PooledSentinelSpscList<size_t> queue{};

// Producer thread
queue.emplace(42);

// Consumer thread
if (auto v = queue.try_pop(); v.has_value()) {
    // *v == 42
}
```

### `std::string` example

```cpp
#include "pssl.hpp"
#include <string>
#include <thread>
#include <vector>

constexpr size_t N = 1'000'000;

nlqueue::PooledSentinelSpscList<std::string> queue{};

// Pre-build payloads on the consumer thread (see "Choosing T" — same-thread
// allocate/free is the fast path for non-trivial T).
std::vector<std::string> payloads(N, std::string(45, '-'));

std::thread producer{[&] {
    for (size_t i = 0; i < N; ++i) {
        queue.emplace(std::move(payloads[i]));   // move, not copy
    }
}};

size_t consumed = 0;
while (consumed < N) {
    if (auto v = queue.try_pop(); v.has_value()) {
        // ~std::string() runs here, on the consumer thread.
        ++consumed;
    }
}

producer.join();
```

### `std::unique_ptr<T>` example

```cpp
nlqueue::PooledSentinelSpscList<std::unique_ptr<Message>> queue{};
queue.emplace(std::make_unique<Message>(...));
auto msg = queue.try_pop();   // std::optional<std::unique_ptr<Message>>
```

Passing a pointer-like handle keeps `T`'s own allocation and destruction
under the caller's control. `PSSL` only moves the 8-byte handle.

---

## API

### Constructor

```cpp
explicit PooledSentinelSpscList();
```

Allocates the initial sentinel `Node`. Non-copyable, non-movable. Create in
place.

### `template <typename... Args> void emplace(Args&&... args)`

Constructs a `T` in place from the producer thread.

- Throws if `T`'s constructor throws or `new Node` throws `std::bad_alloc`.
  On exception the queue stays consistent: the reserved `Node` is recycled
  or deleted, and `tail_` is not advanced.
- Not a `try_` API. No success flag is returned. The queue is unbounded, so
  the only failure mode is an exception.

### `std::optional<T> try_pop()`

Pops the front element from the consumer thread.

- Returns `std::nullopt` if the queue is empty.
- The returned optional owns the element. Its destructor runs on the
  consumer thread. For non-trivial `T`, that is where `T`'s internal
  buffers (if any) are freed.

### Destructor

Walks the remaining data list, destroys each `T`, frees each `Node`, then
frees the sentinel and any node left in the pool. Must not run concurrently
with any producer or consumer.

### Deleted operations

- Copy construction and copy assignment.
- Move construction and move assignment.

---

## Usage Constraints

### Threading model (hard constraint)

- Exactly **one** thread calls `emplace()`.
- Exactly **one different** thread calls `try_pop()`.
- Constructor and destructor must not run concurrently with any producer or
  consumer. Join both threads before destroying the queue.

A second producer or consumer breaks every single-writer assumption and is
undefined behavior. PSSL cannot be "upgraded" to MPSC/MPMC. Single-threaded
use (same thread pushes and pops) may appear to work but is not guaranteed.

### Capacity semantics

`Capacity` bounds only the number of idle `Node` objects in the pool. It is
**not** a queue-length limit.

- The queue itself is unbounded. If the producer outruns the consumer, the
  list grows without limit and memory usage grows with it.
- Backpressure is the caller's responsibility (external counter, semaphore,
  or a bounded ring buffer instead).
- `Capacity` must be a power of two.

### Lifetime

- The queue owns `Node` lifetime. It does **not** own `T`'s internal
  resources (heap buffers inside `T`, file handles, reference counts, ...).
- Destroy the queue only after both producer and consumer have stopped.

---

## Choosing T

### Sweet spot: small, trivial `T`

Integers, pointers, small PODs. `sizeof(Node) = sizeof(std::atomic<Node*>) +
sizeof(T)` plus alignment padding.

### Large `T` (> ~120 bytes)

A `Node` larger than 64 bytes spans multiple cache lines. Cache utilization
drops and false sharing widens. This is a performance cliff, not a
correctness bug. Prefer a bounded ring buffer (`std::array<T, Cap>`) or a
chunked structure for large `T`.

### Non-trivial `T` (`std::string`, `std::vector`, ...)

PSSL recycles `Node`, not `T`'s internal buffers. Every `emplace()`
constructs a `T` (which may allocate); every `try_pop()` destroys a `T`
(which may free). Where that allocation/free happens matters a lot on glibc.

**Rule of thumb: allocate and free `T` on the same thread.**

In an SPSC pipeline this means:

- Consumer pre-builds or otherwise owns the storage.
- Producer only moves `T` into the queue.
- Consumer destroys `T` on pop.

If that is not possible, pass a pointer-like handle
(`std::unique_ptr<T>`, `std::shared_ptr<T>`, `std::string_view` with
external lifetime) so the queue moves only the handle. A custom allocator
or a fixed-size `char` buffer is also viable if the message size is
bounded.

The queue will not and cannot solve cross-thread free for you. That is by
design.

### Test-construction note

When benchmarking `std::string`, double-check the constructor argument
order:

```cpp
std::string(n, '-')   // correct: n copies of '-'
std::string('-', n)   // WRONG: '-' (ASCII 45) copies of char(n)
```

Both compile, but the latter silently produces a 45-character heap string
regardless of `n`, which invalidates any SSO-vs-heap comparison. A 10-line
check of `sizeof(std::string)`, `capacity()`, and `data()` address vs
object address catches this before any profiling begins.

---

## Performance Reference

All numbers below were measured on the test environment described in the
next section. **The benchmark did not force CPU affinity** — the benchmark
binary prints a reminder to run under `taskset -c 0,1` for meaningful
numbers. Figures include whatever scheduling the kernel chose; use them for
relative comparison, not as absolute latencies. See `pssl_dev.md` for the
same numbers under `taskset -c 0,1`.

### Baseline: `T = size_t`, `Capacity = 1024`

| Metric | Value |
|---|---|
| Producer | ~27 ns / element |
| Consumer | ~27 ns / element |
| `sys` time | essentially zero |
| `page-faults` | low hundreds |

### `std::string` (same-thread allocate/free, consumer owns storage)

| `T` | Producer | Consumer | Notes |
|---|---|---|---|
| `std::string(8, '-')`  | ~35 ns | ~36 ns | SSO, no heap, no cross-thread free |
| `std::string(45, '-')` | ~39 ns | ~47 ns | Heap, local free |

The SSO case is slower than `size_t` because `std::string` moves copy the
32-byte SSO local buffer, and because `Node` grows from 16 B to 40 B (one
node per cache line instead of four).

The heap case adds ~4–11 ns vs SSO — the cost of one local `malloc`/`free`
per element.

### `std::string` (cross-thread allocate/free)

If `T` is allocated on one thread and freed on the other, glibc's per-thread
arena forces a cross-thread free that acquires the original arena lock and
may enter the futex path. Under `taskset -c 0,1` this has been observed to
be an order of magnitude slower than same-thread allocate/free. Arrange
same-thread allocate/free whenever possible. See `pssl_dev.md` for the
full analysis.

---

## Test Environment

Reference numbers were measured on:

| Component | Version / Specification |
|---|---|
| CPU | AMD Ryzen 9 7940H (Zen 4, 8C/16T, up to 5.26 GHz) |
| L1 d-cache | 32 KB per core, 8-way, 64 sets |
| L2 cache | 1 MB per core |
| L3 cache | 16 MB shared |
| OS | Arch Linux x86_64 (rolling release) |
| Kernel | Linux 7.2.6-zen2-1-zen |
| Compiler | GCC 15.x (Arch Linux, C++20) |
| Standard Library | libstdc++ (GCC 15.x) |
| Build system | CMake 3.x + Ninja |
| Profiling | `perf`, `strace` |
| Affinity | `taskset` (util-linux), **not forced in the numbers above** |
| Allocator | glibc malloc (tcache enabled, default `MALLOC_ARENA_MAX`) |

Testing procedure:

- Warm-up pass before timing.
- Timing measured inside the program with `std::chrono::steady_clock` over
  the actual producer / consumer loops.
- Cross-checked with `perf stat` for hardware counters (`cache-misses`,
  `iTLB-load-misses`, `syscalls:sys_enter_futex`).

To reproduce the pinned numbers from `pssl_dev.md`:

```bash
taskset -c 0,1 ./build/benchmarks/pssl_bench
```

---

## When Not to Use PSSL

- **Multiple producers or consumers.** Use `VyukovMpmc` (or external
  locking). PSSL cannot be adapted.
- **`T` is large (> a few hundred bytes).** A `Node` spans multiple cache
  lines; per-node pointer chasing dominates. Use a bounded ring buffer
  (`LamportQueue`) or a chunked structure.
- **`T` has per-element heap allocation that must cross threads.**
  Arrange same-thread allocate/free (see [Choosing T](#choosing-t)), use a
  bounded ring buffer of `T`, or pass pointer-like handles.
- **Need a capacity limit / backpressure.** PSSL is unbounded by design.
  Use `LamportQueue` or `VyukovMpmc`.
- **Need strictly bounded worst-case latency.** Heap-scattered nodes have
  unbounded worst-case cache misses. A contiguous bounded ring buffer is
  more predictable.
- **Single-threaded use.** Use `std::vector` or `std::deque`. The atomics
  are pure overhead.

---

## Further Reading

- **Michael-Scott queue**: Maged M. Michael and Michael L. Scott, *Simple,
  Fast, and Practical Non-Blocking and Blocking Concurrent Queue
  Algorithms*, PODC 1996. Source of the sentinel + atomic-`next` structure.
- **Lamport queue**: Leslie Lamport, *Specifying Concurrent Program
  Modules*, 1983. Source of the single-writer `head`/`tail` model.
- **Cached-index Lamport queue**: the `cache_head` / `cache_tail` trick used
  inside the node pool to avoid reading the peer's index on every operation.
- **Vyukov MPSC queue**: Dmitry Vyukov's intrusive MPSC queue, the direct
  inspiration for the atomic `next` per node.
- **Development log**: see [`pssl_dev.md`](./pssl_dev.md) for the full
  design rationale and the cache-set / TLB / glibc-arena investigation that
  shaped the current performance model.
