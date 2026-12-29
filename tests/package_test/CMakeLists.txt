cmake_minimum_required(VERSION 3.24)
project(KumikoKitPackageTest LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

find_package(KumikoKit REQUIRED)
add_executable(pkg_test main.cpp)
target_link_libraries(pkg_test PRIVATE KumikoKit::kumikokit-core)
