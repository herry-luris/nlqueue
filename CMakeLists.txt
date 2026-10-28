cmake_minimum_required(VERSION 3.20)

project(nlqueue LANGUAGES CXX)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

option(NLQUEUE_ENABLE_TEST  "build unit test" ON)
option(NLQUEUE_ENABLE_BENCHMARKS "build benchmarks" ON)
option(NLQUEUE_ENABLE_ASAN  "enable address sanitizer for test" ON)

add_library(nlqueue INTERFACE)
target_include_directories(nlqueue INTERFACE 
	${CMAKE_CURRENT_SOURCE_DIR}/include)
target_compile_features(nlqueue INTERFACE cxx_std_20)

if (NLQUEUE_ENABLE_TEST)
	enable_testing()
	add_subdirectory(tests)
endif()

if (NLQUEUE_ENABLE_BENCHMARKS)
	add_subdirectory(benchmarks)
endif()
