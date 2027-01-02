cmake_minimum_required(VERSION 3.24)
project(KumikoKitSourcePackageTest LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT DEFINED KUMIKOKIT_SOURCE_DIR OR "${KUMIKOKIT_SOURCE_DIR}" STREQUAL "")
  message(FATAL_ERROR "KUMIKOKIT_SOURCE_DIR is required")
endif()

set(FETCHCONTENT_FULLY_DISCONNECTED ON CACHE BOOL "" FORCE)
set(KUMIKOKIT_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(KUMIKOKIT_BUILD_DEMOS OFF CACHE BOOL "" FORCE)
include(FetchContent)
FetchContent_Declare(kumikokit SOURCE_DIR "${KUMIKOKIT_SOURCE_DIR}")
FetchContent_MakeAvailable(kumikokit)

if(NOT TARGET kumikokit-core)
  message(FATAL_ERROR "KumikoKit source build has no kumikokit-core target")
endif()
if(NOT TARGET KumikoKit::kumikokit-core)
  message(FATAL_ERROR
    "KumikoKit source build has no KumikoKit::kumikokit-core target")
endif()

add_executable(pkg_test "${CMAKE_CURRENT_LIST_DIR}/../package_test/main.cpp")
target_link_libraries(pkg_test PRIVATE KumikoKit::kumikokit-core)
