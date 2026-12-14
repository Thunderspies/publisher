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
	execute_process(COMMAND "${application}" RESULT_VARIABLE result
		OUTPUT_VARIABLE output ERROR_VARIABLE error TIMEOUT 10)
	if(NOT result EQUAL 2)
		message(FATAL_ERROR "No arguments must retain CLI syntax failure")
	endif()
	execute_process(COMMAND "${application}" --gui status
		RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE error
		TIMEOUT 10)
	if(NOT result EQUAL 2)
		message(FATAL_ERROR "GUI and CLI commands cannot be combined")
	endif()
	execute_process(COMMAND "${application}" --gui RESULT_VARIABLE result
		OUTPUT_VARIABLE output ERROR_VARIABLE error TIMEOUT 10)
	if(NOT result EQUAL 1)
		message(FATAL_ERROR "Unavailable display must be an operational GUI "
			"failure; got ${result}: ${error}")
	endif()
endforeach()
