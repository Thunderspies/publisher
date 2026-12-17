# The upstream cucumber-cpp library supplies the native wire-server main.
add_executable(acceptance_steps steps.cpp launcher_steps.cpp)
target_link_libraries(acceptance_steps PRIVATE cucumber-cpp GTest::gtest
	piggle::piggle)
add_dependencies(acceptance_steps publisher_cli publisher_launcher)

set(acceptance_arguments "${PROJECT_SOURCE_DIR}/features")
get_target_property(launcher_features launcher_core
	INTERFACE_COMPILE_DEFINITIONS)
if(NOT "PL_PIGGLE_RETENTION=1" IN_LIST launcher_features)
	list(APPEND acceptance_arguments --tags "not @retained_hogg")
endif()
if(PUBLISHER_BUILD_GUI)
	add_executable(launcher_game_fixture ../launcher_game.cpp)
	if(MINGW)
		target_link_options(launcher_game_fixture PRIVATE -municode)
	endif()
	add_dependencies(acceptance_steps launcher_game_fixture)
	target_sources(acceptance_steps PRIVATE gui_steps.cpp
		launcher_gui_steps.cpp)
	target_link_libraries(acceptance_steps PRIVATE publisher_gui
		publisher_launcher_gui publisher_nuklear SDL3::SDL3-static)
	if(NOT WIN32)
		list(APPEND acceptance_arguments --tags "not @windows_registry")
	endif()
else()
	target_link_libraries(acceptance_steps PRIVATE publisher::publisher)
	list(APPEND acceptance_arguments --tags "not @gui")
endif()

if(WIN32)
	target_link_libraries(acceptance_steps PRIVATE ws2_32)
	if(NOT PUBLISHER_BUILD_GUI)
		add_custom_command(TARGET acceptance_steps POST_BUILD
			COMMAND "${CMAKE_COMMAND}" -E copy_if_different
				$<TARGET_FILE:publisher>
				$<TARGET_FILE_DIR:acceptance_steps>)
	endif()
endif()

add_test(NAME acceptance
	COMMAND "${RUBY_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/run.rb"
		$<TARGET_FILE:acceptance_steps> ${acceptance_arguments}
)
set_tests_properties(acceptance PROPERTIES
	LABELS acceptance
	WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}"
	ENVIRONMENT "PUBLISHER_TEST_CLI=$<TARGET_FILE:publisher_cli>;PUBLISHER_TEST_LAUNCHER=$<TARGET_FILE:publisher_launcher>"
)
if(PUBLISHER_BUILD_GUI)
	set_property(TEST acceptance APPEND PROPERTY ENVIRONMENT
		"PUBLISHER_TEST_GAME_FIXTURE=$<TARGET_FILE:launcher_game_fixture>")
endif()
