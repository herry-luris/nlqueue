cmake_minimum_required(VERSION 3.20)

project(nlqueue LANGUAGES CXX)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

add_library(nlqueue INTERFACE)
target_include_directories(nlqueue INTERFACE ./include)
target_compile_features(nlqueue INTERFACE cxx_std_20)

add_subdirectory(tests)
