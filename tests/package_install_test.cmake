# Installs the build into a prefix under the build tree, checks that the
# installed package recreates exactly the PkgConfig targets its export names
# and has the expected version compatibility, and configures, builds and runs
# a small consumer project against it.

cmake_minimum_required(VERSION 3.24)

foreach(_var BUILD_DIR SOURCE_DIR TEST_DIR GENERATOR PROJECT_VERSION
             PACKAGE_COMPATIBILITY)
  if(NOT DEFINED ${_var} OR "${${_var}}" STREQUAL "")
    message(FATAL_ERROR "package_install_test: ${_var} is required")
  endif()
endforeach()
include("${CMAKE_CURRENT_LIST_DIR}/cmake_consumer_common.cmake")

if(NOT PROJECT_VERSION MATCHES "^([0-9]+)\\.([0-9]+)\\.([0-9]+)$")
  message(FATAL_ERROR
    "package_install_test: PROJECT_VERSION must be major.minor.patch, got '${PROJECT_VERSION}'")
endif()
set(_major "${CMAKE_MATCH_1}")
set(_minor "${CMAKE_MATCH_2}")
set(_patch "${CMAKE_MATCH_3}")
math(EXPR _next_patch "${_patch} + 1")
math(EXPR _next_minor "${_minor} + 1")
math(EXPR _next_major "${_major} + 1")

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

string(REGEX MATCHALL "add_library\\(KumikoKit::kumikokit-core"
       _core_targets "${_targets_text}")
list(LENGTH _core_targets _core_target_count)
if(NOT _core_target_count EQUAL 1)
  message(FATAL_ERROR
    "installed package defines KumikoKit::kumikokit-core "
    "${_core_target_count} times, expected once")
endif()

set(_version_test_root "${TEST_DIR}/version-tests")
file(MAKE_DIRECTORY "${_version_test_root}")

# Configures tests/package_version_test against _version_test_prefix and checks
# whether the requested version is accepted or refused for the expected
# installed version. No project is built.
function(check_package_version requested expected)
  set(_requested_tag "${requested}")
  if("${_requested_tag}" STREQUAL "")
    set(_requested_tag "none")
  endif()
  string(MAKE_C_IDENTIFIER
    "${_version_test_expected_version}_${_requested_tag}" _tag)
  set(_build "${_version_test_root}/${_tag}")
  set(_result "${_version_test_root}/${_tag}.txt")
  file(REMOVE_RECURSE "${_build}")
  file(REMOVE "${_result}")

  set(_configure "")
  kumikokit_configure_consumer(
    _configure "${SOURCE_DIR}/tests/package_version_test" "${_build}")
  list(APPEND _configure
    "-DCMAKE_PREFIX_PATH=${_version_test_prefix}"
    "-DKUMIKOKIT_REQUESTED_VERSION=${requested}"
    "-DKUMIKOKIT_RESULT_FILE=${_result}")
  execute_process(
    COMMAND ${_configure}
    RESULT_VARIABLE _config_result
    OUTPUT_VARIABLE _config_output
    ERROR_VARIABLE _config_error)
  if(NOT _config_result EQUAL 0)
    message(FATAL_ERROR
      "version test configure failed for request '${requested}':\n${_config_output}\n${_config_error}")
  endif()
  if(NOT EXISTS "${_result}")
    message(FATAL_ERROR
      "version test wrote no result for request '${requested}'")
  endif()

  set(_found "")
  set(_version "")
  set(_considered "")
  file(STRINGS "${_result}" _lines)
  foreach(_line IN LISTS _lines)
    if(_line MATCHES "^FOUND=(.*)$")
      set(_found "${CMAKE_MATCH_1}")
    elseif(_line MATCHES "^VERSION=(.*)$")
      set(_version "${CMAKE_MATCH_1}")
    elseif(_line MATCHES "^CONSIDERED=(.*)$")
      set(_considered "${CMAKE_MATCH_1}")
    endif()
  endforeach()

  if(expected STREQUAL "ACCEPT")
    if(NOT _found)
      message(FATAL_ERROR
        "expected version request '${requested}' to be accepted; considered [${_considered}]")
    endif()
    if(NOT _version STREQUAL _version_test_expected_version)
      message(FATAL_ERROR
        "version request '${requested}' accepted version '${_version}', expected '${_version_test_expected_version}'")
    endif()
  elseif(expected STREQUAL "REFUSE")
    if(_found)
      message(FATAL_ERROR
        "expected version request '${requested}' to be refused; found version '${_version}'")
    endif()
    string(FIND "${_considered}" "${_version_test_expected_version}"
           _considered_pos)
    if(_considered_pos EQUAL -1)
      message(FATAL_ERROR
        "version request '${requested}' was refused without considering '${_version_test_expected_version}' (considered [${_considered}])")
    endif()
  else()
    message(FATAL_ERROR
      "check_package_version: unknown expected answer '${expected}'")
  endif()
endfunction()

set(_version_test_prefix "${_prefix}")
set(_version_test_expected_version "${PROJECT_VERSION}")
check_package_version("" ACCEPT)
check_package_version("${_major}.${_minor}" ACCEPT)
check_package_version("${_major}.${_minor}.0" ACCEPT)
check_package_version("${PROJECT_VERSION}" ACCEPT)
check_package_version("${_major}.${_minor}.${_next_patch}" REFUSE)
check_package_version("${_major}.${_next_minor}.0" REFUSE)
check_package_version("${_next_major}.0.0" REFUSE)

set(_standin_prefix "${TEST_DIR}/standin-prefix")
set(_standin_cmake_dir "${_standin_prefix}/lib/cmake/KumikoKit")
file(MAKE_DIRECTORY "${_standin_cmake_dir}")
file(WRITE "${_standin_cmake_dir}/KumikoKitConfig.cmake"
  "# Stand-in package for version compatibility checks.\n")
include(CMakePackageConfigHelpers)
write_basic_package_version_file(
  "${_standin_cmake_dir}/KumikoKitConfigVersion.cmake"
  VERSION "${_major}.${_next_minor}.0"
  COMPATIBILITY "${PACKAGE_COMPATIBILITY}")
set(_version_test_prefix "${_standin_prefix}")
set(_version_test_expected_version "${_major}.${_next_minor}.0")
check_package_version("${_major}.${_minor}" REFUSE)

set(_configure "")
kumikokit_configure_consumer(
  _configure "${SOURCE_DIR}/tests/package_test" "${_app_build}")
list(APPEND _configure "-DCMAKE_PREFIX_PATH=${_prefix}")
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
