cmake_minimum_required(VERSION 3.24)
project(publisher VERSION 1.0.0 LANGUAGES C CXX)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

include(CTest)
option(BUILD_UNIT_TESTS "Build GoogleTest unit tests" ON)
option(BUILD_ACCEPTANCE_TESTS "Build Cucumber acceptance tests" OFF)
option(PUBLISHER_BUILD_GUI "Include the desktop interfaces" OFF)
option(PUBLISHER_PORTABLE "Statically link distribution runtimes" OFF)
option(PUBLISHER_WINDOWS_INSTALLER "Enable the Windows launcher installer" OFF)
set(PUBLISHER_LAUNCHER_DEFAULT_INDEX_URL "" CACHE STRING
	"Default HTTP(S) index URL for new desktop launcher users")
set(PUBLISHER_GUI_DEFAULT_BASE_RELEASE "" CACHE STRING
	"Default release name or local release file for new GUI drafts")

if(NOT PUBLISHER_LAUNCHER_DEFAULT_INDEX_URL STREQUAL "")
	string(FIND "${PUBLISHER_LAUNCHER_DEFAULT_INDEX_URL}" "\\" index_backslash)
	if(NOT PUBLISHER_LAUNCHER_DEFAULT_INDEX_URL MATCHES
		"^[Hh][Tt][Tt][Pp][Ss]?://[^/?# \t\r\n][^ \t\r\n]*$" OR
	   NOT index_backslash EQUAL -1)
		message(FATAL_ERROR
			"PUBLISHER_LAUNCHER_DEFAULT_INDEX_URL must be an HTTP(S) URL")
	endif()
endif()
if(PUBLISHER_WINDOWS_INSTALLER AND
	(NOT WIN32 OR NOT PUBLISHER_BUILD_GUI OR NOT PUBLISHER_PORTABLE))
	message(FATAL_ERROR
		"The launcher installer requires a portable Windows GUI build")
endif()

if(PUBLISHER_PORTABLE AND MSVC)
	set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
endif()
if(PUBLISHER_PORTABLE AND MINGW)
	include(CheckCCompilerFlag)
	include(CheckCXXCompilerFlag)
	check_c_compiler_flag(-Oz publisher_c_has_oz)
	check_cxx_compiler_flag(-Oz publisher_cxx_has_oz)
	set(publisher_size_optimization -Os)
	if(publisher_c_has_oz AND publisher_cxx_has_oz)
		set(publisher_size_optimization -Oz)
	endif()
	add_compile_options(
		"$<$<CONFIG:Release>:${publisher_size_optimization};-ffunction-sections;-fdata-sections>")
	if(NOT DEFINED CMAKE_INTERPROCEDURAL_OPTIMIZATION AND
		NOT DEFINED CMAKE_INTERPROCEDURAL_OPTIMIZATION_RELEASE)
		include(CheckIPOSupported)
		check_ipo_supported(RESULT publisher_release_ipo LANGUAGES C CXX)
		if(publisher_release_ipo)
			set(CMAKE_INTERPROCEDURAL_OPTIMIZATION_RELEASE ON)
		endif()
	endif()
endif()

include(GNUInstallDirs)
include(CMakePackageConfigHelpers)
if(PUBLISHER_BUILD_GUI)
	set(publisher_gui_notices
		"${CMAKE_CURRENT_BINARY_DIR}/third-party-notices.txt")
endif()
add_subdirectory(cmake/dependencies EXCLUDE_FROM_ALL)
add_subdirectory(src)
add_subdirectory(launcher)
if(PUBLISHER_BUILD_GUI)
	add_subdirectory(gui)
endif()
add_subdirectory(cli)
if(WIN32 AND PUBLISHER_BUILD_GUI AND PUBLISHER_PORTABLE)
	add_subdirectory(cmake/windows-installer)
endif()

if(BUILD_TESTING AND (BUILD_UNIT_TESTS OR BUILD_ACCEPTANCE_TESTS))
	if(BUILD_ACCEPTANCE_TESTS)
		include(cmake/AcceptancePrerequisites.cmake)
	endif()
	add_subdirectory(tests)
	if(BUILD_UNIT_TESTS)
		add_subdirectory(tests/consumers)
	endif()
endif()

install(TARGETS publisher publisher_cli EXPORT publisherTargets
	ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
	LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
	RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(TARGETS publisher_launcher
	RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
if(PUBLISHER_BUILD_GUI)
	install(FILES "${publisher_gui_notices}"
		DESTINATION "${CMAKE_INSTALL_DOCDIR}")
endif()
install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
set(publisher_package_dir "${CMAKE_INSTALL_LIBDIR}/cmake/publisher")
configure_package_config_file(cmake/publisherConfig.cmake.in
	"${CMAKE_CURRENT_BINARY_DIR}/publisherConfig.cmake"
	INSTALL_DESTINATION "${publisher_package_dir}")
write_basic_package_version_file(
	"${CMAKE_CURRENT_BINARY_DIR}/publisherConfigVersion.cmake"
	VERSION ${PROJECT_VERSION} COMPATIBILITY SameMajorVersion)
install(EXPORT publisherTargets NAMESPACE publisher::
	DESTINATION "${publisher_package_dir}")
install(FILES "${CMAKE_CURRENT_BINARY_DIR}/publisherConfig.cmake"
	"${CMAKE_CURRENT_BINARY_DIR}/publisherConfigVersion.cmake"
	DESTINATION "${publisher_package_dir}")
