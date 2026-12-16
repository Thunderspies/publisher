add_executable(publisher_c11_consumer c11.c)
target_link_libraries(publisher_c11_consumer PRIVATE publisher::publisher)
set_target_properties(publisher_c11_consumer PROPERTIES
	C_STANDARD 11 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)

add_executable(publisher_cpp17_consumer cpp17.cpp)
target_link_libraries(publisher_cpp17_consumer PRIVATE publisher::publisher)
set_target_properties(publisher_cpp17_consumer PROPERTIES
	CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)

set(maintainer_source "${PROJECT_SOURCE_DIR}/examples/maintainer")
foreach(example IN ITEMS import verify)
	add_executable(maintainer_${example}
		"${maintainer_source}/${example}.c"
		"${maintainer_source}/common.c")
	target_link_libraries(maintainer_${example} PRIVATE publisher::publisher)
	set_target_properties(maintainer_${example} PROPERTIES
		OUTPUT_NAME "maintainer-${example}"
		C_STANDARD 11 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
	if(MINGW)
		target_link_options(maintainer_${example} PRIVATE -municode)
	endif()
endforeach()

add_test(NAME consumer_c11 COMMAND publisher_c11_consumer)
add_test(NAME consumer_cpp17 COMMAND publisher_cpp17_consumer)
add_test(NAME consumer_maintainer
	COMMAND "${CMAKE_COMMAND}"
		"-DPUBLISHER_IMPORT=$<TARGET_FILE:maintainer_import>"
		"-DPUBLISHER_VERIFY=$<TARGET_FILE:maintainer_verify>"
		"-DPUBLISHER_CLI=$<TARGET_FILE:publisher_cli>"
		"-DPUBLISHER_EXAMPLE_ROOT=${CMAKE_CURRENT_BINARY_DIR}/maintainer"
		-P "${CMAKE_CURRENT_SOURCE_DIR}/maintainer.cmake")
add_test(NAME consumer_installed
	COMMAND "${CMAKE_COMMAND}"
		"-DPUBLISHER_BUILD=${PROJECT_BINARY_DIR}"
		"-DPUBLISHER_CLI=$<TARGET_FILE:publisher_cli>"
		"-DPUBLISHER_SOURCE=${CMAKE_CURRENT_SOURCE_DIR}"
		"-DPUBLISHER_CONFIG=$<CONFIG>"
		"-DPUBLISHER_GENERATOR=${CMAKE_GENERATOR}"
		"-DPUBLISHER_GENERATOR_PLATFORM=${CMAKE_GENERATOR_PLATFORM}"
		"-DPUBLISHER_GENERATOR_TOOLSET=${CMAKE_GENERATOR_TOOLSET}"
		"-DPUBLISHER_GENERATOR_INSTANCE=${CMAKE_GENERATOR_INSTANCE}"
		"-DPUBLISHER_C_COMPILER=${CMAKE_C_COMPILER}"
		"-DPUBLISHER_CXX_COMPILER=${CMAKE_CXX_COMPILER}"
		"-DPUBLISHER_C_FLAGS=${CMAKE_C_FLAGS}"
		"-DPUBLISHER_CXX_FLAGS=${CMAKE_CXX_FLAGS}"
		"-DPUBLISHER_EXE_LINKER_FLAGS=${CMAKE_EXE_LINKER_FLAGS}"
		-P "${CMAKE_CURRENT_SOURCE_DIR}/installed.cmake")
set_tests_properties(consumer_c11 consumer_cpp17 consumer_maintainer
	consumer_installed
	PROPERTIES LABELS unit)

if(WIN32)
	add_custom_command(TARGET publisher_c11_consumer POST_BUILD
		COMMAND "${CMAKE_COMMAND}" -E copy_if_different
			$<TARGET_FILE:publisher>
			$<TARGET_FILE_DIR:publisher_c11_consumer>)
	add_custom_command(TARGET publisher_cpp17_consumer POST_BUILD
		COMMAND "${CMAKE_COMMAND}" -E copy_if_different
			$<TARGET_FILE:publisher>
			$<TARGET_FILE_DIR:publisher_cpp17_consumer>)
	foreach(example IN ITEMS import verify)
		add_custom_command(TARGET maintainer_${example} POST_BUILD
			COMMAND "${CMAKE_COMMAND}" -E copy_if_different
				$<TARGET_FILE:publisher>
				$<TARGET_FILE_DIR:maintainer_${example}>)
	endforeach()
endif()
