# nlqueue

**English** | [中文](./README.md)

An experimental C++20 header-only lock-free queue collection with four SPSC / MPSC / MPMC implementations built around different design trade-offs.

> **Notice**
>
> - This is a **personal experimental project** for studying design trade-offs of C++ lock-free queues. It is **not a production-ready general-purpose container library**.
> - The **core queue algorithms and data structures are hand-written**.
> - **Unit tests, benchmark code, and this README** are generated or polished with **AI assistance**.
> - The API contract comments in source (`@brief` / `@param` / `@return` / `@note`) were **normalized with AI assistance**, not hand-written.

---

## What this library is, and isn't

**Is**: reference implementations of four lock-free queues (see the table below), systematically benchmarked (raw data in `res.log`), **header-only** (`#include` and go).

**Isn't**: not a drop-in replacement for `std::queue` (no iterators, no complete exception-safety guarantee); not production-ready (no ABI/API promise); not a universal MPMC solution (`is_empty` / `is_full` / `size` are only snapshots); not a low-latency magic bullet (data from a specific machine and compiler, **unpinned**).

---

## Quick Start

```bash
git clone git@github.com:herry-luris/nlqueue
cd nlqueue

cmake -B build -G Ninja -DCMAKE_ENABLE_TYPE=Release
cmake --build build

ctest --test-dir build --output-on-failure

# benchmarks (affinity recommended)
taskset -c 0,1 ./build/benchmarks/{pssl,lamport,vyukov}_bench
```

As a header-only library:

```cmake
add_subdirectory(nlqueue)
target_link_libraries(my_app PRIVATE nlqueue)
```

```cpp
#include "pssl.hpp"     // or "lamport.hpp" / "vyukov.hpp"
```

Minimal example:

```cpp
#include "lamport.hpp"
#include <thread>

nlqueue::LamportQueue<size_t, 4096> q{};

std::thread producer{[&] {
    for (size_t i = 0; i < 1'000'000; ++i)
        while (!q.try_emplace(i)) {}
}};

size_t consumed = 0;
while (consumed < 1'000'000)
    if (q.try_pop().has_value()) ++consumed;
producer.join();
```

---

## Queue Overview

| Queue | Concurrency | Capacity | `T` requirements | Steady-state allocation | Typical use |
|---|---|---|---|---|---|
| `PooledSentinelSpscList<T, Cap>` | SPSC | Unbounded | `nothrow_move_constructible && nothrow_move_assignable` | Zero Node allocation | Unpredictable load, small `T`, consumer owns payload |
| `LamportQueue<T, N>` | SPSC | Bounded `N` | `nothrow_move_constructible` | None (pre-allocated) | Hard real-time, small `T`, known capacity |
| `VyukovMpmc<T, N=1024>` | MPMC | Bounded `N` | `nothrow_move_constructible && nothrow_move_assignable` | None (pre-allocated) | Multi-producer / multi-consumer |
| `VyukovMpsc<T, N=1024>` | MPSC | Bounded `N` | `nothrow_move_constructible && nothrow_move_assignable` | None (pre-allocated) | Multi-producer / single-consumer |

**How to choose**:

- By concurrency model: SPSC → `LamportQueue` (known capacity) or `PooledSentinelSpscList` (unknown capacity); MPSC → `VyukovMpsc`; MPMC → `VyukovMpmc`
- By `T`: `size_t` / pointers / small POD → `LamportQueue`; heap-allocated `std::string` (>15 chars) → avoid `LamportQueue`; large `T` (>120 bytes) → avoid linked-list queues; `T` owning heap memory → follow the same-thread allocate/free rule
- By latency: `LamportQueue` (~2.77 ns) < `VyukovMpmc` / `VyukovMpsc` SPSC (~15.6 ns) < `PooledSentinelSpscList` (~27 ns)

---

## Building and Testing

**CMake options**: `NLQUEUE_ENABLE_TESTS` (default ON), `NLQUEUE_ENABLE_BENCHMARKS` (default ON), `NLQUEUE_ENABLE_ASAN` (default ON; enables ASan + UBSan for test targets).

