add_executable(fixture_steps fixtures/steps.cpp)
target_link_libraries(fixture_steps PRIVATE cucumber-cpp GTest::gtest)

add_executable(fixture_server fixtures/server.cpp)
add_executable(fixture_unit_empty ../unit/main.cpp)
target_link_libraries(fixture_unit_empty PRIVATE GTest::gtest)
add_executable(fixture_unit_cases ../unit/main.cpp fixtures/unit.cpp)
target_link_libraries(fixture_unit_cases PRIVATE GTest::gtest)

add_test(NAME runner_regressions
	COMMAND "${RUBY_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/run.rb"
		$<TARGET_FILE:fixture_steps> $<TARGET_FILE:fixture_server>
		$<TARGET_FILE:fixture_unit_empty> $<TARGET_FILE:fixture_unit_cases>
		"${CMAKE_COMMAND}" "${CMAKE_CTEST_COMMAND}" "${CMAKE_GENERATOR}"
)
set_tests_properties(runner_regressions PROPERTIES
	LABELS infrastructure
	TIMEOUT 300
	WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}"
)

add_test(NAME preset_regressions COMMAND "${CMAKE_COMMAND}"
	"-DPUBLISHER_BUILD=${PROJECT_BINARY_DIR}"
	"-DPUBLISHER_SOURCE=${PROJECT_SOURCE_DIR}"
	-P "${CMAKE_CURRENT_SOURCE_DIR}/presets.cmake")
set_tests_properties(preset_regressions PROPERTIES LABELS infrastructure)
if(BUILD_UNIT_TESTS AND NOT CMAKE_CROSSCOMPILING)
	add_test(NAME installed_cleanup_regression COMMAND "${CMAKE_COMMAND}"
		"-DPUBLISHER_BUILD=${PROJECT_BINARY_DIR}"
		"-DPUBLISHER_CONFIG=$<CONFIG>"
		-P "${CMAKE_CURRENT_SOURCE_DIR}/installed.cmake")
	set_tests_properties(installed_cleanup_regression PROPERTIES
		LABELS infrastructure RUN_SERIAL TRUE)
endif()
