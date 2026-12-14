add_executable(publisher_msi_builder EXCLUDE_FROM_ALL database.c)
target_compile_definitions(publisher_msi_builder PRIVATE UNICODE)
target_link_libraries(publisher_msi_builder PRIVATE msi)
if(MINGW)
	target_link_options(publisher_msi_builder PRIVATE -municode -static)
endif()

add_library(publisher_msi_download MODULE EXCLUDE_FROM_ALL download.c)
set_target_properties(publisher_msi_download PROPERTIES PREFIX "")
target_compile_definitions(publisher_msi_download PRIVATE UNICODE)
target_link_libraries(publisher_msi_download PRIVATE msi winhttp bcrypt advapi32)
if(MINGW)
	target_link_options(publisher_msi_download PRIVATE -static)
	if(CMAKE_SIZEOF_VOID_P EQUAL 4)
		target_link_options(publisher_msi_download PRIVATE -Wl,--kill-at)
	endif()
elseif(MSVC AND CMAKE_SIZEOF_VOID_P EQUAL 4)
	target_link_options(publisher_msi_download PRIVATE
		/EXPORT:DownloadLauncher=_DownloadLauncher@4
		/EXPORT:DiscardDownload=_DiscardDownload@4
		/EXPORT:RestoreGameFolder=_RestoreGameFolder@4)
endif()

if(NOT PUBLISHER_WINDOWS_INSTALLER)
	return()
endif()
set(PUBLISHER_LAUNCHER_ASSET_URL "" CACHE STRING
	"GitHub API URL of the launcher executable release asset")
if(NOT PUBLISHER_LAUNCHER_ASSET_URL)
	message(FATAL_ERROR
		"Set PUBLISHER_LAUNCHER_ASSET_URL to the GitHub API URL of the launcher release asset")
endif()
find_program(PUBLISHER_MAKECAB NAMES makecab REQUIRED)

set(architecture "${CMAKE_CXX_COMPILER_ARCHITECTURE_ID}")
if(NOT architecture)
	set(architecture "${CMAKE_SYSTEM_PROCESSOR}")
endif()
string(TOLOWER "${architecture}" architecture)
if(CMAKE_SIZEOF_VOID_P EQUAL 4)
	set(platform Intel)
elseif(architecture MATCHES "arm64|aarch64")
	set(platform Arm64)
else()
	set(platform x64)
endif()

set(installer "${PROJECT_BINARY_DIR}/Sweet-Tea-${PROJECT_VERSION}-${platform}-$<CONFIG>.msi")
add_custom_command(OUTPUT "${installer}"
	COMMAND "${CMAKE_COMMAND}"
		"-Dlauncher=$<TARGET_FILE:publisher_launcher>"
		"-Dlauncher_asset_url=${PUBLISHER_LAUNCHER_ASSET_URL}"
		"-Ddownloader=$<TARGET_FILE:publisher_msi_download>"
		"-Dnotices=${publisher_gui_notices}"
		"-Doutput=${installer}"
		"-Dversion=${PROJECT_VERSION}"
		"-Dplatform=${platform}"
		"-Dbuilder=$<TARGET_FILE:publisher_msi_builder>"
		"-Demulator=${CMAKE_CROSSCOMPILING_EMULATOR}"
		"-Dmakecab=${PUBLISHER_MAKECAB}"
		-P "${CMAKE_CURRENT_SOURCE_DIR}/package.cmake"
	DEPENDS publisher_launcher publisher_msi_builder publisher_msi_download
		"${publisher_gui_notices}"
		package.cmake tables.cmake
	VERBATIM)
add_custom_target(publisher_launcher_installer DEPENDS "${installer}")