```bash
cmake -B build -G Ninja \
    -DCMAKE_ENABLE_TYPE=Release \
    -DNLQUEUE_ENABLE_TESTS=ON \
    -DNLQUEUE_ENABLE_BENCHMARKS=ON \
    -DNLQUEUE_ENABLE_ASAN=OFF
```

**Test coverage**:

- `tests/pssl.cpp` — `emplace` / `try_pop`, FIFO order, node reuse, SPSC concurrency (trivial and non-trivial `T`)
- `tests/lamport.cpp` — single-element, wrap-around, bulk, `try_pop_till_empty`, SPSC concurrency
- `tests/vyukov.cpp` — Mpmc single-element / `try_push` overloads / bulk / snapshot / SPSC+MPMC concurrency; Mpsc single-element / bulk / MPSC concurrency

**Benchmarks** are built with `-O2 -DNDEBUG`, no ASan.

---

## Performance Data

From `res.log`. Test environment: AMD Ryzen 9 7940H (Zen 4, 8C/16T), Arch Linux x86_64, GCC 15.x (C++20), libstdc++, `std::chrono::steady_clock`. **CPU affinity is not forced** (the benchmark only prints a reminder), so figures include scheduler jitter — use them for **relative comparison only**. To reproduce pinned numbers: `taskset -c 0,1 ./build/benchmarks/<name>_bench`.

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

### Bulk and MPMC (ns/element)

| Case | Result |
|---|---|
| `LamportQueue<size_t>` bulk (batch 32) | **1.84** |
| `VyukovMpmc<size_t>` bulk SPSC (batch 8 / 32) | 8.08 / 6.01 |
| `VyukovMpmc<size_t>` 2P+2C aggregate | 82.35 |
| `VyukovMpmc<size_t>` 4P+4C aggregate | 118.76 |

### Reading the numbers

- `LamportQueue<size_t>` at 2.77 ns is close to the SPSC lower bound (single writer, cached indices, no CAS)
- `VyukovMpmc` SPSC is ~5.6× slower than `LamportQueue` (a CAS is still needed even with one producer)
- `PooledSentinelSpscList<size_t>` is ~10× slower (pointer chasing), buying unbounded capacity and steady-state zero allocation
- `std::string(8)` is 2–11× slower than `size_t` (32-byte SSO buffer copy on move)
- MPMC aggregate is much higher than SPSC (`tail_` / `head_` CAS contention)

---

## Requirements

**C++20** (`std::span`, `std::construct_at`, `std::is_nothrow_move_constructible_v`), GCC 13+ or Clang 16+, CMake ≥ 3.20, no test framework (uses macros in `tests/test_helper.hpp`).

**Platform**: Linux x86-64 / Windows (not validated on macOS / ARM).

**Unvalidated**: MSVC, libc++, ARM64, 32-bit, cross-compile. Run `ctest` and the benchmarks on your target platform first.

---

## Known Limitations

In rough order of severity:

1. **`try_push_bulk` has no live exception path**: `static_assert` forces a nothrow-movable `T`; the exception path is unreachable at compile time
2. **All queues require nothrow-movable `T`**: enforced by `static_assert`, not a suggestion
3. **PSSL does not solve cross-thread `free`**: when `T` owns heap memory, producer and consumer must allocate/free on the same thread — otherwise glibc's per-arena lock can make it an order of magnitude slower. Or pass `unique_ptr` / `string_view`
4. **PSSL is unbounded**: if the producer outruns the consumer, the list grows without limit; backpressure is the caller's responsibility
5. **PSSL's `Node` spans multiple cache lines when > 64 bytes**: for `T` > ~120 bytes this is a performance cliff, not a correctness bug
6. **Snapshot APIs**: `is_empty` / `is_full` / `size` read shared atomics directly and go stale immediately; can be transiently negative under concurrency — don't use for correctness decisions
7. **`try_pop_bulk` returns a fresh `std::vector` on every call**: one allocation per call
8. **VyukovMpmc/Mpsc destructors** destroy remaining elements via `delete[] cells_`; no manual drain required
9. **`VyukovMpsc` allows exactly one consumer thread**: multiple consumers are undefined behavior; use `VyukovMpmc`
10. **No ABI/API stability promise**: experimental library
11. **No complete exception-safety guarantee**: except for PSSL's `emplace`, exception-path behavior is undefined or limited
