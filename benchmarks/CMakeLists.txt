function(nlqueue_add_benchmark name file)
	add_executable(${name} ${file})
	target_link_libraries(${name} PRIVATE nlqueue)
	target_compile_options(${name} PRIVATE  -O2 -DNDEBUG)
endfunction()

nlqueue_add_benchmark(bench_pssl ${CMAKE_CURRENT_SOURCE_DIR}/pssl.cpp)
nlqueue_add_benchmark(bench_lamport ${CMAKE_CURRENT_SOURCE_DIR}/lamport.cpp)
nlqueue_add_benchmark(bench_vyukov ${CMAKE_CURRENT_SOURCE_DIR}/vyukov.cpp)
