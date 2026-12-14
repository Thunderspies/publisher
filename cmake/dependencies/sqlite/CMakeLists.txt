CPMAddPackage(
	NAME PublisherSQLite
	VERSION 3.54.1
	URL https://sqlite.org/2026/sqlite-amalgamation-3540100.zip
	URL_HASH SHA3_256=92281c86e2957f9b9305890f9ac04204caa7b677cc868dc326d942689df28e30
	DOWNLOAD_ONLY YES
)
add_library(publisher_sqlite STATIC "${PublisherSQLite_SOURCE_DIR}/sqlite3.c")
set_target_properties(publisher_sqlite PROPERTIES
	POSITION_INDEPENDENT_CODE ON)
target_include_directories(publisher_sqlite PUBLIC
	"${PublisherSQLite_SOURCE_DIR}")
find_package(Threads REQUIRED)
target_link_libraries(publisher_sqlite PRIVATE Threads::Threads
	${CMAKE_DL_LIBS})
if(UNIX)
	target_link_libraries(publisher_sqlite PRIVATE m)
endif()
