# nlqueue

[English](./README.en.md) | **中文**

一个实验性质的 C++20 header-only 无锁队列集合，包含四个 SPSC / MPSC / MPMC 实现，各自围绕不同的设计取舍。

> **声明**
>
> - 这是一个**个人实验项目**，用于学习和探索 C++ 无锁队列的设计取舍，**不是生产可用的通用容器库**。
> - 队列算法与数据结构的**核心实现由本人手写**。
> - **单元测试**、**benchmark 代码** 与 **本 README** 由 **AI 辅助生成与润色**。
> - 源码中的 API 契约注释（`@brief` / `@param` / `@return` / `@note`）由 **AI 协助规范**，非手写注释。

---

## 这个库是什么、不是什么

**是**：四个无锁队列的参考实现（见下表），带系统化 benchmark（原始数据在 `res.log`），**Header-only**，`#include` 即可使用。

**不是**：不是 `std::queue` 的 drop-in 替代品（无迭代器、无完整异常安全保证）；不是生产就绪的（无 ABI/API 承诺）；不是万能 MPMC 方案（`is_empty`/`is_full`/`size` 只是快照）；不是低延迟银弹（数据来自特定机器与编译器，且**未绑核**）。

---

## 快速开始

```bash
git clone git@github.com:herry-luris/nlqueue
cd nlqueue

cmake -B build -G Ninja -DCMAKE_ENABLE_TYPE=Release
cmake --build build

ctest --test-dir build --output-on-failure

# benchmark（推荐绑核）
taskset -c 0,1 ./build/benchmarks/{pssl,lamport,vyukov}_bench
```

作为 header-only 库使用：

```cmake
add_subdirectory(nlqueue)
target_link_libraries(my_app PRIVATE nlqueue)
```

```cpp
#include "pssl.hpp"     // 或 "lamport.hpp" / "vyukov.hpp"
```

最小示例：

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

## 队列总览

| 队列 | 并发 | 容量 | `T` 要求 | 稳态分配 | 典型场景 |
|---|---|---|---|---|---|
| `PooledSentinelSpscList<T, Cap>` | SPSC | 无界 | `nothrow_move_constructible && nothrow_move_assignable` | 零 Node 分配 | 负载不可预测、`T` 小、消费者拥有 payload |
| `LamportQueue<T, N>` | SPSC | 有界 `N` | `nothrow_move_constructible` | 无（预分配） | 硬实时、`T` 小、容量已知 |
| `VyukovMpmc<T, N=1024>` | MPMC | 有界 `N` | `nothrow_move_constructible && nothrow_move_assignable` | 无（预分配） | 多生产者 / 多消费者 |
| `VyukovMpsc<T, N=1024>` | MPSC | 有界 `N` | `nothrow_move_constructible && nothrow_move_assignable` | 无（预分配） | 多生产者 / 单消费者 |

**如何选**：

- 并发模型：SPSC → `LamportQueue`（容量已知）或 `PooledSentinelSpscList`（容量未知）；MPSC → `VyukovMpsc`；MPMC → `VyukovMpmc`
- `T`：`size_t`/指针/小 POD 首选 `LamportQueue`；`std::string` 堆分配（>15 字符）避开 `LamportQueue`；大 `T`（>120 字节）避开链表队列；持有堆内存的 `T` 遵守"同线程分配/同线程释放"
- 延迟：`LamportQueue`（~2.77 ns）< `VyukovMpmc`/`VyukovMpsc` SPSC（~15.6 ns）< `PooledSentinelSpscList`（~27 ns）

---

## 构建与测试

**CMake 选项**：`NLQUEUE_ENABLE_TESTS`（默认 ON）、`NLQUEUE_ENABLE_BENCHMARKS`（默认 ON）、`NLQUEUE_ENABLE_ASAN`（默认 ON，为测试目标启用 ASan + UBSan）。

```bash
cmake -B build -G Ninja \
    -DCMAKE_ENABLE_TYPE=Release \
    -DNLQUEUE_ENABLE_TESTS=ON \
    -DNLQUEUE_ENABLE_BENCHMARKS=ON \
    -DNLQUEUE_ENABLE_ASAN=OFF
```

**测试覆盖**：

- `tests/pssl.cpp` — `emplace`/`try_pop`、FIFO 顺序、节点复用、SPSC 并发（trivial 与 non-trivial `T`）
- `tests/lamport.cpp` — 单元素、回绕、批量、`try_pop_till_empty`、SPSC 并发
- `tests/vyukov.cpp` — Mpmc 单元素/`try_push` 重载/批量/快照/SPSC+MPMC 并发；Mpsc 单元素/批量/MPSC 并发

