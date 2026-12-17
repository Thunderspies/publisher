function(publisher_escape_gui_default input output)
	string(HEX "${input}" hex)
	string(REGEX MATCHALL ".." bytes "${hex}")
	set(escaped "")
	foreach(byte IN LISTS bytes)
		math(EXPR first "0x${byte} / 64")
		math(EXPR second "(0x${byte} / 8) % 8")
		math(EXPR third "0x${byte} % 8")
		string(APPEND escaped "\\${first}${second}${third}")
	endforeach()
	set(${output} "${escaped}" PARENT_SCOPE)
endfunction()
publisher_escape_gui_default("${PUBLISHER_GUI_DEFAULT_BASE_RELEASE}"
	publisher_gui_default_base_release)
publisher_escape_gui_default("${PUBLISHER_LAUNCHER_DEFAULT_INDEX_URL}"
	publisher_launcher_default_index_url)
configure_file(defaults.h.in "${CMAKE_CURRENT_BINARY_DIR}/defaults.h" @ONLY)

add_library(publisher_gui_controller STATIC controller.cpp files.cpp session.cpp)
target_link_libraries(publisher_gui_controller PUBLIC publisher_static
	PRIVATE SDL3::SDL3-static publisher_sqlite yyjson)
target_include_directories(publisher_gui_controller PUBLIC
	"${CMAKE_CURRENT_SOURCE_DIR}"
	PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")

add_library(publisher_gui_render STATIC renderer.cpp nuklear.c arguments.cpp)
target_link_libraries(publisher_gui_render PUBLIC SDL3::SDL3-static
	publisher_nuklear)
if(WIN32)
	target_link_libraries(publisher_gui_render PRIVATE gdi32)
endif()
target_include_directories(publisher_gui_render PUBLIC
	"${CMAKE_CURRENT_SOURCE_DIR}" PRIVATE "${PROJECT_SOURCE_DIR}/include")

add_library(publisher_gui STATIC main.cpp busy.cpp model.cpp widgets.cpp
	icons.cpp dialogs.cpp scroll.cpp scroll_edit.cpp views.cpp)
target_link_libraries(publisher_gui PUBLIC publisher_gui_controller
	PRIVATE publisher_gui_render)
target_include_directories(publisher_gui PRIVATE
	"${CMAKE_CURRENT_BINARY_DIR}")

add_library(publisher_launcher_gui STATIC launcher.cpp launcher_settings.cpp
	launcher_actions.cpp launcher_about.cpp launcher_menu.cpp)
target_compile_definitions(publisher_launcher_gui PRIVATE
	PUBLISHER_LAUNCHER_VERSION="${PROJECT_VERSION}")
target_link_libraries(publisher_launcher_gui PUBLIC launcher_core
	publisher_gui_render PRIVATE publisher_sqlite)
target_include_directories(publisher_launcher_gui PRIVATE
	"${CMAKE_CURRENT_BINARY_DIR}")
if(WIN32)
	target_link_libraries(publisher_launcher_gui PRIVATE advapi32)
	include(CheckCXXSourceCompiles)
	check_cxx_source_compiles([=[
#if !defined(_M_X64) && !defined(__x86_64__)
#error Expected an x64 target
#endif
#if defined(_M_ARM64EC) || defined(__arm64ec__)
#error The launcher update requires an x64 target
#endif
int main() { return 0; }
]=] publisher_launcher_update_x64)
	if(publisher_launcher_update_x64)
		target_sources(publisher_launcher_gui PRIVATE launcher_self_update.cpp
			launcher_update_windows.cpp)
		target_link_libraries(publisher_launcher_gui PRIVATE CURL::libcurl
			bcrypt)
		target_compile_definitions(publisher_launcher_gui PRIVATE
			PUBLISHER_LAUNCHER_SELF_UPDATE)
	endif()
endif()

foreach(target publisher_gui publisher_gui_controller publisher_gui_render
	publisher_launcher_gui)
	if(MSVC)
		target_compile_options(${target} PRIVATE /W4 /utf-8)
		target_compile_definitions(${target} PRIVATE
			_CRT_SECURE_NO_WARNINGS)
	else()
		target_compile_options(${target} PRIVATE -Wall -Wextra
			-Wpedantic $<$<COMPILE_LANGUAGE:CXX>:-fno-exceptions>
			$<$<COMPILE_LANGUAGE:CXX>:-fno-rtti>)
	endif()
endforeach()
