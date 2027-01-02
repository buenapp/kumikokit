# Configures and generates a small FetchContent consumer of the local source
# checkout. Nothing is downloaded and nothing is built; CMake checks the
# KumikoKit::kumikokit-core target name while generating.

cmake_minimum_required(VERSION 3.24)

foreach(_var SOURCE_DIR TEST_DIR GENERATOR)
  if(NOT DEFINED ${_var} OR "${${_var}}" STREQUAL "")
    message(FATAL_ERROR "source_package_test: ${_var} is required")
  endif()
endforeach()
include("${CMAKE_CURRENT_LIST_DIR}/cmake_consumer_common.cmake")

set(_app_build "${TEST_DIR}/app-build")
file(REMOVE_RECURSE "${TEST_DIR}")
file(MAKE_DIRECTORY "${TEST_DIR}")

set(_configure "")
kumikokit_configure_consumer(
  _configure "${SOURCE_DIR}/tests/source_package_test" "${_app_build}")
list(APPEND _configure "-DKUMIKOKIT_SOURCE_DIR=${SOURCE_DIR}")
execute_process(
  COMMAND ${_configure}
  RESULT_VARIABLE _result
  OUTPUT_VARIABLE _output
  ERROR_VARIABLE _error)
if(NOT _result EQUAL 0)
  message(FATAL_ERROR
    "configuring the source package consumer failed:\n${_output}\n${_error}")
endif()
message(STATUS "source package consumer configured and generated")
