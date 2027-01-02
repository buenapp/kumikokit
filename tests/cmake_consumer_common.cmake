# Shared setup and configure command builder for the CMake -P consumer tests.

if(NOT DEFINED MULTI_CONFIG)
  set(MULTI_CONFIG 0)
endif()
foreach(_var CONFIG GENERATOR_PLATFORM GENERATOR_TOOLSET EXE_SUFFIX
             CXX_COMPILER CXX_FLAGS LINKER_FLAGS)
  if(NOT DEFINED ${_var})
    set(${_var} "")
  endif()
endforeach()

function(kumikokit_configure_consumer out_var source_dir build_dir)
  set(_configure
    "${CMAKE_COMMAND}"
    -S "${source_dir}"
    -B "${build_dir}"
    -G "${GENERATOR}")
  if(NOT "${GENERATOR_PLATFORM}" STREQUAL "")
    list(APPEND _configure -A "${GENERATOR_PLATFORM}")
  endif()
  if(NOT "${GENERATOR_TOOLSET}" STREQUAL "")
    list(APPEND _configure -T "${GENERATOR_TOOLSET}")
  endif()
  if(NOT "${CONFIG}" STREQUAL "")
    list(APPEND _configure "-DCMAKE_BUILD_TYPE=${CONFIG}")
  endif()
  if(NOT "${CXX_COMPILER}" STREQUAL "")
    list(APPEND _configure "-DCMAKE_CXX_COMPILER=${CXX_COMPILER}")
  endif()
  if(NOT "${CXX_FLAGS}" STREQUAL "")
    list(APPEND _configure "-DCMAKE_CXX_FLAGS=${CXX_FLAGS}")
  endif()
  if(NOT "${LINKER_FLAGS}" STREQUAL "")
    list(APPEND _configure "-DCMAKE_EXE_LINKER_FLAGS=${LINKER_FLAGS}")
  endif()
  set(${out_var} "${_configure}" PARENT_SCOPE)
endfunction()
