cmake_minimum_required(VERSION 3.24)
project(publisher_maintainer_examples LANGUAGES C)

find_package(publisher CONFIG REQUIRED)
foreach(example IN ITEMS import verify)
	add_executable(maintainer-${example} ${example}.c common.c)
	target_link_libraries(maintainer-${example} PRIVATE publisher::publisher)
	set_target_properties(maintainer-${example} PROPERTIES
		C_STANDARD 11 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
	if(MINGW)
		target_link_options(maintainer-${example} PRIVATE -municode)
	endif()
endforeach()
