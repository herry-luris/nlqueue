#include "pssl.hpp"
#include <cassert>
#include <thread>
#include <iostream>
#include <vector>

class Timer {
  public:
    Timer() = default;
    void start() noexcept { now_ = std::chrono::steady_clock::now(); }
    size_t stop() const noexcept { return (std::chrono::steady_clock::now() - now_).count(); }

  private:
    std::chrono::steady_clock::time_point now_{std::chrono::steady_clock::now()};
};

void test_int() {
    nlqueue::PooledSentinelSpscList<size_t> ls{};
    ls.emplace(4ull);
    ls.try_pop();
    const size_t N = 10000000;
    auto productor = std::thread{[&]() {
        Timer timer{};
        for (size_t i = 0; i < N; ++i) {
            ls.emplace(i);
        }
        std::cout << "\nProductor: " << timer.stop() / static_cast<double>(N) << "ns\n";
    }};

    Timer timer{};
    size_t i = 0;
    while (i < N) {
        auto res = ls.try_pop();
        if (res.has_value()) {
            // std::cout << res.value() << '\t';
            i++;
        }
    }
    std::cout << "\nConsumer: " << timer.stop() / static_cast<double>(N) << "ns\n";

    if (productor.joinable()) {
        productor.join();
    }

}

void test_string(size_t n) {
    nlqueue::PooledSentinelSpscList<std::string> ls{};
    const size_t N = 1000000;
    std::vector<std::string> str(N, std::string('-', n));
    auto productor = std::thread{[&, str = std::move(str)]() mutable {
        Timer timer{};
        for (size_t i = 0; i < N; ++i) {
            // ls.emplace(std::move(str[i]));
            ls.emplace(str[i]);
        }
        std::cout << "Productor: " << timer.stop() / static_cast<double>(N) << "ns\n";
    }};

    Timer timer{};
    size_t i = 0;
    while (i < N) {
        auto res = ls.try_pop();
        if (res.has_value()) {
            i++;
        }
    }
    std::cout << "Consumer: " << timer.stop() / static_cast<double>(N) << "ns\n";

    if (productor.joinable()) {
        productor.join();
    }
	std::cout << "Delete Count: " << ls.delete_count() << '\n';
	std::cout << "New Count: " << ls.new_count() << '\n';
}
#define Wrapper(name, ...)                                                                         \
    std::cout << #name "(" #__VA_ARGS__ ")....\n";                                                 \
    name(__VA_ARGS__);                                                                             \
    std::cout << #name "(" #__VA_ARGS__ ")end\n\n";

int main() {
    // Wrapper(test_int);
    Wrapper(test_string, 8);
    Wrapper(test_string, 8);
    // Wrapper(test_string, 18);
    // Wrapper(test_string, 45);
    return 0;
}
