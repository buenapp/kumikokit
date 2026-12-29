# Installs the build into a prefix under the build tree, checks that the
# installed package recreates exactly the PkgConfig targets its export names,
# and configures, builds and runs a small consumer project against it.

cmake_minimum_required(VERSION 3.24)

foreach(_var BUILD_DIR SOURCE_DIR TEST_DIR GENERATOR)
  if(NOT DEFINED ${_var} OR "${${_var}}" STREQUAL "")
    message(FATAL_ERROR "package_install_test: ${_var} is required")
  endif()
endforeach()
if(NOT DEFINED MULTI_CONFIG)
  set(MULTI_CONFIG 0)
endif()
if(NOT DEFINED CONFIG)
  set(CONFIG "")
endif()
if(NOT DEFINED GENERATOR_PLATFORM)
  set(GENERATOR_PLATFORM "")
endif()
if(NOT DEFINED GENERATOR_TOOLSET)
  set(GENERATOR_TOOLSET "")
endif()
if(NOT DEFINED EXE_SUFFIX)
  set(EXE_SUFFIX "")
endif()
if(NOT DEFINED CXX_COMPILER)
  set(CXX_COMPILER "")
endif()
if(NOT DEFINED CXX_FLAGS)
  set(CXX_FLAGS "")
endif()
if(NOT DEFINED LINKER_FLAGS)
  set(LINKER_FLAGS "")
endif()

set(_prefix "${TEST_DIR}/prefix")
set(_app_build "${TEST_DIR}/app-build")
file(REMOVE_RECURSE "${TEST_DIR}")
file(MAKE_DIRECTORY "${TEST_DIR}")

set(_install "${CMAKE_COMMAND}" --install "${BUILD_DIR}" --prefix "${_prefix}")
if(MULTI_CONFIG AND NOT "${CONFIG}" STREQUAL "")
  list(APPEND _install --config "${CONFIG}")
endif()
execute_process(
  COMMAND ${_install}
  RESULT_VARIABLE _result
  OUTPUT_VARIABLE _output
  ERROR_VARIABLE _error)
if(NOT _result EQUAL 0)
  message(FATAL_ERROR "package install failed:\n${_output}\n${_error}")
endif()

file(GLOB_RECURSE _configs "${_prefix}/KumikoKitConfig.cmake")
if(NOT _configs)
  message(FATAL_ERROR "KumikoKitConfig.cmake was not installed under ${_prefix}")
endif()
list(GET _configs 0 _config)
get_filename_component(_config_dir "${_config}" DIRECTORY)
set(_targets "${_config_dir}/KumikoKitTargets.cmake")
if(NOT EXISTS "${_targets}")
  message(FATAL_ERROR "KumikoKitTargets.cmake was not installed next to ${_config}")
endif()

file(READ "${_targets}" _targets_text)
file(READ "${_config}" _config_text)

string(REGEX MATCHALL "PkgConfig::[A-Za-z0-9_]+" _matches "${_targets_text}")
set(_export_targets "")
foreach(_match IN LISTS _matches)
  string(REGEX REPLACE "^PkgConfig::" "" _name "${_match}")
  list(APPEND _export_targets "${_name}")
endforeach()
if(_export_targets)
  list(REMOVE_DUPLICATES _export_targets)
  list(SORT _export_targets)
endif()

string(REGEX MATCHALL "pkg_check_modules\\([A-Za-z0-9_]+" _matches
       "${_config_text}")
set(_config_targets "")
foreach(_match IN LISTS _matches)
  string(REGEX REPLACE "^pkg_check_modules\\(" "" _name "${_match}")
  list(APPEND _config_targets "${_name}")
endforeach()
if(_config_targets)
  list(REMOVE_DUPLICATES _config_targets)
  list(SORT _config_targets)
endif()

if(NOT "${_export_targets}" STREQUAL "${_config_targets}")
  message(FATAL_ERROR
    "installed config recreates PkgConfig targets [${_config_targets}] "
    "but the exported link interface names [${_export_targets}]")
endif()

set(_configure
  "${CMAKE_COMMAND}"
  -S "${SOURCE_DIR}/tests/package_test"
  -B "${_app_build}"
  -G "${GENERATOR}"
  "-DCMAKE_PREFIX_PATH=${_prefix}")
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
execute_process(
  COMMAND ${_configure}
  RESULT_VARIABLE _result
  OUTPUT_VARIABLE _output
  ERROR_VARIABLE _error)
if(NOT _result EQUAL 0)
  message(FATAL_ERROR
    "configuring the installed package consumer failed:\n${_output}\n${_error}")
endif()

set(_build "${CMAKE_COMMAND}" --build "${_app_build}")
if(MULTI_CONFIG AND NOT "${CONFIG}" STREQUAL "")
  list(APPEND _build --config "${CONFIG}")
endif()
execute_process(
  COMMAND ${_build}
  RESULT_VARIABLE _result
  OUTPUT_VARIABLE _output
  ERROR_VARIABLE _error)
if(NOT _result EQUAL 0)
  message(FATAL_ERROR
    "building the installed package consumer failed:\n${_output}\n${_error}")
endif()

file(GLOB_RECURSE _executables "${_app_build}/pkg_test${EXE_SUFFIX}")
if(NOT _executables)
  message(FATAL_ERROR "built pkg_test executable was not found under ${_app_build}")
endif()
list(GET _executables 0 _executable)
execute_process(
  COMMAND "${_executable}"
  WORKING_DIRECTORY "${_app_build}"
  RESULT_VARIABLE _result
  OUTPUT_VARIABLE _output
  ERROR_VARIABLE _error)
if(NOT _result EQUAL 0)
  message(FATAL_ERROR
    "running the installed package consumer failed:\n${_output}\n${_error}")
endif()
message(STATUS "${_output}")
