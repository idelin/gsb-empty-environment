#----------------------------------------------------------------
# Generated CMake target import file for configuration "Debug".
#----------------------------------------------------------------

# Commands may need to know the format version.
set(CMAKE_IMPORT_FILE_VERSION 1)

# Import target "GSB::gsb_svd" for configuration "Debug"
set_property(TARGET GSB::gsb_svd APPEND PROPERTY IMPORTED_CONFIGURATIONS DEBUG)
set_target_properties(GSB::gsb_svd PROPERTIES
  IMPORTED_LINK_INTERFACE_LANGUAGES_DEBUG "CXX"
  IMPORTED_LOCATION_DEBUG "${_IMPORT_PREFIX}/lib/libgsb_svd.a"
  )

list(APPEND _cmake_import_check_targets GSB::gsb_svd )
list(APPEND _cmake_import_check_files_for_GSB::gsb_svd "${_IMPORT_PREFIX}/lib/libgsb_svd.a" )

# Commands beyond this point should not need to know the version.
set(CMAKE_IMPORT_FILE_VERSION)
