foreach(application IN ITEMS "${PUBLISHER_CLI}" "${PUBLISHER_LAUNCHER}")
	if(NOT EXISTS "${application}")
		message(FATAL_ERROR "GUI executable is missing: ${application}")
	endif()
	set(ENV{SDL_VIDEODRIVER} "publisher-unavailable-driver")
	foreach(argument IN ITEMS --help --version)
		execute_process(COMMAND "${application}" "${argument}"
			RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE error
			TIMEOUT 10)
		if(NOT result EQUAL 0 OR output STREQUAL "")
			message(FATAL_ERROR "Headless ${argument}: ${result}: ${error}")
		endif()
	endforeach()
	set(gui_argument --gui)
	set(invalid_argument "")
	if(application STREQUAL PUBLISHER_LAUNCHER)
		set(gui_argument "")
		set(invalid_argument --gui)
	endif()
	execute_process(COMMAND "${application}" ${invalid_argument}
		RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE error
		TIMEOUT 10)
	if(NOT result EQUAL 2)
		message(FATAL_ERROR "Expected invalid syntax for ${application}: ${error}")
	endif()
	execute_process(COMMAND "${application}" --gui status
		RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE error
		TIMEOUT 10)
	if(NOT result EQUAL 2)
		message(FATAL_ERROR "GUI and CLI commands cannot be combined")
	endif()
	execute_process(COMMAND "${application}" ${gui_argument} RESULT_VARIABLE result
		OUTPUT_VARIABLE output ERROR_VARIABLE error TIMEOUT 10)
	if(NOT result EQUAL 1)
		message(FATAL_ERROR "Unavailable display must be an operational GUI "
			"failure; got ${result}: ${error}")
	endif()
endforeach()
