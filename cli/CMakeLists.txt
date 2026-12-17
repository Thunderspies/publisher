add_executable(publisher_cli main.cpp progress.cpp pack.cpp)
target_link_libraries(publisher_cli PRIVATE publisher_static yyjson)
target_compile_definitions(publisher_cli PRIVATE
	PUBLISHER_CLI_VERSION="${PROJECT_VERSION}")
if(UNIX)
	target_compile_definitions(publisher_cli PRIVATE _FILE_OFFSET_BITS=64)
endif()
set_target_properties(publisher_cli PROPERTIES OUTPUT_NAME publisher)
if(PUBLISHER_BUILD_GUI)
	target_link_libraries(publisher_cli PRIVATE publisher_gui)
	target_compile_definitions(publisher_cli PRIVATE PUBLISHER_BUILD_GUI)
endif()

add_executable(publisher_launcher launcher.cpp progress.cpp)
if(WIN32)
	set_target_properties(publisher_launcher PROPERTIES OUTPUT_NAME launcher)
else()
	set_target_properties(publisher_launcher PROPERTIES
		OUTPUT_NAME publisher-launcher)
endif()
target_link_libraries(publisher_launcher PRIVATE launcher_core)
target_compile_definitions(publisher_launcher PRIVATE
	PUBLISHER_LAUNCHER_VERSION="${PROJECT_VERSION}")
if(PUBLISHER_BUILD_GUI)
	target_link_libraries(publisher_launcher PRIVATE publisher_launcher_gui)
	target_compile_definitions(publisher_launcher PRIVATE PUBLISHER_BUILD_GUI)
endif()
if(MINGW)
	target_link_options(publisher_launcher PRIVATE -municode)
endif()
if(PUBLISHER_PORTABLE AND MINGW)
	target_link_options(publisher_launcher PRIVATE
		-static "$<$<CONFIG:Release>:-s;LINKER:--gc-sections>"
		"$<$<CONFIG:Release>:${publisher_size_optimization}>")
elseif(PUBLISHER_PORTABLE AND CMAKE_SYSTEM_NAME STREQUAL "Linux"
	AND CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
	target_link_options(publisher_launcher PRIVATE
		-static-libstdc++ -static-libgcc)
endif()
if(MSVC)
	target_compile_options(publisher_launcher PRIVATE /W4 /utf-8)
else()
	target_compile_options(publisher_launcher PRIVATE -Wall -Wextra
		-Wpedantic -fno-exceptions -fno-rtti)
endif()
if(PUBLISHER_PORTABLE AND MINGW)
	target_link_options(publisher_cli PRIVATE
		-static "$<$<CONFIG:Release>:-s;LINKER:--gc-sections>"
		"$<$<CONFIG:Release>:${publisher_size_optimization}>")
elseif(PUBLISHER_PORTABLE AND CMAKE_SYSTEM_NAME STREQUAL "Linux"
	AND CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
	target_link_options(publisher_cli PRIVATE
		-static-libstdc++ -static-libgcc)
endif()
if(MINGW)
	target_link_options(publisher_cli PRIVATE -municode)
endif()
if(WIN32 AND NOT PUBLISHER_BUILD_GUI)
	add_custom_command(TARGET publisher_cli POST_BUILD
		COMMAND ${CMAKE_COMMAND} -E copy_if_different
			$<TARGET_FILE:publisher> $<TARGET_FILE_DIR:publisher_cli>)
elseif(UNIX AND NOT APPLE AND NOT PUBLISHER_BUILD_GUI)
	set_target_properties(publisher_cli PROPERTIES
		INSTALL_RPATH "$ORIGIN/../${CMAKE_INSTALL_LIBDIR}")
endif()
if(MSVC)
	target_compile_options(publisher_cli PRIVATE /W4 /utf-8)
else()
	target_compile_options(publisher_cli PRIVATE -Wall -Wextra -Wpedantic)
endif()
