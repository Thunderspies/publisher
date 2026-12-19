set(publisher_read_sources platform.cpp format.cpp fingerprint.cpp storage.cpp
	packed_read.cpp)
set(publisher_authoring_sources capture.cpp workspace.cpp tree.cpp
	repository.cpp pack_authoring.cpp)
add_library(publisher SHARED ${publisher_read_sources}
	${publisher_authoring_sources})
add_library(publisher::publisher ALIAS publisher)
target_include_directories(publisher PUBLIC
	$<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/include>
	$<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>)
target_compile_definitions(publisher PUBLIC PUBLISHER_SHARED
	PRIVATE PUBLISHER_BUILD)
target_link_libraries(publisher PRIVATE yyjson CURL::libcurl mbedcrypto
	zlib-ng publisher_sqlite piggle::piggle)
set_target_properties(publisher PROPERTIES VERSION ${PROJECT_VERSION}
	SOVERSION 0 CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON)
if(UNIX)
	target_compile_definitions(publisher PRIVATE _FILE_OFFSET_BITS=64)
endif()

# The executable has its own core without Windows DLL import/export flags.
# Keep the installed shared SDK and its dependency boundary unchanged.
add_library(publisher_read STATIC ${publisher_read_sources} ../cli/log.cpp)
target_link_libraries(publisher_read PRIVATE yyjson CURL::libcurl
	mbedcrypto zlib-ng)
add_library(publisher_static STATIC ${publisher_authoring_sources})
target_link_libraries(publisher_static PRIVATE publisher_read yyjson
	CURL::libcurl mbedcrypto zlib-ng publisher_sqlite piggle::piggle)
foreach(target IN ITEMS publisher_read publisher_static)
	target_include_directories(${target} PUBLIC
		"${PROJECT_SOURCE_DIR}/include")
	if(UNIX)
		target_compile_definitions(${target} PRIVATE _FILE_OFFSET_BITS=64)
	endif()
	if(MSVC)
		target_compile_options(${target} PRIVATE /W4 /utf-8)
		target_compile_definitions(${target} PRIVATE _CRT_SECURE_NO_WARNINGS)
	else()
		target_compile_options(${target} PRIVATE -Wall -Wextra
			-Wpedantic -fno-exceptions -fno-rtti)
	endif()
endforeach()

if(UNIX AND NOT APPLE)
	target_link_options(publisher PRIVATE "LINKER:--exclude-libs,ALL")
endif()
if(MSVC)
	target_compile_options(publisher PRIVATE /W4 /utf-8)
	target_compile_definitions(publisher PRIVATE _CRT_SECURE_NO_WARNINGS)
else()
	target_compile_options(publisher PRIVATE -Wall -Wextra -Wpedantic
		-fno-exceptions -fno-rtti)
endif()
