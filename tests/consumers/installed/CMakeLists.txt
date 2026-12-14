cmake_minimum_required(VERSION 3.24)
project(publisher_consumer LANGUAGES C CXX)
find_package(publisher CONFIG REQUIRED)
add_executable(c11 ../c11.c)
set_target_properties(c11 PROPERTIES
	C_STANDARD 11 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
target_link_libraries(c11 PRIVATE publisher::publisher)
add_executable(cpp17 ../cpp17.cpp)
set_target_properties(cpp17 PROPERTIES
	CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_link_libraries(cpp17 PRIVATE publisher::publisher)

foreach(example IN ITEMS import verify)
	add_executable(maintainer_${example}
		"${CMAKE_CURRENT_LIST_DIR}/../../../examples/maintainer/${example}.c"
		"${CMAKE_CURRENT_LIST_DIR}/../../../examples/maintainer/common.c")
	set_target_properties(maintainer_${example} PROPERTIES
		OUTPUT_NAME "maintainer-${example}"
		C_STANDARD 11 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
	target_link_libraries(maintainer_${example} PRIVATE publisher::publisher)
	if(MINGW)
		target_link_options(maintainer_${example} PRIVATE -municode)
	endif()
endforeach()
