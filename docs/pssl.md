# PooledSentinelSpscList (PSSL)

An unbounded, lock-free single-producer/single-consumer linked-list queue
with steady-state zero `Node` allocation.

- Header: `pssl.hpp`
- Namespace: `nlqueue`
- Class: `PooledSentinelSpscList<T, Capacity = 1024>`

---

## 1. Design

### 1.1 Building blocks

PSSL composes four well-known ideas. There is no single published name for
the exact combination.

| Component | Role in PSSL |
|---|---|
| Sentinel-based linked list | `head_` points to the first data-bearing node; `tail_` points to an empty slot whose `data` is not constructed |
| Lamport SPSC | `head_` written only by consumer, `tail_` only by producer; no CAS, no locks, no atomic head/tail |
| Atomic `next` per node (Michael-Scott / Vyukov style) | Cross-thread visibility of newly linked nodes |
| Role-reversed SPSC ring buffer (cached-index Lamport) | Node pool: consumer pushes popped nodes, producer pops reusable nodes |

### 1.2 Invariants and data flow

- Queue-empty condition: `head_->next == nullptr`.
- `head_` is consumer-private, `tail_` is producer-private. No other thread
  reads or writes them.
- `Node::next` is the only shared atomic. Producer does
  `tail_->next.store(node, release)`; consumer does
  `head_->next.load(acquire)`.

Producer (`emplace`), in order:

1. Take a `Node` from the pool, or allocate one. If from the pool, reset
   `node->next` to `nullptr`.
2. Placement-new `T` into `tail_->data`.
3. `tail_->next.store(node, release)`.
4. `tail_ = node`.

Consumer (`try_pop`), in order:

1. `next = head_->next.load(acquire)`; if `nullptr`, return `nullopt`.
2. Move-construct `T` from `head_->data`, then destroy `head_->data`.
3. Push the old `head_` into the pool (or delete it if the pool is full).
4. `head_ = next`.

Why this is safe:

- The data list and the pool never own the same `Node` at the same time.
  A node enters the pool only after it has been detached from the data list
  (`head_` has already advanced past it).
- A node taken from the pool by the producer cannot still be referenced by
  the data list: the consumer pushed it only after detaching it.
- `next` is reset on reuse, so an empty slot never looks non-empty to the
  consumer.

### 1.3 Node pool

The pool is itself an SPSC ring buffer, with roles reversed: the consumer is
the writer, the producer is the reader. It uses the same cached-index trick
as the main queue (`cache_head` / `cache_tail`) to avoid reading the peer's
index on every operation.

- Pool full when consumer returns a node → node is `delete`d.
- Pool empty when producer needs a node → `new Node` is allocated.
- Steady state (producer and consumer roughly balanced) → neither happens.

---

## 2. Usage constraints

### 2.1 Threading model (hard constraint)

- Exactly one thread calls `emplace()`.
- Exactly one **different** thread calls `try_pop()`.
- Constructor and destructor must not run concurrently with any producer or
  consumer. Join both threads before destroying the queue.

A second producer or consumer breaks every single-writer assumption and is
undefined behavior. PSSL cannot be "upgraded" to MPSC/MPMC. Single-threaded
use (same thread pushes and pops) may appear to work but is not guaranteed.

### 2.2 Capacity semantics

`Capacity` bounds only the number of idle `Node` objects in the pool. It is
**not** a queue-length limit.

- The queue itself is unbounded. If the producer outruns the consumer, the
  list grows without limit and memory usage grows with it.
- Backpressure is the caller's responsibility (external counter, semaphore,
  or a bounded ring buffer instead).
- `Capacity` must be a power of two.

### 2.3 API

`template <typename... Args> void emplace(Args&&... args)`

- Constructs `T` in place from the producer thread.
- Throws if `T`'s constructor throws or `new Node` throws `std::bad_alloc`.
  On exception the queue stays consistent: the reserved `Node` is recycled
  or deleted, `tail_` is not advanced.
- Not a `try_` API. No success flag is returned.

`std::optional<T> try_pop()`

- Called from the consumer thread.
- Returns `std::nullopt` if empty, otherwise moves the front element out.
- The returned optional owns the element. Its destructor runs on the
  consumer thread. For non-trivial `T`, that is where `T`'s internal
  buffers (if any) are freed. See §3.4.

General:

- Non-copyable, non-movable. Create in place.
- Not safe to destroy while a producer or consumer is still running.
- Not safe for multiple producers or multiple consumers.

---

## 3. Choosing `T`

### 3.1 Test environment

All numbers below were measured on:

- CPU: AMD Ryzen 9 7940H (8 cores / 16 threads, up to 5.26 GHz)
- OS: Arch Linux, kernel 7.2.6-zen2-1-zen
- Compiler / stdlib: GCC and libstdc++ from Arch (rolling)
- Producer and consumer pinned to two distinct physical cores with
  `taskset -c 0,1`
- Warm-up pass before timing; median of several runs

Numbers are indicative. Other CPUs, allocators, or stdlib versions will
differ.

### 3.2 Baseline

`T = size_t`, `Capacity = 1024`, steady state:

