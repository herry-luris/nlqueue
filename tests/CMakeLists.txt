function(nlqueue_add_test name file)
	add_executable(${name} ${file})
	target_link_libraries(${name} PRIVATE nlqueue)
	if (NLQUEUE_ENABLE_ASAN)
		target_compile_options(${name}
			PRIVATE -g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer)
		target_link_options(${name} PRIVATE -fsanitize=address,undefined)
	endif()
	add_test(NAME ${name} COMMAND ${name})
endfunction()

nlqueue_add_test(test_pssl ${CMAKE_CURRENT_SOURCE_DIR}/pssl.cpp)
nlqueue_add_test(test_lamport ${CMAKE_CURRENT_SOURCE_DIR}/lamport.cpp)
nlqueue_add_test(test_vyukov ${CMAKE_CURRENT_SOURCE_DIR}/vyukov.cpp)
