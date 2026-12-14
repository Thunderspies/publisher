add_executable(unit_tests main.cpp workspace_test.cpp format_test.cpp
	storage_test.cpp fingerprint_test.cpp tree_test.cpp)
target_link_libraries(unit_tests PRIVATE GTest::gtest publisher::publisher
	publisher_sqlite mbedcrypto)

if(WIN32)
	target_link_libraries(unit_tests PRIVATE ws2_32)
	add_custom_command(TARGET unit_tests POST_BUILD
		COMMAND "${CMAKE_COMMAND}" -E copy_if_different
			$<TARGET_FILE:publisher> $<TARGET_FILE_DIR:unit_tests>)
endif()

include(register.cmake)

target_sources(unit_tests PRIVATE state_test.cpp transport_test.cpp
	repository_test.cpp)
