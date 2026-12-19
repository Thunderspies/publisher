find_package(Threads REQUIRED)
add_library(launcher_core STATIC install.cpp state.cpp source.cpp archive.cpp
	platform.cpp packed.cpp pool.cpp transaction.cpp loose_resume.cpp
	index.cpp catalog.cpp process.cpp retention.cpp overlay.cpp)
target_include_directories(launcher_core PUBLIC
	"${PROJECT_SOURCE_DIR}/include")
target_link_libraries(launcher_core PUBLIC publisher_read yyjson
	PRIVATE piggle::piggle mbedcrypto zlib-ng Threads::Threads
	CURL::libcurl)
set(piggle_hogg "${CPM_PACKAGE_piggle_SOURCE_DIR}/include/piggle/hogg.h")
if(EXISTS "${piggle_hogg}")
	set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
		"${piggle_hogg}")
	file(STRINGS "${piggle_hogg}" piggle_session
		REGEX "PG_API.*pg_hogg_batch_open_named_session")
	file(STRINGS "${piggle_hogg}" piggle_views
		REGEX "^#define PG_HOGG_RETAINED_VIEWS")
	if(piggle_views)
		target_compile_definitions(launcher_core PUBLIC
			PL_PIGGLE_RETENTION=1)
	endif()
	if(piggle_session)
		target_compile_definitions(launcher_core PRIVATE
			PL_PIGGLE_SESSION=1)
	endif()
endif()
if(UNIX)
	target_compile_definitions(launcher_core PRIVATE _FILE_OFFSET_BITS=64)
endif()
if(MSVC)
	target_compile_options(launcher_core PRIVATE /W4 /utf-8)
	target_compile_definitions(launcher_core PRIVATE _CRT_SECURE_NO_WARNINGS)
else()
	target_compile_options(launcher_core PRIVATE -Wall -Wextra -Wpedantic
		-fno-exceptions -fno-rtti)
endif()
