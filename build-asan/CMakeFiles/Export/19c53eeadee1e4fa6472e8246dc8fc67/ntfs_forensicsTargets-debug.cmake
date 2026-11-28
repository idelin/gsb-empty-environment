#----------------------------------------------------------------
# Generated CMake target import file for configuration "Debug".
#----------------------------------------------------------------

# Commands may need to know the format version.
set(CMAKE_IMPORT_FILE_VERSION 1)

# Import target "ntfs_forensics::ntfs_forensics" for configuration "Debug"
set_property(TARGET ntfs_forensics::ntfs_forensics APPEND PROPERTY IMPORTED_CONFIGURATIONS DEBUG)
set_target_properties(ntfs_forensics::ntfs_forensics PROPERTIES
  IMPORTED_LINK_INTERFACE_LANGUAGES_DEBUG "CXX"
  IMPORTED_LOCATION_DEBUG "${_IMPORT_PREFIX}/lib/libntfs_forensics.a"
  )

list(APPEND _cmake_import_check_targets ntfs_forensics::ntfs_forensics )
list(APPEND _cmake_import_check_files_for_ntfs_forensics::ntfs_forensics "${_IMPORT_PREFIX}/lib/libntfs_forensics.a" )

# Commands beyond this point should not need to know the version.
set(CMAKE_IMPORT_FILE_VERSION)
