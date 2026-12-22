# wlinject — synthetic input injector for headless Wayland testing
# (wlr virtual keyboard/pointer protocols; XMLs vendored under protocols/).

pkg_check_modules(WLINJECT_DEPS REQUIRED IMPORTED_TARGET wayland-client
  xkbcommon)
find_program(WAYLAND_SCANNER wayland-scanner REQUIRED)

set(WLINJECT_GEN "${CMAKE_CURRENT_BINARY_DIR}/wlinject-gen")
file(MAKE_DIRECTORY "${WLINJECT_GEN}")
set(_wlinject_gen_sources "")
foreach(_proto virtual-keyboard-unstable-v1 wlr-virtual-pointer-unstable-v1)
  set(_xml "${CMAKE_CURRENT_SOURCE_DIR}/protocols/${_proto}.xml")
  set(_header "${WLINJECT_GEN}/${_proto}-client.h")
  set(_code "${WLINJECT_GEN}/${_proto}-protocol.c")
  add_custom_command(
    OUTPUT "${_header}" "${_code}"
    COMMAND "${WAYLAND_SCANNER}" client-header "${_xml}" "${_header}"
    COMMAND "${WAYLAND_SCANNER}" private-code "${_xml}" "${_code}"
    DEPENDS "${_xml}"
    VERBATIM)
  list(APPEND _wlinject_gen_sources "${_code}")
endforeach()

add_executable(wlinject wlinject.cpp ${_wlinject_gen_sources})
target_include_directories(wlinject PRIVATE "${WLINJECT_GEN}")
target_link_libraries(wlinject PRIVATE PkgConfig::WLINJECT_DEPS)
