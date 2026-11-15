# nlqueue

An exploratory header-only lock-free queue library with four
SPSC/MPSC/MPMC implementations built around different design trade-offs.

`nlqueue` is not a production-ready general-purpose container library. It
is a set of readable, C++20 reference implementations with clearly stated
performance boundaries, built to answer one question: **under different
constraints (bounded/unbounded, SPSC/MPSC/MPMC, trivial/non-trivial T),
which queue structure is fastest, and why?**

---

## Table of Contents

- [What This Library Is, and Isn't](#what-this-library-is-and-isnt)
- [Quick Start](#quick-start)
- [Queue Overview](#queue-overview)
- [Choosing a Queue](#choosing-a-queue)
- [Building and Testing](#building-and-testing)
- [Performance Data](#performance-data)
- [Requirements](#requirements)
- [Known Limitations](#known-limitations)
- [Project Layout](#project-layout)
- [Documentation Index](#documentation-index)
- [Roadmap](#roadmap)
- [References](#references)

---

## What This Library Is, and Isn't

### Is

- **Reference implementations** of four lock-free queues, each with its
  own README:
  - `PooledSentinelSpscList` — unbounded SPSC linked list with
    steady-state zero node allocation
  - `LamportQueue` — bounded SPSC ring buffer with cached-index
    optimization
  - `VyukovMpmc` — bounded MPMC queue with slot-generation counters
  - `VyukovMpsc` — bounded MPSC queue sharing `VyukovMpmc`'s cell
    layout, single-consumer only
- **Systematically benchmarked** per-element latency, with raw data
  committed in `res.log`.
- **Explicit about trade-offs, limitations, and performance cliffs.**
  Nothing is hidden.
- **Header-only**: `#include` and go, no linking.

### Isn't

- **Not a drop-in replacement for `std::queue`.** No iterators, no
  `push_back` naming, no complete exception-safety guarantees (except
  PSSL's `emplace`).
- **Not production-ready.** No stable ABI/API promise, no long-term
  maintenance commitment, not validated across multiple compilers and
  standard libraries.
- **Not a universal MPMC solution.** `VyukovMpmc` is a bounded MPMC
  queue, but `is_empty()` / `is_full()` / `size()` are snapshots that
  become stale immediately under concurrency.
- **Not a low-latency magic bullet.** Benchmarks come from a specific
  machine and compiler, and **CPU affinity is not pinned** in the
  reported numbers. Absolute latency will differ elsewhere; even
  ordering between queues can change.

---

## Quick Start

### Clone and build

```bash
git clone git@github.com:herry-luris/nlqueue
cd nlqueue

cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build

# Run unit tests
ctest --test-dir build --output-on-failure

# Run benchmarks (affinity recommended)
taskset -c 0,1 ./build/benchmarks/pssl_bench
taskset -c 0,1 ./build/benchmarks/lamport_bench
taskset -c 0,1 ./build/benchmarks/vyukov_bench
```

### Use as a header-only library

```cmake
add_subdirectory(nlqueue)          # or add_subdirectory(third_party/nlqueue)
target_link_libraries(my_app PRIVATE nlqueue)
```

```cpp
#include "pssl.hpp"     // or "lamport.hpp" / "vyukov.hpp"
```

### Minimal example

```cpp
#include "lamport.hpp"
#include <thread>

nlqueue::LamportQueue<size_t, 4096> q{};

std::thread producer{[&] {
    for (size_t i = 0; i < 1'000'000; ++i) {
        while (!q.try_emplace(i)) { /* full; retry */ }
    }
}};

size_t consumed = 0;
while (consumed < 1'000'000) {
    if (q.try_pop().has_value()) ++consumed;
}
producer.join();
```

---

## Queue Overview

| Queue | Concurrency | Capacity | `T` requirements | Steady-state allocation | Typical use |
|---|---|---|---|---|---|
| `PooledSentinelSpscList<T, Cap>` | SPSC | Unbounded | `nothrow_move_constructible && nothrow_move_assignable` | Zero Node allocation | Unpredictable load, small `T`, consumer owns payload |
| `LamportQueue<T, N>` | SPSC | Bounded `N` | `nothrow_move_constructible` | None (pre-allocated) | Hard real-time, small `T`, known capacity |
| `VyukovMpmc<T, N = 1024>` | MPMC | Bounded `N` | `nothrow_move_constructible && nothrow_move_assignable` | None (pre-allocated) | Multi-producer / multi-consumer, small `T` |
| `VyukovMpsc<T, N = 1024>` | MPSC | Bounded `N` | `nothrow_move_constructible && nothrow_move_assignable` | None (pre-allocated) | Multi-producer / single-consumer, small `T` |

**Adding a queue?** Add a row here, and create a matching README under
`docs/`.

---

## Choosing a Queue

### By concurrency model

- **Single producer, single consumer:**
  - Known capacity, lowest latency → `LamportQueue`
  - Unknown capacity, steady-state zero allocation → `PooledSentinelSpscList`
- **Multiple producers, single consumer:** `VyukovMpsc`
- **Multiple producers and multiple consumers:** `VyukovMpmc`

### By `T`

| `T` | Recommendation |
|---|---|
| `size_t`, pointers, small PODs | Any; `LamportQueue` is fastest |
| `std::string` (SSO, ≤15 chars) | Any; `VyukovMpmc` fastest in our benchmark |
| `std::string` (heap, >15 chars) | `VyukovMpmc` / `VyukovMpsc` or PSSL; `LamportQueue` is slowest |
| Large `T` (>120 bytes) | Avoid linked-list queues; use a bounded ring buffer or pass a pointer |
| `T` with heap allocation | Follow the same-thread allocate/free rule; or pass `unique_ptr` / `string_view` |

### By latency requirement

- **Strictest:** `LamportQueue` (`size_t`, ~2.77 ns/element)
- **Strict:** `VyukovMpmc` / `VyukovMpsc` SPSC (~15.6 ns/element)
- **Moderate:** `PooledSentinelSpscList` (~27 ns/element)

See [Performance Data](#performance-data). **Numbers are not CPU-pinned**;
use them for relative comparison only.

---

## Building and Testing

### CMake options

```bash
cmake -B build -G Ninja \
    -DCMAKE_BUILD_TYPE=Release \
    -DNLQUEUE_BUILD_TESTS=ON \
    -DNLQUEUE_BUILD_BENCHMARKS=ON \
    -DNLQUEUE_ENABLE_ASAN=OFF
```

| Option | Default | Description |
|---|---|---|
| `NLQUEUE_BUILD_TESTS` | `ON` | Build unit tests |
| `NLQUEUE_BUILD_BENCHMARKS` | `ON` | Build benchmarks |
| `NLQUEUE_ENABLE_ASAN` | `OFF` | Enable ASan + UBSan for test targets |

### Tests

```bash
ctest --test-dir build --output-on-failure
```

Coverage:

- `tests/pssl.cpp` — PSSL `emplace`/`try_pop`, FIFO order, node reuse,
  SPSC concurrency (trivial and non-trivial `T`)
- `tests/lamport.cpp` — LamportQueue single-element, wrap-around, bulk,
  `try_pop_till_empty`, SPSC concurrency
- `tests/vyukov.cpp` — VyukovMpmc single-element, `try_push` overloads,
  bulk, `try_pop_till_empty`, snapshot APIs, SPSC and MPMC concurrency;
  VyukovMpsc single-element, bulk, `try_pop_till_empty`, MPSC concurrency

### Benchmarks

```bash
taskset -c 0,1 ./build/benchmarks/pssl_bench
taskset -c 0,1 ./build/benchmarks/lamport_bench
taskset -c 0,1 ./build/benchmarks/vyukov_bench
```

Built at `-O2 -DNDEBUG`, no ASan. Pinning with `taskset` is recommended;
unpinned numbers include scheduler jitter.

---

## Performance Data

From `res.log`, measured on:

| Component | Specification |
|---|---|
| CPU | AMD Ryzen 9 7940H (Zen 4, 8C/16T, up to 5.26 GHz) |
| OS | Arch Linux x86_64 |
| Kernel | Linux 7.2.6-zen2-1-zen |
| Compiler | GCC 15.x (C++20) |
| Standard Library | libstdc++ (GCC 15.x) |
| Build | CMake 3.x + Ninja, `-O2 -DNDEBUG` |
| Timer | `std::chrono::steady_clock` inside the program |
| **CPU affinity** | **Not forced** (benchmark only prints a reminder) |

### Single-element latency (ns/element)

| Queue / `T` | Producer | Consumer |
|---|---|---|
| `LamportQueue<size_t, 4096>` | **2.77** | **2.78** |
| `LamportQueue<std::string(8), 4096>` | 30.29 | 30.33 |
| `LamportQueue<std::string(45), 4096>` | 85.56 | 85.65 |
| `PooledSentinelSpscList<size_t>` | 27.06 | 27.07 |
| `PooledSentinelSpscList<std::string(8)>` | 35.43 | 36.23 |
| `PooledSentinelSpscList<std::string(45)>` | 38.65 | 47.02 |
| `VyukovMpmc<size_t, 4096>` (SPSC) | 15.56 | 15.56 |
| `VyukovMpmc<std::string(8), 4096>` (SPSC) | 20.19 | 20.25 |
| `VyukovMpmc<std::string(45), 4096>` (SPSC) | 34.76 | 34.84 |

### Bulk (ns/element)

| Queue / bulk | Batch | Producer | Consumer |
|---|---|---|---|
| `LamportQueue<size_t>` bulk | 32 | **1.84** | **1.84** |
| `VyukovMpmc<size_t>` bulk SPSC | 8 | 8.08 | 8.08 |
| `VyukovMpmc<size_t>` bulk SPSC | 32 | 6.01 | 6.01 |

### MPMC aggregate (ns/element, wall-clock / total elements)

| Configuration | Elements | Aggregate |
|---|---|---|
| `VyukovMpmc<size_t>` 2P+2C | 2,000,000 | 82.35 |
| `VyukovMpmc<size_t>` 4P+4C | 4,000,000 | 118.76 |

### Interpreting the data

- **`LamportQueue<size_t>` at 2.77 ns is near the SPSC lower bound**:
  single-writer `head_`/`tail_`, cached indices, no CAS, elements in a
  contiguous array.
- **`VyukovMpmc` SPSC is ~5.6× slower than `LamportQueue`**: it still
  uses a CAS on `tail_`/`head_` even with a single writer; `LamportQueue`
  uses a plain store.
- **`PooledSentinelSpscList<size_t>` is ~10× slower than `LamportQueue`**:
  one `Node` per element, pointer chasing. The benefit is unbounded
  capacity and steady-state zero allocation.
- **`std::string(8)` is 2–11× slower than `size_t`**: `std::string` moves
  copy the 32-byte SSO buffer; `size_t` copies 8 bytes.
- **`LamportQueue<std::string(45)>` at 85.6 ns is 1.8–2.5× slower than
  the other two.** The cause is not verified (no `perf c2c` in
  `res.log`). Two unverified hypotheses: cache-line sharing in the
  compact `datas_` array, and the full-queue polling loop.
- **MPMC aggregate is much higher than SPSC**: the `tail_`/`head_` CAS
  is contended across threads. More threads → more contention.

### About "not pinned"

The benchmark does not use `taskset`, so numbers include scheduler
jitter. **Do not treat the table above as absolute latency.** To
reproduce pinned numbers:

```bash
taskset -c 0,1 ./build/benchmarks/pssl_bench
```

Absolute numbers will still be machine-specific.

---

## Requirements

| Component | Requirement |
|---|---|
| C++ standard | **C++20** (`std::span`, `std::construct_at`, `std::is_nothrow_move_constructible_v`) |
| Compiler | GCC 13+ or Clang 16+ (no MSVC testing record) |
| Standard library | libstdc++ (libc++ not tested) |
| Build system | CMake ≥ 3.20 |
| Test framework | None (uses macros in `tests/test_help.hpp`) |
| Platform | Linux x86-64 (not validated on Windows / macOS / ARM) |

**Unvalidated combinations:** MSVC, libc++, ARM64, 32-bit, cross-compile.
Run `ctest` and the benchmarks on your target platform before relying on
this library.

---

## Known Limitations

In rough order of severity:

1. **`VyukovMpmc::try_push_bulk` / `VyukovMpsc::try_push_bulk` have no
   live exception path.** Both claim positions first, then fill cells via
   `cell.data = std::move(data[i])` (move assignment) or, when the cell
   is disengaged, move construction. `static_assert` enforces
   `nothrow_move_constructible && nothrow_move_assignable` on `T`, so the
   exception path is unreachable. This is a compile-time constraint, not
   a runtime caveat.
2. **`LamportQueue`, `VyukovMpmc`, `VyukovMpsc`, and
   `PooledSentinelSpscList` all require nothrow-movable `T`.** Enforced
   by `static_assert`; not a suggestion.
3. **`PooledSentinelSpscList` does not solve cross-thread `free`.** For
   `T` owning heap memory (`std::string`, `std::vector`, ...), if the
   producer and consumer do not allocate/free on the same thread, glibc's
   per-arena lock can make it an order of magnitude slower. The caller
   must follow the same-thread allocate/free rule, or pass `unique_ptr` /
   `string_view`.
4. **`PooledSentinelSpscList` is unbounded.** If the producer outruns
   the consumer, the list grows without limit. Backpressure is the
   caller's responsibility.
5. **`PooledSentinelSpscList`'s `Node` spans multiple cache lines when
   larger than 64 bytes.** For `T` > ~120 bytes, this is a performance
   cliff, not a correctness bug.
6. **Snapshot APIs:** `LamportQueue::is_empty/is_full/size` and
   `VyukovMpmc` / `VyukovMpsc`'s `is_empty/is_full/size` read shared
   atomics directly and become stale under concurrency. Do not use them
   for correctness decisions.
7. **`VyukovMpmc::try_pop_bulk`, `VyukovMpsc::try_pop_bulk`, and
   `LamportQueue::try_pop_bulk` return a fresh `std::vector` on every
   call.** Each call does one allocation.
8. **`VyukovMpmc` / `VyukovMpsc`'s destructor destroys remaining
   elements** via `delete[] cells_`, which runs `~optional<T>` → `~T`.
   **No manual drain is required.** If you want elements destroyed at a
   specific point instead of at queue destruction, drain the queue
   yourself first.
9. **`VyukovMpsc` requires exactly one consumer thread.** More than one
   consumer breaks the single-writer `head_` assumption and is undefined
   behavior. Use `VyukovMpmc` if you need multiple consumers.
10. **No ABI/API stability guarantee.** This is an experimental library.
11. **No complete exception-safety guarantee.** Except for PSSL's
    `emplace`, exception-path behavior is undefined or limited.

---

## Project Layout

```
nlqueue/
├── CMakeLists.txt
├── include/
│   ├── pssl.hpp            # PooledSentinelSpscList
│   ├── lamport.hpp         # LamportQueue
│   └── vyukov.hpp          # VyukovMpmc + VyukovMpsc
├── tests/
│   ├── test_help.hpp
│   ├── pssl.cpp
│   ├── lamport.cpp
│   └── vyukov.cpp
├── benchmarks/
│   ├── bench_help.hpp
│   ├── pssl.cpp
│   ├── lamport.cpp
│   └── vyukov.cpp
├── docs/
│   ├── pssl.md             # PSSL usage doc
│   ├── lamport.md          # LamportQueue usage doc
│   └── vyukov.md           # VyukovMpmc / VyukovMpsc usage doc
├── res.log                 # Benchmark output
└── README.md               # This file
```

**Adding a queue:**

1. Add `<name>.hpp` under `include/`
2. Add `<name>.cpp` under `tests/` and register it in `tests/CMakeLists.txt`
3. Add `<name>.cpp` under `benchmarks/` and register it in
   `benchmarks/CMakeLists.txt`
4. Add `<name>.md` (usage doc) under `docs/`
5. Update this README's [Queue Overview](#queue-overview),
   [Choosing a Queue](#choosing-a-queue), [Performance Data](#performance-data),
   and [Documentation Index](#documentation-index)

---

## Documentation Index

| Queue | Usage doc |
|---|---|
| `PooledSentinelSpscList` | [`docs/pssl.md`](docs/pssl.md) |
| `LamportQueue` | [`docs/lamport.md`](docs/lamport.md) |
| `VyukovMpmc` / `VyukovMpsc` | [`docs/vyukov.md`](docs/vyukov.md) |

**Usage doc:** architecture, data flow, API, constraints, choosing `T`,
performance reference, test environment, when not to use.

---

## Roadmap

- [ ] MSVC / libc++ / ARM64 validation
- [ ] `std::pmr` allocator support for PSSL
- [ ] `perf c2c` analysis: why is `LamportQueue<std::string(45)>` the
      slowest?
- [ ] More queues: blocking bounded SPSC, segmented MPMC, unbounded SPSC
      with backpressure
- [ ] Complete pinned-vs-unpinned benchmark comparison table

---

## References

- **Michael-Scott queue**: Maged M. Michael and Michael L. Scott,
  *Simple, Fast, and Practical Non-Blocking and Blocking Concurrent Queue
  Algorithms*, PODC 1996. Source of PSSL's sentinel + atomic-`next`
  structure.
- **Lamport queue**: Leslie Lamport, *Specifying Concurrent Program
  Modules*, 1983. Source of `LamportQueue`'s single-writer `head`/`tail`
  model and cached-index trick.
- **Vyukov MPMC / MPSC**: Dmitry Vyukov's slot-generation design. Direct
  source of `VyukovMpmc` (multi-consumer) and `VyukovMpsc` (single-consumer
  variant sharing the same cell layout).
- **glibc malloc**: per-thread arena and tcache. See the glibc manual for
  the allocator model behind cross-thread `free` costs.
- **Cache organization**: cache line, set-associativity, and TLB are
  standard x86-64 architecture topics; see any systems textbook.
