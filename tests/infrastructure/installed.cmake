set(stage "${PUBLISHER_BUILD}/consumer-stage-${PUBLISHER_CONFIG}")
set(build "${PUBLISHER_BUILD}/consumer-build-${PUBLISHER_CONFIG}")
file(MAKE_DIRECTORY "${stage}" "${build}")
file(WRITE "${stage}/stale-install" "stale")
file(WRITE "${build}/stale-build" "stale")
file(WRITE "${build}/CMakeCache.txt" "invalid cache from a previous build")
execute_process(COMMAND "${CMAKE_CTEST_COMMAND}"
	--test-dir "${PUBLISHER_BUILD}" -C "${PUBLISHER_CONFIG}"
	-R "^consumer_installed$" --output-on-failure
	RESULT_VARIABLE result)
if(NOT result EQUAL 0)
	message(FATAL_ERROR "Installed consumer failed: ${result}")
endif()
if(EXISTS "${stage}/stale-install" OR EXISTS "${build}/stale-build")
	message(FATAL_ERROR "Installed consumer retained stale artifacts")
endif()