| Metric | Value |
|---|---|
| Producer | ~13–14 ns / element |
| Consumer | ~13–14 ns / element |
| `sys` time | essentially zero |
| `page-faults` | low hundreds |
| `cache-misses` | ~2 / element |

`sizeof(Node) = sizeof(std::atomic<Node*>) + sizeof(T)` plus alignment
padding. The sweet spot is small, trivially copyable / trivially
destructible `T`: integers, pointers, small PODs.

### 3.3 Cache-line footprint

A `Node` larger than 64 bytes spans multiple cache lines. For `T` larger
than roughly 120 bytes, every access touches more than one line, cache
utilization drops, and false sharing between the producer's and consumer's
views of the same node widens.

This is a performance cliff, not a correctness bug. For large `T`, prefer a
bounded ring buffer (`std::array<T, Cap>`) or a chunked structure.

### 3.4 Non-trivial `T` and cross-thread free

PSSL recycles `Node`, not `T`'s internal buffers. For `std::string`,
`std::vector`, or anything owning heap memory:

- Every `try_pop()` destroys a `T`, which may free memory.
- Every `emplace()` constructs a `T`, which may allocate.

Where that allocation/free happens matters a lot on glibc:

**Same-thread allocate / free (fast).** Consumer pre-builds or owns the
storage, producer only moves `T` into the queue, consumer destroys it on
pop. Measured:

| Case | Producer | Consumer |
|---|---|---|
| `std::string(8)` (SSO, no heap) | ~33 ns | ~40 ns |
| `std::string(45)` (heap, local free) | ~37 ns | ~48 ns |

The extra ~8 ns for the 45-char case is one local `malloc`/`free`.

**Cross-thread allocate / free (slow).** Producer builds the `std::string`,
consumer destroys it. glibc's per-thread arena forces a cross-thread free
that acquires the original arena lock and may enter the futex path.
Measured with `std::string(18)` (above the libstdc++ SSO limit of 15):

| Producer | Consumer | `sys` / `elapsed` |
|---|---|---|
| ~122 ns | ~182 ns | ~56% |

Perf profiles in this case are dominated by `operator new`, `_int_malloc`,
`_int_free`, `cfree`, `__lll_lock_wait_private`, and
`__lll_lock_wake_private` — the same failure mode that made the trivial-`T`
version slow before the node pool was added.

**Rule of thumb.** Allocate and free `T` on the same thread. In an SPSC
pipeline this usually means: consumer pre-builds or owns the storage,
producer only moves `T` into the queue, consumer destroys it on pop. If that
is not possible, pass a pointer-like handle (`std::unique_ptr<T>`,
`std::shared_ptr<T>`, `std::string_view` with external lifetime) so the
queue moves only the handle and the caller controls where the payload is
freed. A custom allocator or fixed-size `char` buffer is also viable if the
message size is bounded.

The queue will not and cannot solve cross-thread free for you. That is by
design.

---

## 4. Benchmarking notes

- **Warm up before timing.** First run is typically ~2x slower because the
  CPU is still ramping frequency and caches / TLB / branch predictors are
  cold. Observed for `size_t`: first run ~27 ns, later runs ~13 ns. Run at
  least one untimed pass and take the median of several timed runs.
- **Pin producer and consumer to different physical cores.** Avoid CPU 0
  (interrupt-heavy) and avoid SMT siblings of the same physical core.
- **Construct non-trivial `T` outside the timed region, or on the same
  thread that will destroy it.** Otherwise the measurement is dominated by
  cross-thread `malloc`/`free`, not by the queue.
- **`perf stat`'s `elapsed` can include fixed overhead** when the timed
  region is short. Prefer `std::chrono::steady_clock` inside the program
  over the actual producer / consumer loops; use `perf` for relative
  comparisons at large `N`.
- **`perf record` samples the whole process**, including setup before your
  timer starts. If `operator new` / `malloc` tops the profile, check
  whether it is in the timed region or in payload construction before
  timing begins.

---

## 5. When not to use PSSL

- **Multiple producers or consumers.** Use MPSC/MPMC or external locking.
  PSSL cannot be adapted.
- **`T` is large (> a few hundred bytes).** Use a bounded ring buffer or a
  chunked structure. Per-node pointer chasing and cache-line footprint
  dominate.
- **`T` has per-element heap allocation that must cross threads.** Arrange
  same-thread allocate/free (§3.4), use a bounded ring buffer of `T`, or
  pass pointer-like handles.
- **Need a capacity limit / backpressure.** PSSL is unbounded by design.
- **Need strictly bounded worst-case latency.** Heap-scattered nodes have
  unbounded worst-case cache misses. A contiguous bounded ring buffer is
  more predictable.
- **Single-threaded use.** Use `std::vector` or `std::deque`. The atomics
  are pure overhead.

---

## 6. Correctness status

Sentinel + atomic `next` + single-writer `head_`/`tail_` + role-reversed
node pool is a sound SPSC design. Verified with ASan and by manual
reasoning over empty / single-element / pool-full / pool-empty /
constructor-throw / destructor paths.
