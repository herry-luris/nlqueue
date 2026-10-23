add_executable(pssl_test ./pssl_test.cpp)
target_link_libraries(pssl_test PRIVATE nlqueue)
# target_compile_options(spsc PRIVATE -g -fsanitize=address -fno-omit-frame-pointer)
# target_link_options(spsc PRIVATE -fsanitize=address)