**Benchmark** 使用 `-O2 -DNDEBUG` 构建，未启用 ASan。

---

## 性能数据

来自 `res.log`。测试环境：AMD Ryzen 9 7940H（Zen 4，8C/16T）、Arch Linux x86_64、GCC 15.x（C++20）、libstdc++、`std::chrono::steady_clock`。**CPU 亲和性未强制绑定**（benchmark 仅打印提示），数据含调度抖动，**仅作相对比较**。复现绑核数据：`taskset -c 0,1 ./build/benchmarks/<name>_bench`。

### 单元素延迟（ns/元素）

| 队列 / `T` | 生产者 | 消费者 |
|---|---|---|
| `LamportQueue<size_t, 4096>` | **2.77** | **2.78** |
| `LamportQueue<std::string(8), 4096>` | 30.29 | 30.33 |
| `LamportQueue<std::string(45), 4096>` | 85.56 | 85.65 |
| `PooledSentinelSpscList<size_t>` | 27.06 | 27.07 |
| `PooledSentinelSpscList<std::string(8)>` | 35.43 | 36.23 |
| `PooledSentinelSpscList<std::string(45)>` | 38.65 | 47.02 |
| `VyukovMpmc<size_t, 4096>`（SPSC） | 15.56 | 15.56 |
| `VyukovMpmc<std::string(8), 4096>`（SPSC） | 20.19 | 20.25 |
| `VyukovMpmc<std::string(45), 4096>`（SPSC） | 34.76 | 34.84 |

### 批量与 MPMC（ns/元素）

| 场景 | 结果 |
|---|---|
| `LamportQueue<size_t>` bulk（batch 32） | **1.84** |
| `VyukovMpmc<size_t>` bulk SPSC（batch 8 / 32） | 8.08 / 6.01 |
| `VyukovMpmc<size_t>` 2P+2C 聚合 | 82.35 |
| `VyukovMpmc<size_t>` 4P+4C 聚合 | 118.76 |

### 数据解读

- `LamportQueue<size_t>` 2.77 ns 接近 SPSC 下界（单写者、缓存索引、无 CAS）
- `VyukovMpmc` SPSC 比 `LamportQueue` 慢约 5.6 倍（单生产者仍需 CAS）
- `PooledSentinelSpscList<size_t>` 慢约 10 倍（指针追逐），换来无界容量与稳态零分配
- `std::string(8)` 比 `size_t` 慢 2～11 倍（32 字节 SSO 缓冲拷贝）
- MPMC 聚合远高于 SPSC（`tail_`/`head_` CAS 争用）

---

## 环境要求

**C++20**（`std::span`、`std::construct_at`、`std::is_nothrow_move_constructible_v`），GCC 13+ 或 Clang 16+，CMake ≥ 3.20，无测试框架依赖（使用 `tests/test_helper.hpp` 中的宏）。

**平台**：Linux x86-64 / Windows（未在 macOS / ARM 上验证）。

**未验证组合**：MSVC、libc++、ARM64、32 位、交叉编译。请先在目标平台跑 `ctest` 和 benchmark。

---

## 已知限制

按严重程度排序：

1. **`try_push_bulk` 无运行时异常路径**：`static_assert` 强制 `T` 为 nothrow-movable，异常路径编译期不可达
2. **所有队列都要求 nothrow-movable 的 `T`**：`static_assert` 强制，不是建议
3. **PSSL 不解决跨线程 `free`**：`T` 持有堆内存时，生产者和消费者须在同线程分配/释放，否则 glibc per-arena lock 会慢一个数量级。或用 `unique_ptr` / `string_view`
4. **PSSL 无界**：生产者快于消费者会无限增长，背压由调用方负责
5. **PSSL 的 `Node` > 64 字节跨 cache line**：对 `T` > 约 120 字节是性能悬崖，非正确性问题
6. **快照 API**：`is_empty`/`is_full`/`size` 读共享 atomic 立即过期，并发下可能瞬态为负，不要用于正确性判断
7. **`try_pop_bulk` 每次返回新 `std::vector`**：每次一次分配
8. **VyukovMpmc/Mpsc 析构函数**会通过 `delete[] cells_` 销毁剩余元素，无需手动 drain
9. **`VyukovMpsc` 只允许一个消费者线程**：多消费者是未定义行为，改用 `VyukovMpmc`
10. **无 ABI/API 稳定性承诺**：实验性库
11. **无完整异常安全保证**：除 PSSL 的 `emplace` 外，异常路径行为未定义或有限
