if(NOT launcher_asset_url MATCHES
	"^https://api[.]github[.]com/repos/[A-Za-z0-9_.-]+/[A-Za-z0-9_.-]+/releases/assets/[0-9]+$")
	message(FATAL_ERROR "Set launcher_asset_url to the GitHub release asset API URL")
endif()

set(stage "${output}.work")
file(REMOVE_RECURSE "${stage}")
file(MAKE_DIRECTORY "${stage}")
file(COPY_FILE "${notices}" "${stage}/Notices")
file(COPY_FILE "${downloader}" "${stage}/Download.dll")

file(SHA256 "${launcher}" launcher_hash)
file(SHA256 "${notices}" notices_hash)
file(SHA256 "${downloader}" downloader_hash)
file(SHA256 "${CMAKE_CURRENT_LIST_DIR}/tables.cmake" authoring_hash)
# A rebuilt package with a different default URL can replace the same version.
string(JOIN "/" identity "${version}" "${platform}" "${launcher_asset_url}"
	"${launcher_hash}" "${notices_hash}" "${downloader_hash}" "${authoring_hash}")
set(namespace "3b0ffc8f-bc58-4f6b-b920-1207195d8da5")
string(UUID product_code NAMESPACE "${namespace}" NAME "product/${identity}"
	TYPE SHA1 UPPER)
string(UUID package_code NAMESPACE "${namespace}" NAME "package/${identity}"
	TYPE SHA1 UPPER)
string(UUID component_code NAMESPACE "${namespace}" NAME "component/${platform}"
	TYPE SHA1 UPPER)

file(WRITE "${stage}/payload.ddf" [=[
.OPTION EXPLICIT
.Set CabinetNameTemplate=payload.cab
.Set DiskDirectoryTemplate=.
.Set MaxDiskSize=0
.Set CompressionType=MSZIP
.Set Cabinet=ON
.Set Compress=ON
Notices
]=])
execute_process(COMMAND "${makecab}" /F payload.ddf
	WORKING_DIRECTORY "${stage}" COMMAND_ERROR_IS_FATAL ANY)

file(SIZE "${launcher}" launcher_size)
file(SIZE "${notices}" notices_size)
set(component_attributes 260)
if(platform STREQUAL "Intel")
	set(component_attributes 4)
endif()

function(msi_table name contents)
	set(empty "")
	string(CONFIGURE "${contents}" table @ONLY)
	string(REPLACE "\n" "\r\n" table "${table}")
	file(WRITE "${stage}/${name}.idt" "${table}")
	set(tables ${tables} "${name}.idt" PARENT_SCOPE)
endfunction()
include("${CMAKE_CURRENT_LIST_DIR}/tables.cmake")

execute_process(COMMAND ${emulator} "${builder}" ${tables}
	WORKING_DIRECTORY "${stage}" COMMAND_ERROR_IS_FATAL ANY)
file(RENAME "${stage}/launcher.msi" "${output}")
file(REMOVE_RECURSE "${stage}")
