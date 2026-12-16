set(stage "${PUBLISHER_BUILD}/consumer-stage-${PUBLISHER_CONFIG}")
set(build "${PUBLISHER_BUILD}/consumer-build-${PUBLISHER_CONFIG}")
file(REMOVE_RECURSE "${stage}" "${build}")
set(generator_options)
foreach(option IN ITEMS PLATFORM TOOLSET)
	if(PUBLISHER_GENERATOR_${option})
		if(option STREQUAL "PLATFORM")
			list(APPEND generator_options -A
				"${PUBLISHER_GENERATOR_${option}}")
		else()
			list(APPEND generator_options -T
				"${PUBLISHER_GENERATOR_${option}}")
		endif()
	endif()
endforeach()

if(PUBLISHER_GENERATOR_INSTANCE)
	list(APPEND generator_options
		"-DCMAKE_GENERATOR_INSTANCE=${PUBLISHER_GENERATOR_INSTANCE}")
endif()
execute_process(COMMAND "${CMAKE_COMMAND}" --install "${PUBLISHER_BUILD}"
	--prefix "${stage}" --config "${PUBLISHER_CONFIG}"
	RESULT_VARIABLE result)
if(NOT result EQUAL 0)
	message(FATAL_ERROR "Publisher installation failed: ${result}")
endif()
execute_process(COMMAND "${CMAKE_COMMAND}" -S "${PUBLISHER_SOURCE}/installed"
	-B "${build}" -G "${PUBLISHER_GENERATOR}" ${generator_options}
	"-DCMAKE_PREFIX_PATH=${stage}"
	"-DCMAKE_C_COMPILER=${PUBLISHER_C_COMPILER}"
	"-DCMAKE_CXX_COMPILER=${PUBLISHER_CXX_COMPILER}"
	"-DCMAKE_C_FLAGS=${PUBLISHER_C_FLAGS}"
	"-DCMAKE_CXX_FLAGS=${PUBLISHER_CXX_FLAGS}"
	"-DCMAKE_EXE_LINKER_FLAGS=${PUBLISHER_EXE_LINKER_FLAGS}"
	"-DCMAKE_BUILD_TYPE=${PUBLISHER_CONFIG}"
	RESULT_VARIABLE result)
if(NOT result EQUAL 0)
	message(FATAL_ERROR "Consumer configuration failed: ${result}")
endif()
execute_process(COMMAND "${CMAKE_COMMAND}" --build "${build}"
	--config "${PUBLISHER_CONFIG}" RESULT_VARIABLE result)
if(NOT result EQUAL 0)
	message(FATAL_ERROR "Consumer build failed: ${result}")
endif()
if(WIN32)
	set(ENV{PATH} "${stage}/bin;$ENV{PATH}")
	set(suffix ".exe")
else()
	set(suffix "")
endif()
foreach(consumer IN ITEMS c11 cpp17)
	set(executable "${build}/${consumer}${suffix}")
	if(EXISTS "${build}/${PUBLISHER_CONFIG}/${consumer}${suffix}")
		set(executable
			"${build}/${PUBLISHER_CONFIG}/${consumer}${suffix}")
	endif()
	execute_process(COMMAND "${executable}" RESULT_VARIABLE result)
	if(NOT result EQUAL 0)
		message(FATAL_ERROR "${consumer} consumer failed: ${result}")
	endif()
endforeach()

set(import "${build}/maintainer-import${suffix}")
set(verify "${build}/maintainer-verify${suffix}")
if(EXISTS "${build}/${PUBLISHER_CONFIG}/maintainer-import${suffix}")
	set(import "${build}/${PUBLISHER_CONFIG}/maintainer-import${suffix}")
	set(verify "${build}/${PUBLISHER_CONFIG}/maintainer-verify${suffix}")
endif()
execute_process(COMMAND "${CMAKE_COMMAND}"
	"-DPUBLISHER_IMPORT=${import}" "-DPUBLISHER_VERIFY=${verify}"
	"-DPUBLISHER_CLI=${PUBLISHER_CLI}"
	"-DPUBLISHER_EXAMPLE_ROOT=${build}/maintainer"
	-P "${PUBLISHER_SOURCE}/maintainer.cmake" RESULT_VARIABLE result)
if(NOT result EQUAL 0)
	message(FATAL_ERROR "Installed maintainer example failed: ${result}")
endif()
