#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string_view>

namespace nlbench {

class Timer {
  public:
    void start() noexcept { now_ = std::chrono::steady_clock::now(); }

    std::uint64_t stop_ns() const noexcept {
        return static_cast<std::uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(
                std::chrono::steady_clock::now() - now_)
                .count());
    }

  private:
    std::chrono::steady_clock::time_point now_{std::chrono::steady_clock::now()};
};

inline void print_header(std::string_view name) {
    std::cout << "\n=== " << name << " ===\n";
}

inline void print_result(std::string_view label, std::uint64_t total_ns,
                         std::size_t n) {
    const double per_elem = static_cast<double>(total_ns) / static_cast<double>(n);
    std::cout << "  " << label << ": " << per_elem << " ns/element"
              << "  (" << static_cast<double>(total_ns) / 1'000'000.0 << " ms total, " << n
              << " elements)\n";
}

inline void print_note() {
    std::cout << "  (pin producer/consumer to distinct physical cores with"
              << " taskset for meaningful numbers)\n";
}

} // namespace nlbench
