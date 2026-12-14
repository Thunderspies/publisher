add_test(NAME cli_workflow
	COMMAND "${CMAKE_COMMAND}"
		"-DPUBLISHER_CLI=$<TARGET_FILE:publisher_cli>"
		"-DPUBLISHER_TEST_ROOT=${CMAKE_CURRENT_BINARY_DIR}/workspace"
		-P "${CMAKE_CURRENT_SOURCE_DIR}/workflow.cmake")
set_tests_properties(cli_workflow PROPERTIES LABELS unit)

add_test(NAME cli_packed_repository
	COMMAND "${CMAKE_COMMAND}"
		"-DPUBLISHER_CLI=$<TARGET_FILE:publisher_cli>"
		"-DPUBLISHER_LAUNCHER=$<TARGET_FILE:publisher_launcher>"
		"-DPUBLISHER_TEST_ROOT=${CMAKE_CURRENT_BINARY_DIR}/packed-layers"
		-P "${CMAKE_CURRENT_SOURCE_DIR}/packed_repository.cmake")
set_tests_properties(cli_packed_repository PROPERTIES LABELS unit)

add_test(NAME cli_snapshot_placement
	COMMAND "${CMAKE_COMMAND}"
		"-DPUBLISHER_CLI=$<TARGET_FILE:publisher_cli>"
		"-DPUBLISHER_TEST_ROOT=${CMAKE_CURRENT_BINARY_DIR}/placement"
		-P "${CMAKE_CURRENT_SOURCE_DIR}/snapshot_placement.cmake")
set_tests_properties(cli_snapshot_placement PROPERTIES LABELS unit)

add_executable(cli_progress progress.cpp ../../cli/progress.cpp)
target_include_directories(cli_progress PRIVATE "${PROJECT_SOURCE_DIR}/include")
target_link_libraries(cli_progress PRIVATE GTest::gtest)
add_test(NAME cli_progress COMMAND cli_progress)
set_tests_properties(cli_progress PROPERTIES LABELS unit)

find_package(Threads REQUIRED)
add_executable(cli_interrupt interrupt.cpp)
target_link_libraries(cli_interrupt PRIVATE publisher::publisher
	Threads::Threads publisher_sqlite)
if(MINGW)
	target_link_options(cli_interrupt PRIVATE -municode)
endif()
if(WIN32)
	target_link_libraries(cli_interrupt PRIVATE ws2_32)
	add_custom_command(TARGET cli_interrupt POST_BUILD
		COMMAND "${CMAKE_COMMAND}" -E copy_if_different
			$<TARGET_FILE:publisher> $<TARGET_FILE_DIR:cli_interrupt>)
endif()
add_test(NAME cli_interrupt
	COMMAND cli_interrupt $<TARGET_FILE:publisher_cli>)
set_tests_properties(cli_interrupt PROPERTIES LABELS unit TIMEOUT 30)

add_executable(launcher_archive launcher_archive.cpp)
target_link_libraries(launcher_archive PRIVATE launcher_core GTest::gtest
	piggle::piggle mbedcrypto zlib-ng)
add_test(NAME launcher_archive COMMAND launcher_archive)
set_tests_properties(launcher_archive PROPERTIES LABELS unit)

add_executable(launcher_install launcher_install.cpp)
target_link_libraries(launcher_install PRIVATE launcher_core publisher_static
	GTest::gtest)
get_target_property(launcher_definitions launcher_core COMPILE_DEFINITIONS)
if("PL_PIGGLE_SESSION=1" IN_LIST launcher_definitions)
	target_compile_definitions(launcher_install PRIVATE PL_PIGGLE_SESSION=1)
	target_link_libraries(launcher_install PRIVATE piggle::piggle)
endif()
if(WIN32)
	target_link_libraries(launcher_install PRIVATE ws2_32)
endif()
add_test(NAME launcher_install COMMAND launcher_install)
set_tests_properties(launcher_install PROPERTIES LABELS unit)

add_executable(launcher_platform launcher_platform.cpp)
target_link_libraries(launcher_platform PRIVATE launcher_core GTest::gtest_main)
target_link_libraries(launcher_platform PRIVATE yyjson)
if(WIN32)
	target_link_libraries(launcher_platform PRIVATE ws2_32)
endif()
add_test(NAME launcher_platform COMMAND launcher_platform)
set_tests_properties(launcher_platform PROPERTIES LABELS unit)

add_executable(launcher_workflow launcher_workflow.cpp)
target_link_libraries(launcher_workflow PRIVATE publisher::publisher
	piggle::piggle GTest::gtest)
add_dependencies(launcher_workflow publisher_launcher)
if(WIN32)
	target_link_libraries(launcher_workflow PRIVATE ws2_32)
	add_custom_command(TARGET launcher_workflow POST_BUILD
		COMMAND "${CMAKE_COMMAND}" -E copy_if_different
			$<TARGET_FILE:publisher>
			$<TARGET_FILE_DIR:launcher_workflow>)
endif()
add_test(NAME launcher_workflow COMMAND launcher_workflow)
set_tests_properties(launcher_workflow PROPERTIES LABELS unit
	ENVIRONMENT "PUBLISHER_TEST_LAUNCHER=$<TARGET_FILE:publisher_launcher>")

add_executable(launcher_acquisition launcher_acquisition.cpp)
target_link_libraries(launcher_acquisition PRIVATE launcher_core publisher_static
	GTest::gtest)
if("PL_PIGGLE_SESSION=1" IN_LIST launcher_definitions)
	target_compile_definitions(launcher_acquisition PRIVATE
		PL_PIGGLE_SESSION=1)
endif()
if(WIN32)
	target_link_libraries(launcher_acquisition PRIVATE ws2_32)
endif()
add_test(NAME launcher_acquisition COMMAND launcher_acquisition)
set_tests_properties(launcher_acquisition PROPERTIES LABELS unit)

add_executable(launcher_state launcher_state.cpp)
target_link_libraries(launcher_state PRIVATE launcher_core GTest::gtest_main)
add_test(NAME launcher_state COMMAND launcher_state)
set_tests_properties(launcher_state PROPERTIES LABELS unit)

add_executable(launcher_transaction launcher_transaction.cpp)
target_link_libraries(launcher_transaction PRIVATE launcher_core
	GTest::gtest_main)
add_test(NAME launcher_transaction COMMAND launcher_transaction)
set_tests_properties(launcher_transaction PROPERTIES LABELS unit)

add_executable(launcher_catalog launcher_catalog.cpp)
target_link_libraries(launcher_catalog PRIVATE launcher_core GTest::gtest)
if(WIN32)
	target_link_libraries(launcher_catalog PRIVATE ws2_32)
endif()
add_test(NAME launcher_catalog COMMAND launcher_catalog)
set_tests_properties(launcher_catalog PROPERTIES LABELS unit)
