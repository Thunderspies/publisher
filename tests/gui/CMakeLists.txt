add_executable(gui_controller_tests controller.cpp workspace.cpp
	../unit/main.cpp)
target_link_libraries(gui_controller_tests PRIVATE GTest::gtest
	publisher_gui_controller publisher_sqlite)
if(WIN32)
	target_link_libraries(gui_controller_tests PRIVATE ws2_32)
endif()
include(GoogleTest)
gtest_discover_tests(gui_controller_tests PROPERTIES LABELS unit)

add_executable(gui_render_tests render.cpp ../unit/main.cpp)
target_link_libraries(gui_render_tests PRIVATE GTest::gtest publisher_gui
	publisher_nuklear SDL3::SDL3-static)
target_include_directories(gui_render_tests PRIVATE
	"${PROJECT_SOURCE_DIR}/gui")
gtest_discover_tests(gui_render_tests PROPERTIES LABELS unit
	ENVIRONMENT "SDL_VIDEODRIVER=dummy;SDL_RENDER_DRIVER=software")

add_executable(gui_forms_tests forms.cpp ../unit/main.cpp)
target_link_libraries(gui_forms_tests PRIVATE GTest::gtest publisher_gui
	publisher_nuklear SDL3::SDL3-static publisher_sqlite)
target_include_directories(gui_forms_tests PRIVATE
	"${PROJECT_SOURCE_DIR}/gui" "${PROJECT_BINARY_DIR}/gui")
gtest_discover_tests(gui_forms_tests PROPERTIES LABELS unit)

add_executable(gui_model_tests model.cpp ../unit/main.cpp)
target_link_libraries(gui_model_tests PRIVATE GTest::gtest publisher_gui)
target_include_directories(gui_model_tests PRIVATE "${PROJECT_SOURCE_DIR}/gui")
gtest_discover_tests(gui_model_tests PROPERTIES LABELS unit)

foreach(check IN ITEMS launch relocation)
	add_test(NAME gui_${check}
		COMMAND "${CMAKE_COMMAND}"
			"-DPUBLISHER_CLI=$<TARGET_FILE:publisher_cli>"
			"-DPUBLISHER_LAUNCHER=$<TARGET_FILE:publisher_launcher>"
			"-DPUBLISHER_GUI_TEST_ROOT=${CMAKE_CURRENT_BINARY_DIR}"
			-P "${CMAKE_CURRENT_SOURCE_DIR}/${check}.cmake")
	set_tests_properties(gui_${check} PROPERTIES LABELS unit TIMEOUT 30)
endforeach()

add_executable(launcher_settings_tests launcher_settings.cpp ../unit/main.cpp)
target_link_libraries(launcher_settings_tests PRIVATE GTest::gtest
	publisher_launcher_gui)
gtest_discover_tests(launcher_settings_tests PROPERTIES LABELS unit)

add_executable(gui_workflow_tests workflow.cpp ../unit/main.cpp)
target_link_libraries(gui_workflow_tests PRIVATE GTest::gtest publisher_gui
	publisher_nuklear SDL3::SDL3-static)
target_include_directories(gui_workflow_tests PRIVATE
	"${PROJECT_SOURCE_DIR}/gui" "${PROJECT_BINARY_DIR}/gui")
gtest_discover_tests(gui_workflow_tests PROPERTIES LABELS unit)

add_executable(gui_picker_tests pickers.cpp ../unit/main.cpp)
target_link_libraries(gui_picker_tests PRIVATE GTest::gtest publisher_gui
	publisher_nuklear SDL3::SDL3-static)
target_include_directories(gui_picker_tests PRIVATE
	"${PROJECT_SOURCE_DIR}/gui" "${PROJECT_BINARY_DIR}/gui")
gtest_discover_tests(gui_picker_tests PROPERTIES LABELS unit)

add_executable(gui_repository_ui_tests repository_ui.cpp ../unit/main.cpp)
target_link_libraries(gui_repository_ui_tests PRIVATE GTest::gtest
	publisher_gui publisher_nuklear SDL3::SDL3-static)
target_include_directories(gui_repository_ui_tests PRIVATE
	"${PROJECT_SOURCE_DIR}/gui" "${PROJECT_BINARY_DIR}/gui")
gtest_discover_tests(gui_repository_ui_tests PROPERTIES LABELS unit)

if(WIN32 AND publisher_launcher_update_x64)
	add_executable(launcher_update_fixture launcher_update.cpp)
	target_link_libraries(launcher_update_fixture PRIVATE publisher_launcher_gui)
	add_test(NAME launcher_update
		COMMAND "${CMAKE_COMMAND}"
			"-Dfixture=$<TARGET_FILE:launcher_update_fixture>"
			"-Dlauncher=$<TARGET_FILE:publisher_launcher>"
			-P "${CMAKE_CURRENT_SOURCE_DIR}/launcher_update.cmake")
	set_tests_properties(launcher_update PROPERTIES LABELS unit TIMEOUT 30)
endif()
