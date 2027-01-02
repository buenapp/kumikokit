cmake_minimum_required(VERSION 3.24)
# C is needed for the wayland-scanner generated protocol marshalling.
project(KumikoKit VERSION 0.1.2 LANGUAGES C CXX)
set(KUMIKOKIT_PACKAGE_COMPATIBILITY SameMinorVersion)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(KUMIKOKIT_BUILD_DEMOS "Build Kumiko Kit demo applications" ON)
option(KUMIKOKIT_BUILD_TESTS "Build Kumiko Kit tests" ON)
option(KUMIKOKIT_WAYLAND "Use the Wayland backend instead of XCB on Unix" OFF)
option(KUMIKOKIT_WIN32_NATIVE_CANVAS
       "Paint Win32 windows with Direct2D and DirectWrite instead of Blend2D"
       ON)
option(KUMIKOKIT_MACOS_NATIVE_CANVAS
       "Paint macOS windows with Core Graphics and Core Text instead of Blend2D"
       ON)
option(KUMIKOKIT_HAIKU_NATIVE_CANVAS
       "Paint Haiku windows with BView and BFont instead of Blend2D" ON)
option(KUMIKOKIT_TREE_CONNECTIONS
       "Draw Explorer-style tree connectors and boxed expanders (default ON)" ON)

# --- Vendored dependencies -------------------------------------------------

set(ASMJIT_DIR "${CMAKE_CURRENT_SOURCE_DIR}/third_party/asmjit" CACHE PATH
    "Location of asmjit")
set(BLEND2D_STATIC ON CACHE BOOL "Build blend2d static")
add_subdirectory(third_party/blend2d)

# --- Kumiko Kit core ----------------------------------------------------------

add_library(kumikokit-core STATIC
  src/core/app_loop.cpp
  src/core/drop_host.cpp
  src/core/drop_utils.cpp
  src/core/loop_core.cpp
  src/core/url.cpp
  src/raster/blend2d_canvas.cpp
  src/raster/font_family.cpp
  src/raster/path.cpp
  src/raster/image.cpp
  src/raster/text_layout.cpp
  src/ui/a11y.cpp
  src/ui/view.cpp
  src/ui/root_view.cpp
  src/ui/widget.cpp
  src/ui/button.cpp
  src/ui/icon_button.cpp
  src/ui/toolbar_button.cpp
  src/ui/tab_strip.cpp
  src/ui/text_edit.cpp
  src/ui/textfield.cpp
  src/ui/textarea.cpp
  src/ui/theme.cpp
  src/ui/scrollview.cpp
  src/ui/listview.cpp
  src/ui/codeview.cpp
  src/ui/textview.cpp
  src/ui/label.cpp
  src/ui/imageview.cpp
  src/ui/splitview.cpp
  src/ui/menubar.cpp
  src/ui/overlay.cpp
  src/ui/dialog.cpp
  src/ui/tree_row.cpp
  src/ui/tree_icons.cpp
  src/ui/checkbox.cpp
  src/ui/radio.cpp
  src/ui/switch.cpp
  src/ui/combobox.cpp
  src/ui/tabs.cpp
  src/ui/progressbar.cpp
  src/ui/slider.cpp
  src/ui/groupbox.cpp
  src/ui/tooltip.cpp
)
add_library(KumikoKit::kumikokit-core ALIAS kumikokit-core)

if(WIN32)
  target_sources(kumikokit-core PRIVATE
    src/platform/win32/win32_a11y.cpp
    src/platform/win32/win32_backend.cpp
    src/platform/win32/win32_clipboard.cpp
    src/platform/win32/win32_menu.cpp
    src/platform/win32/win32_notify.cpp
    src/platform/win32/win32_theme.cpp
    src/platform/win32/win32_folder_icon.cpp
    src/platform/win32/win32_file_dialog.cpp
    src/platform/win32/win32_drop.cpp
    src/platform/win32/win32_open_url.cpp
    src/raster/d2d_canvas.cpp
  )
  target_link_libraries(kumikokit-core PUBLIC
    uiautomationcore imm32 shell32 ole32 uuid d2d1 dwrite comdlg32)
  target_compile_definitions(kumikokit-core PRIVATE UNICODE _UNICODE
    KUMIKOKIT_WIN32_NATIVE_CANVAS=$<BOOL:${KUMIKOKIT_WIN32_NATIVE_CANVAS}>)
  set(KUMIKOKIT_HAVE_BACKEND ON)
  set(KUMIKOKIT_PLATFORM_NAME "win32" CACHE INTERNAL "Selected platform backend")
elseif(APPLE)
  enable_language(OBJCXX)
  target_sources(kumikokit-core PRIVATE
    src/platform/macos/macos_backend.mm
    src/platform/macos/macos_clipboard.mm
    src/platform/macos/macos_notify.mm
    src/platform/macos/macos_theme.mm
    src/platform/macos/macos_folder_icon.mm
    src/platform/macos/macos_file_dialog.mm
    src/platform/macos/macos_drop.mm
    src/platform/macos/macos_open_url.mm
    src/raster/cg_canvas.cpp
  )
  target_compile_options(kumikokit-core PRIVATE
    $<$<COMPILE_LANGUAGE:OBJCXX>:-std=c++20>
    $<$<COMPILE_LANGUAGE:OBJCXX>:-fobjc-arc>
  )
  target_compile_definitions(kumikokit-core PRIVATE
    KUMIKOKIT_MACOS_NATIVE_CANVAS=$<BOOL:${KUMIKOKIT_MACOS_NATIVE_CANVAS}>)
  target_link_libraries(kumikokit-core PUBLIC
    "-framework Cocoa" "-framework CoreGraphics" "-framework CoreText"
    "-framework ImageIO" "-framework UniformTypeIdentifiers")
  set(KUMIKOKIT_PLATFORM_NAME "macos" CACHE INTERNAL "Selected platform backend")
  set(KUMIKOKIT_HAVE_BACKEND ON)
elseif(UNIX AND NOT APPLE)
  if(CMAKE_SYSTEM_NAME STREQUAL "Haiku")
    target_sources(kumikokit-core PRIVATE
      src/platform/haiku/haiku_backend.cpp
      src/platform/haiku/haiku_clipboard.cpp
      src/platform/haiku/haiku_notify.cpp
      src/platform/haiku/haiku_theme.cpp
      src/platform/haiku/haiku_folder_icon.cpp
      src/platform/haiku/haiku_file_dialog.cpp
      src/platform/haiku/haiku_drop.cpp
      src/platform/haiku/haiku_open_url.cpp
      src/raster/haiku_canvas.cpp
    )
    target_compile_definitions(kumikokit-core PRIVATE
      KUMIKOKIT_HAIKU_NATIVE_CANVAS=$<BOOL:${KUMIKOKIT_HAIKU_NATIVE_CANVAS}>)
    target_link_libraries(kumikokit-core PUBLIC be tracker)
    set(KUMIKOKIT_PLATFORM_NAME "haiku" CACHE INTERNAL "Selected platform backend")
  else()
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(DBUS QUIET IMPORTED_TARGET dbus-1)
    if(DBUS_FOUND)
      target_sources(kumikokit-core PRIVATE
        src/platform/unix_common/atspi_bridge.cpp)
      target_link_libraries(kumikokit-core PUBLIC PkgConfig::DBUS)
      target_compile_definitions(kumikokit-core PRIVATE
        KUMIKOKIT_HAVE_ATSPI=1 KUMIKOKIT_HAVE_IBUS=1)
    else()
      message(STATUS "Kumiko Kit: libdbus-1 not found; AT-SPI bridge and IBus IME disabled")
    endif()
    pkg_check_modules(FONTCONFIG QUIET IMPORTED_TARGET fontconfig)
    if(FONTCONFIG_FOUND)
      target_link_libraries(kumikokit-core PUBLIC PkgConfig::FONTCONFIG)
      target_compile_definitions(kumikokit-core PRIVATE
        KUMIKOKIT_HAVE_FONTCONFIG=1)
    else()
      message(STATUS "Kumiko Kit: fontconfig not found; named font families disabled")
    endif()
    # Linux polls with epoll; the BSDs keep kqueue. Both implement the
    # loop interface declared in unix_loop.h.
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
      set(_unix_loop_source src/platform/unix_common/epoll_loop.cpp)
    else()
      set(_unix_loop_source src/platform/unix_common/kqueue_loop.cpp)
    endif()
    if(KUMIKOKIT_WAYLAND)
      pkg_check_modules(WAYLAND REQUIRED IMPORTED_TARGET wayland-client
        xkbcommon)
      pkg_check_modules(WAYLAND_PROTOCOLS REQUIRED wayland-protocols)
      pkg_get_variable(WAYLAND_PROTOCOLS_DIR wayland-protocols pkgdatadir)
      find_program(WAYLAND_SCANNER wayland-scanner REQUIRED)

      set(KUMIKOKIT_WL_GEN "${CMAKE_BINARY_DIR}/wayland-gen")
      file(MAKE_DIRECTORY "${KUMIKOKIT_WL_GEN}")
      set(_wl_protocols
        stable/xdg-shell/xdg-shell.xml
        stable/viewporter/viewporter.xml
        staging/fractional-scale/fractional-scale-v1.xml
        unstable/text-input/text-input-unstable-v3.xml
        unstable/xdg-decoration/xdg-decoration-unstable-v1.xml)
      set(_wl_gen_sources "")
      foreach(_proto ${_wl_protocols})
        get_filename_component(_name "${_proto}" NAME_WE)
        set(_header "${KUMIKOKIT_WL_GEN}/${_name}-client.h")
        set(_code "${KUMIKOKIT_WL_GEN}/${_name}-protocol.c")
        add_custom_command(
          OUTPUT "${_header}" "${_code}"
          COMMAND "${WAYLAND_SCANNER}" client-header
                  "${WAYLAND_PROTOCOLS_DIR}/${_proto}" "${_header}"
          COMMAND "${WAYLAND_SCANNER}" private-code
                  "${WAYLAND_PROTOCOLS_DIR}/${_proto}" "${_code}"
          DEPENDS "${WAYLAND_PROTOCOLS_DIR}/${_proto}"
          VERBATIM)
        list(APPEND _wl_gen_sources "${_code}")
      endforeach()

      target_sources(kumikokit-core PRIVATE
        src/platform/wayland/wayland_backend.cpp
        src/platform/wayland/wayland_clipboard.cpp
        ${_unix_loop_source}
        src/platform/unix_common/notify_freedesktop.cpp
        src/platform/unix_common/theme_fallback.cpp
        src/platform/unix_common/freedesktop_folder_icon.cpp
        src/platform/unix_common/file_dialog_unix.cpp
        src/platform/unix_common/open_url_unix.cpp
        ${_wl_gen_sources})
      target_include_directories(kumikokit-core PRIVATE "${KUMIKOKIT_WL_GEN}")
      target_link_libraries(kumikokit-core PUBLIC PkgConfig::WAYLAND)
      set(KUMIKOKIT_PLATFORM_NAME "wayland" CACHE INTERNAL "Selected platform backend")
      add_subdirectory(tools/wlinject)
    else()
      pkg_check_modules(XCB REQUIRED IMPORTED_TARGET xcb xkbcommon
        xkbcommon-x11)
      pkg_check_modules(XCB_XKB IMPORTED_TARGET xcb-xkb)
      pkg_check_modules(XCB_CURSOR IMPORTED_TARGET xcb-cursor)
      target_sources(kumikokit-core PRIVATE
        src/platform/unix_xcb/xcb_backend.cpp
        src/platform/unix_xcb/ibus_ime.cpp
        ${_unix_loop_source}
        src/platform/unix_common/notify_freedesktop.cpp
        src/platform/unix_common/theme_fallback.cpp
        src/platform/unix_common/freedesktop_folder_icon.cpp
        src/platform/unix_common/file_dialog_unix.cpp
        src/platform/unix_common/open_url_unix.cpp)
      target_link_libraries(kumikokit-core PUBLIC PkgConfig::XCB)
      if(XCB_XKB_FOUND)
        target_compile_definitions(kumikokit-core PRIVATE
          KUMIKOKIT_HAVE_XCB_XKB=1)
        target_link_libraries(kumikokit-core PUBLIC PkgConfig::XCB_XKB)
      endif()
      if(XCB_CURSOR_FOUND)
        target_compile_definitions(kumikokit-core PRIVATE
          KUMIKOKIT_HAVE_XCB_CURSOR=1)
        target_link_libraries(kumikokit-core PUBLIC PkgConfig::XCB_CURSOR)
      endif()
      set(KUMIKOKIT_PLATFORM_NAME "xcb" CACHE INTERNAL "Selected platform backend")
    endif()
  endif()
  set(KUMIKOKIT_HAVE_BACKEND ON)
else()
  set(KUMIKOKIT_HAVE_BACKEND OFF)
  message(STATUS "Kumiko Kit: no platform backend for this OS yet; "
                 "building core+raster only (demos disabled)")
endif()

target_include_directories(kumikokit-core
  PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
  PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src
)
target_link_libraries(kumikokit-core PUBLIC blend2d)
target_compile_definitions(kumikokit-core PUBLIC
  KUMIKOKIT_TREE_CONNECTIONS=$<BOOL:${KUMIKOKIT_TREE_CONNECTIONS}>)

if(MSVC)
  target_compile_options(kumikokit-core PRIVATE /W4 /permissive- /utf-8)
else()
  target_compile_options(kumikokit-core PRIVATE -Wall -Wextra)
endif()

# --- Installation -----------------------------------------------------------

# Recreate exactly the public PkgConfig:: targets this build linked, decided
# from the exported link interface rather than the consumer machine.
get_target_property(_kumikokit_export_links kumikokit-core
                    INTERFACE_LINK_LIBRARIES)
set(_kumikokit_pkg_config_lines "")
foreach(_dependency IN LISTS _kumikokit_export_links)
  if(_dependency MATCHES "^PkgConfig::(.+)$")
    set(_pkg_target "${CMAKE_MATCH_1}")
    if(_pkg_target STREQUAL "DBUS")
      list(APPEND _kumikokit_pkg_config_lines
        "pkg_check_modules(DBUS REQUIRED IMPORTED_TARGET dbus-1)")
    elseif(_pkg_target STREQUAL "XCB")
      list(APPEND _kumikokit_pkg_config_lines
        "pkg_check_modules(XCB REQUIRED IMPORTED_TARGET xcb xkbcommon xkbcommon-x11)")
    elseif(_pkg_target STREQUAL "XCB_XKB")
      list(APPEND _kumikokit_pkg_config_lines
        "pkg_check_modules(XCB_XKB REQUIRED IMPORTED_TARGET xcb-xkb)")
    elseif(_pkg_target STREQUAL "XCB_CURSOR")
      list(APPEND _kumikokit_pkg_config_lines
        "pkg_check_modules(XCB_CURSOR REQUIRED IMPORTED_TARGET xcb-cursor)")
    elseif(_pkg_target STREQUAL "WAYLAND")
      list(APPEND _kumikokit_pkg_config_lines
        "pkg_check_modules(WAYLAND REQUIRED IMPORTED_TARGET wayland-client xkbcommon)")
    elseif(_pkg_target STREQUAL "FONTCONFIG")
      list(APPEND _kumikokit_pkg_config_lines
        "pkg_check_modules(FONTCONFIG REQUIRED IMPORTED_TARGET fontconfig)")
    else()
      message(FATAL_ERROR
        "KumikoKitConfig.cmake.in has no modules for PkgConfig::${_pkg_target}")
    endif()
  endif()
endforeach()
set(KUMIKOKIT_PACKAGE_PKGCONFIG_CODE "")
if(_kumikokit_pkg_config_lines)
  set(KUMIKOKIT_PACKAGE_PKGCONFIG_CODE "find_dependency(PkgConfig)")
  foreach(_line IN LISTS _kumikokit_pkg_config_lines)
    string(APPEND KUMIKOKIT_PACKAGE_PKGCONFIG_CODE "\n${_line}")
  endforeach()
endif()

# Consumers link the exported target: find_package(KumikoKit) then link
# KumikoKit::kumikokit-core. The vendored blend2d installs its own package
# config alongside, so the dependency resolves from the same prefix.
install(TARGETS kumikokit-core
  EXPORT KumikoKitTargets
  ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}"
  LIBRARY DESTINATION "${CMAKE_INSTALL_LIBDIR}"
  RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}"
  INCLUDES DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}")

install(DIRECTORY include/kumikokit
  DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}")

install(EXPORT KumikoKitTargets
  NAMESPACE KumikoKit::
  DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/KumikoKit")

include(CMakePackageConfigHelpers)
configure_package_config_file(
  "${CMAKE_CURRENT_SOURCE_DIR}/cmake/KumikoKitConfig.cmake.in"
  "${CMAKE_CURRENT_BINARY_DIR}/KumikoKitConfig.cmake"
  INSTALL_DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/KumikoKit"
  NO_SET_AND_CHECK_MACRO NO_CHECK_REQUIRED_COMPONENTS_MACRO)
write_basic_package_version_file(
  "${CMAKE_CURRENT_BINARY_DIR}/KumikoKitConfigVersion.cmake"
  VERSION "${PROJECT_VERSION}"
  COMPATIBILITY "${KUMIKOKIT_PACKAGE_COMPATIBILITY}")
install(FILES
  "${CMAKE_CURRENT_BINARY_DIR}/KumikoKitConfig.cmake"
  "${CMAKE_CURRENT_BINARY_DIR}/KumikoKitConfigVersion.cmake"
  DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/KumikoKit")

# --- Demos and tests --------------------------------------------------------

if(KUMIKOKIT_BUILD_DEMOS AND KUMIKOKIT_HAVE_BACKEND)
  add_executable(kumikokit-hello demos/hello/main.cpp)
  target_link_libraries(kumikokit-hello PRIVATE kumikokit-core)
  target_compile_definitions(kumikokit-hello PRIVATE
                             KUMIKOKIT_PLATFORM_NAME="${KUMIKOKIT_PLATFORM_NAME}")
  add_executable(kumikokit-widgets demos/widgets/main.cpp)
  target_link_libraries(kumikokit-widgets PRIVATE kumikokit-core)
  target_compile_definitions(kumikokit-widgets PRIVATE
                             KUMIKOKIT_PLATFORM_NAME="${KUMIKOKIT_PLATFORM_NAME}")
  add_executable(kumikokit-gallery demos/gallery/main.cpp)
  target_link_libraries(kumikokit-gallery PRIVATE kumikokit-core)
  target_compile_definitions(kumikokit-gallery PRIVATE
                             KUMIKOKIT_PLATFORM_NAME="${KUMIKOKIT_PLATFORM_NAME}")
endif()

if(KUMIKOKIT_BUILD_TESTS)
  enable_testing()
  add_executable(smoke_raster tests/smoke_raster.cpp)
  target_include_directories(smoke_raster PRIVATE src)
  target_link_libraries(smoke_raster PRIVATE kumikokit-core)
  add_executable(widgets_test tests/widgets_test.cpp)
  target_include_directories(widgets_test PRIVATE src)
  target_link_libraries(widgets_test PRIVATE kumikokit-core)
  if(MSVC)
    target_compile_options(widgets_test PRIVATE /bigobj)
  endif()
  add_executable(font_family_test tests/font_family_test.cpp)
  target_include_directories(font_family_test PRIVATE src)
  target_link_libraries(font_family_test PRIVATE kumikokit-core)
  if(WIN32)
    target_compile_definitions(font_family_test PRIVATE
      KUMIKOKIT_TEST_NATIVE_CANVAS=$<BOOL:${KUMIKOKIT_WIN32_NATIVE_CANVAS}>)
  elseif(APPLE)
    target_compile_definitions(font_family_test PRIVATE
      KUMIKOKIT_TEST_NATIVE_CANVAS=$<BOOL:${KUMIKOKIT_MACOS_NATIVE_CANVAS}>)
  elseif(CMAKE_SYSTEM_NAME STREQUAL "Haiku")
    target_compile_definitions(font_family_test PRIVATE
      KUMIKOKIT_TEST_NATIVE_CANVAS=$<BOOL:${KUMIKOKIT_HAIKU_NATIVE_CANVAS}>)
  endif()
  add_executable(canvas_path_test tests/canvas_path_test.cpp)
  target_include_directories(canvas_path_test PRIVATE src)
  target_link_libraries(canvas_path_test PRIVATE kumikokit-core)
  if(WIN32)
    target_compile_definitions(canvas_path_test PRIVATE
      KUMIKOKIT_TEST_NATIVE_CANVAS=$<BOOL:${KUMIKOKIT_WIN32_NATIVE_CANVAS}>)
  elseif(APPLE)
    target_compile_definitions(canvas_path_test PRIVATE
      KUMIKOKIT_TEST_NATIVE_CANVAS=$<BOOL:${KUMIKOKIT_MACOS_NATIVE_CANVAS}>)
  elseif(CMAKE_SYSTEM_NAME STREQUAL "Haiku")
    target_compile_definitions(canvas_path_test PRIVATE
      KUMIKOKIT_TEST_NATIVE_CANVAS=$<BOOL:${KUMIKOKIT_HAIKU_NATIVE_CANVAS}>)
  endif()
  add_executable(tab_stops_test tests/tab_stops_test.cpp)
  target_link_libraries(tab_stops_test PRIVATE kumikokit-core)
  add_executable(run_background_test tests/run_background_test.cpp)
  target_link_libraries(run_background_test PRIVATE kumikokit-core)
  add_executable(drop_test tests/drop_test.cpp)
  target_include_directories(drop_test PRIVATE src)
  target_link_libraries(drop_test PRIVATE kumikokit-core)
  if(KUMIKOKIT_HAVE_BACKEND)
    add_test(NAME package_install_test
      COMMAND ${CMAKE_COMMAND}
        "-DBUILD_DIR=${CMAKE_CURRENT_BINARY_DIR}"
        "-DSOURCE_DIR=${CMAKE_CURRENT_SOURCE_DIR}"
        "-DTEST_DIR=${CMAKE_CURRENT_BINARY_DIR}/package_install_test"
        "-DPROJECT_VERSION=${PROJECT_VERSION}"
        "-DPACKAGE_COMPATIBILITY=${KUMIKOKIT_PACKAGE_COMPATIBILITY}"
        "-DGENERATOR=${CMAKE_GENERATOR}"
        "-DGENERATOR_PLATFORM=${CMAKE_GENERATOR_PLATFORM}"
        "-DGENERATOR_TOOLSET=${CMAKE_GENERATOR_TOOLSET}"
        "-DCONFIG=$<CONFIG>"
        "-DMULTI_CONFIG=$<BOOL:${CMAKE_CONFIGURATION_TYPES}>"
        "-DEXE_SUFFIX=${CMAKE_EXECUTABLE_SUFFIX}"
        "-DCXX_COMPILER=${CMAKE_CXX_COMPILER}"
        "-DCXX_FLAGS=${CMAKE_CXX_FLAGS}"
        "-DLINKER_FLAGS=${CMAKE_EXE_LINKER_FLAGS}"
        -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/package_install_test.cmake)
    set_tests_properties(package_install_test PROPERTIES
      TIMEOUT 180 RUN_SERIAL TRUE)
    add_test(NAME source_package_test
      COMMAND ${CMAKE_COMMAND}
        "-DSOURCE_DIR=${CMAKE_CURRENT_SOURCE_DIR}"
        "-DTEST_DIR=${CMAKE_CURRENT_BINARY_DIR}/source_package_test"
        "-DGENERATOR=${CMAKE_GENERATOR}"
        "-DGENERATOR_PLATFORM=${CMAKE_GENERATOR_PLATFORM}"
        "-DGENERATOR_TOOLSET=${CMAKE_GENERATOR_TOOLSET}"
        "-DCONFIG=$<CONFIG>"
        "-DMULTI_CONFIG=$<BOOL:${CMAKE_CONFIGURATION_TYPES}>"
        "-DCXX_COMPILER=${CMAKE_CXX_COMPILER}"
        "-DCXX_FLAGS=${CMAKE_CXX_FLAGS}"
        "-DLINKER_FLAGS=${CMAKE_EXE_LINKER_FLAGS}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/source_package_test.cmake")
    set_tests_properties(source_package_test PROPERTIES
      TIMEOUT 180 RUN_SERIAL TRUE)
  endif()
  if(KUMIKOKIT_HAVE_BACKEND AND DBUS_FOUND AND UNIX AND NOT APPLE
     AND NOT CMAKE_SYSTEM_NAME STREQUAL "Haiku")
    add_executable(atspi_runtime_test tests/atspi_runtime_test.cpp)
    target_link_libraries(atspi_runtime_test PRIVATE kumikokit-core)
    if(KUMIKOKIT_PLATFORM_NAME STREQUAL "xcb")
      target_compile_definitions(atspi_runtime_test PRIVATE
        KUMIKOKIT_TEST_X11=1)
      target_link_libraries(atspi_runtime_test PRIVATE PkgConfig::XCB)
    elseif(KUMIKOKIT_PLATFORM_NAME STREQUAL "wayland")
      pkg_check_modules(WAYLAND_SERVER IMPORTED_TARGET wayland-server)
      if(WAYLAND_SERVER_FOUND)
        target_compile_definitions(atspi_runtime_test PRIVATE
          KUMIKOKIT_TEST_WAYLAND=1)
        target_sources(atspi_runtime_test PRIVATE
          tests/wayland_test_server.cpp)
        set(_atspi_wl_gen "${CMAKE_CURRENT_BINARY_DIR}/atspi-wayland-gen")
        file(MAKE_DIRECTORY "${_atspi_wl_gen}")
        foreach(_proto stable/xdg-shell/xdg-shell.xml
                       unstable/text-input/text-input-unstable-v3.xml)
          get_filename_component(_name "${_proto}" NAME_WE)
          set(_header "${_atspi_wl_gen}/${_name}-server.h")
          add_custom_command(
            OUTPUT "${_header}"
            COMMAND "${WAYLAND_SCANNER}" server-header
                    "${WAYLAND_PROTOCOLS_DIR}/${_proto}" "${_header}"
            DEPENDS "${WAYLAND_PROTOCOLS_DIR}/${_proto}"
            VERBATIM)
          target_sources(atspi_runtime_test PRIVATE "${_header}")
        endforeach()
        target_include_directories(atspi_runtime_test PRIVATE
          "${_atspi_wl_gen}")
        target_link_libraries(atspi_runtime_test PRIVATE
          PkgConfig::WAYLAND_SERVER)
      endif()
    endif()
    find_program(DBUS_RUN_SESSION dbus-run-session)
    find_program(AT_SPI_BUS_LAUNCHER at-spi-bus-launcher
      PATHS /usr/libexec /usr/local/libexec)
    if(DBUS_RUN_SESSION AND AT_SPI_BUS_LAUNCHER)
      add_test(NAME atspi_runtime_test
        COMMAND ${DBUS_RUN_SESSION} -- /bin/sh
          ${CMAKE_CURRENT_SOURCE_DIR}/tests/run_atspi_runtime.sh
          ${AT_SPI_BUS_LAUNCHER} "$<TARGET_FILE:atspi_runtime_test>")
    else()
      add_test(NAME atspi_runtime_test
               COMMAND "$<TARGET_FILE:atspi_runtime_test>")
    endif()
    set_tests_properties(atspi_runtime_test PROPERTIES
      SKIP_RETURN_CODE 77 TIMEOUT 60 RESOURCE_LOCK window_display)
  endif()
  if(KUMIKOKIT_HAVE_BACKEND)
    add_executable(file_dialog_api_test tests/file_dialog_api_test.cpp)
    target_include_directories(file_dialog_api_test PRIVATE src)
    target_link_libraries(file_dialog_api_test PRIVATE kumikokit-core)
    add_test(NAME file_dialog_api_test
             COMMAND "$<TARGET_FILE:file_dialog_api_test>")
    if(UNIX AND NOT APPLE AND NOT CMAKE_SYSTEM_NAME STREQUAL "Haiku")
      add_executable(file_dialog_unix_test tests/file_dialog_unix_test.cpp)
      target_link_libraries(file_dialog_unix_test PRIVATE kumikokit-core)
      add_test(NAME file_dialog_unix_test
               COMMAND "$<TARGET_FILE:file_dialog_unix_test>")
      set_tests_properties(file_dialog_unix_test PROPERTIES TIMEOUT 60)
    endif()
    add_executable(textarea_layout_test tests/textarea_layout_test.cpp)
    target_link_libraries(textarea_layout_test PRIVATE kumikokit-core)
    target_compile_definitions(textarea_layout_test PRIVATE
      KUMIKOKIT_TEST_TEXTAREA_BASE_STYLE=1)
    add_test(NAME textarea_layout_test
             COMMAND "$<TARGET_FILE:textarea_layout_test>")
    set_tests_properties(textarea_layout_test PROPERTIES TIMEOUT 60)

    add_executable(textarea_lines_test tests/textarea_lines_test.cpp)
    target_link_libraries(textarea_lines_test PRIVATE kumikokit-core)
    add_test(NAME textarea_lines_test
             COMMAND "$<TARGET_FILE:textarea_lines_test>")
    set_tests_properties(textarea_lines_test PROPERTIES TIMEOUT 60)

    add_executable(textarea_notify_test tests/textarea_notify_test.cpp)
    target_link_libraries(textarea_notify_test PRIVATE kumikokit-core)
    target_compile_definitions(textarea_notify_test PRIVATE
      KUMIKOKIT_TEST_TEXTAREA_NOTIFY=1)
    add_test(NAME textarea_notify_test
             COMMAND "$<TARGET_FILE:textarea_notify_test>")
    set_tests_properties(textarea_notify_test PROPERTIES TIMEOUT 60)

    add_executable(open_url_test tests/open_url_test.cpp)
    target_include_directories(open_url_test PRIVATE src)
    target_link_libraries(open_url_test PRIVATE kumikokit-core)
    if(UNIX AND NOT APPLE AND NOT CMAKE_SYSTEM_NAME STREQUAL "Haiku")
      target_compile_definitions(open_url_test PRIVATE
        KUMIKOKIT_TEST_OPEN_URL_UNIX=1)
    endif()
    add_test(NAME open_url_test
             COMMAND "$<TARGET_FILE:open_url_test>")
    set_tests_properties(open_url_test PROPERTIES TIMEOUT 120)
  endif()
  if(KUMIKOKIT_HAVE_BACKEND)
    add_executable(window_lifetime_test tests/window_lifetime_test.cpp)
    target_link_libraries(window_lifetime_test PRIVATE kumikokit-core)
    if(APPLE)
      set_source_files_properties(tests/window_lifetime_test.cpp PROPERTIES
        LANGUAGE OBJCXX COMPILE_OPTIONS "-std=c++20;-fobjc-arc")
    elseif(KUMIKOKIT_PLATFORM_NAME STREQUAL "xcb")
      target_compile_definitions(window_lifetime_test PRIVATE
        KUMIKOKIT_TEST_XCB=1)
      target_link_libraries(window_lifetime_test PRIVATE PkgConfig::XCB)
    endif()
    add_test(NAME window_lifetime_test
             COMMAND "$<TARGET_FILE:window_lifetime_test>")
    set_tests_properties(window_lifetime_test PROPERTIES
      SKIP_RETURN_CODE 77 TIMEOUT 60 RESOURCE_LOCK window_display)

    add_executable(window_title_test tests/window_title_test.cpp)
    target_link_libraries(window_title_test PRIVATE kumikokit-core)
    if(APPLE)
      set_source_files_properties(tests/window_title_test.cpp PROPERTIES
        LANGUAGE OBJCXX COMPILE_OPTIONS "-std=c++20;-fobjc-arc")
    elseif(KUMIKOKIT_PLATFORM_NAME STREQUAL "xcb")
      target_compile_definitions(window_title_test PRIVATE
        KUMIKOKIT_TEST_XCB=1)
      target_link_libraries(window_title_test PRIVATE PkgConfig::XCB)
    elseif(KUMIKOKIT_PLATFORM_NAME STREQUAL "wayland")
      pkg_check_modules(WAYLAND_TITLE_SERVER QUIET IMPORTED_TARGET
        wayland-server)
      if(WAYLAND_TITLE_SERVER_FOUND)
        target_compile_definitions(window_title_test PRIVATE
          KUMIKOKIT_TEST_WAYLAND=1)
        target_sources(window_title_test PRIVATE
          tests/wayland_test_server.cpp)
        set(_title_wl_gen "${CMAKE_CURRENT_BINARY_DIR}/title-wayland-gen")
        file(MAKE_DIRECTORY "${_title_wl_gen}")
        foreach(_proto stable/xdg-shell/xdg-shell.xml
                       unstable/text-input/text-input-unstable-v3.xml)
          get_filename_component(_name "${_proto}" NAME_WE)
          set(_header "${_title_wl_gen}/${_name}-server.h")
          add_custom_command(
            OUTPUT "${_header}"
            COMMAND "${WAYLAND_SCANNER}" server-header
                    "${WAYLAND_PROTOCOLS_DIR}/${_proto}" "${_header}"
            DEPENDS "${WAYLAND_PROTOCOLS_DIR}/${_proto}"
            VERBATIM)
          target_sources(window_title_test PRIVATE "${_header}")
        endforeach()
        target_include_directories(window_title_test PRIVATE
          "${_title_wl_gen}")
        target_link_libraries(window_title_test PRIVATE
          PkgConfig::WAYLAND_TITLE_SERVER)
      endif()
    endif()
    add_test(NAME window_title_test
             COMMAND "$<TARGET_FILE:window_title_test>")
    set_tests_properties(window_title_test PROPERTIES
      SKIP_RETURN_CODE 77 TIMEOUT 60 RESOURCE_LOCK window_display)
  endif()

  # Needs a way to send input: window messages, AppKit calls or, on Wayland,
  # the compositor in wayland_test_server.cpp.
  set(_input_test_sources "")
  if(WIN32 OR APPLE)
    set(_input_test_sources tests/input_lifetime_test.cpp)
  elseif(KUMIKOKIT_PLATFORM_NAME STREQUAL "wayland")
    pkg_check_modules(WAYLAND_SERVER IMPORTED_TARGET wayland-server)
    if(WAYLAND_SERVER_FOUND)
      set(_input_test_sources tests/input_lifetime_test.cpp
        tests/wayland_test_server.cpp)
      foreach(_proto stable/xdg-shell/xdg-shell.xml
                     unstable/text-input/text-input-unstable-v3.xml)
        get_filename_component(_name "${_proto}" NAME_WE)
        set(_header "${KUMIKOKIT_WL_GEN}/${_name}-server.h")
        add_custom_command(
          OUTPUT "${_header}"
          COMMAND "${WAYLAND_SCANNER}" server-header
                  "${WAYLAND_PROTOCOLS_DIR}/${_proto}" "${_header}"
          DEPENDS "${WAYLAND_PROTOCOLS_DIR}/${_proto}"
          VERBATIM)
        list(APPEND _input_test_sources "${_header}")
      endforeach()
    endif()
  endif()
  if(_input_test_sources)
    add_executable(input_lifetime_test ${_input_test_sources})
    target_link_libraries(input_lifetime_test PRIVATE kumikokit-core)
    if(WIN32)
      target_link_libraries(input_lifetime_test PRIVATE imm32)
    elseif(APPLE)
      set_source_files_properties(tests/input_lifetime_test.cpp PROPERTIES
        LANGUAGE OBJCXX COMPILE_OPTIONS "-std=c++20;-fobjc-arc")
    else()
      target_include_directories(input_lifetime_test PRIVATE
        "${KUMIKOKIT_WL_GEN}")
      target_link_libraries(input_lifetime_test PRIVATE
        PkgConfig::WAYLAND_SERVER)
    endif()
    add_test(NAME input_lifetime_test
             COMMAND "$<TARGET_FILE:input_lifetime_test>")
    set_tests_properties(input_lifetime_test PROPERTIES
      SKIP_RETURN_CODE 77 TIMEOUT 60 RESOURCE_LOCK window_display)
  endif()

  if(KUMIKOKIT_PLATFORM_NAME STREQUAL "xcb")
    add_executable(xcb_drop_test tests/xcb_drop_test.cpp)
    target_include_directories(xcb_drop_test PRIVATE src tests)
    target_compile_definitions(xcb_drop_test PRIVATE KUMIKOKIT_TEST_XCB=1)
    target_link_libraries(xcb_drop_test PRIVATE kumikokit-core PkgConfig::XCB)
    add_test(NAME xcb_drop_test COMMAND "$<TARGET_FILE:xcb_drop_test>")
    set_tests_properties(xcb_drop_test PROPERTIES
      SKIP_RETURN_CODE 77 TIMEOUT 90 RESOURCE_LOCK window_display)
    if(XCB_XKB_FOUND)
      add_executable(xcb_layout_test tests/xcb_layout_test.cpp)
      target_include_directories(xcb_layout_test PRIVATE src tests)
      target_link_libraries(xcb_layout_test PRIVATE kumikokit-core
        PkgConfig::XCB)
      foreach(_mode usde burst held repeat shift groups ctrl plain_dead
          failure)
        add_test(NAME xcb_layout_${_mode}_test
                 COMMAND "$<TARGET_FILE:xcb_layout_test>" ${_mode})
      endforeach()
      set_tests_properties(xcb_layout_usde_test xcb_layout_burst_test
        xcb_layout_held_test xcb_layout_repeat_test xcb_layout_shift_test
        xcb_layout_groups_test xcb_layout_ctrl_test
        xcb_layout_plain_dead_test xcb_layout_failure_test PROPERTIES
        SKIP_RETURN_CODE 77 TIMEOUT 60 RESOURCE_LOCK window_display)
    endif()
  elseif(KUMIKOKIT_PLATFORM_NAME STREQUAL "wayland")
    pkg_check_modules(WAYLAND_DROP_SERVER QUIET IMPORTED_TARGET wayland-server)
    if(WAYLAND_DROP_SERVER_FOUND)
      set(_drop_test_sources tests/wayland_drop_test.cpp
        tests/wayland_test_server.cpp)
      foreach(_proto stable/xdg-shell/xdg-shell.xml
                     unstable/text-input/text-input-unstable-v3.xml)
        get_filename_component(_name "${_proto}" NAME_WE)
        set(_header "${KUMIKOKIT_WL_GEN}/${_name}-server.h")
        add_custom_command(
          OUTPUT "${_header}"
          COMMAND "${WAYLAND_SCANNER}" server-header
                  "${WAYLAND_PROTOCOLS_DIR}/${_proto}" "${_header}"
          DEPENDS "${WAYLAND_PROTOCOLS_DIR}/${_proto}"
          VERBATIM)
        list(APPEND _drop_test_sources "${_header}")
      endforeach()
      add_executable(wayland_drop_test ${_drop_test_sources})
      target_include_directories(wayland_drop_test PRIVATE
        src tests "${KUMIKOKIT_WL_GEN}")
      target_link_libraries(wayland_drop_test PRIVATE kumikokit-core
        PkgConfig::WAYLAND_DROP_SERVER)
      add_test(NAME wayland_drop_test
               COMMAND "$<TARGET_FILE:wayland_drop_test>")
      add_test(NAME wayland_drop_legacy_test
               COMMAND "$<TARGET_FILE:wayland_drop_test>" legacy)
      set_tests_properties(wayland_drop_test wayland_drop_legacy_test
        PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 90 RESOURCE_LOCK window_display)
    endif()
  endif()
  if(KUMIKOKIT_PLATFORM_NAME STREQUAL "xcb" AND DBUS_FOUND)
    add_executable(xcb_ibus_test tests/xcb_ibus_test.cpp)
    target_include_directories(xcb_ibus_test PRIVATE src)
    target_link_libraries(xcb_ibus_test PRIVATE kumikokit-core PkgConfig::DBUS)
    add_executable(xcb_ibus_review_test tests/xcb_ibus_review_test.cpp)
    target_include_directories(xcb_ibus_review_test PRIVATE src tests)
    target_link_libraries(xcb_ibus_review_test PRIVATE kumikokit-core
      PkgConfig::DBUS)
    find_program(DBUS_RUN_SESSION dbus-run-session)
    if(DBUS_RUN_SESSION)
      add_test(NAME xcb_ibus_test
               COMMAND ${DBUS_RUN_SESSION} -- $<TARGET_FILE:xcb_ibus_test>)
      add_test(NAME xcb_plain_key_test
               COMMAND ${DBUS_RUN_SESSION} -- $<TARGET_FILE:xcb_ibus_test> plain)
      add_test(NAME xcb_ibus_dead_test
               COMMAND ${DBUS_RUN_SESSION} -- $<TARGET_FILE:xcb_ibus_review_test> dead)
      add_test(NAME xcb_ibus_quit_test
               COMMAND ${DBUS_RUN_SESSION} -- $<TARGET_FILE:xcb_ibus_review_test> quit)
      add_test(NAME xcb_ibus_hang_test
               COMMAND ${DBUS_RUN_SESSION} -- $<TARGET_FILE:xcb_ibus_review_test> hang)
      add_test(NAME xcb_ibus_forward_test
               COMMAND ${DBUS_RUN_SESSION} -- $<TARGET_FILE:xcb_ibus_review_test> forward)
      add_test(NAME xcb_ibus_switch_test
               COMMAND ${DBUS_RUN_SESSION} -- $<TARGET_FILE:xcb_ibus_review_test> switch)
      add_test(NAME xcb_ibus_password_test
               COMMAND ${DBUS_RUN_SESSION} -- $<TARGET_FILE:xcb_ibus_review_test> password)
      add_test(NAME xcb_ibus_autotype_test
               COMMAND ${DBUS_RUN_SESSION} -- $<TARGET_FILE:xcb_ibus_review_test> autotype)
      add_test(NAME xcb_ibus_reconnect_test
               COMMAND ${DBUS_RUN_SESSION} -- $<TARGET_FILE:xcb_ibus_review_test> reconnect)
      add_test(NAME xcb_ibus_instant_close_test
               COMMAND ${DBUS_RUN_SESSION} -- $<TARGET_FILE:xcb_ibus_review_test> instant_close)
      add_test(NAME xcb_ibus_repeat_test
               COMMAND ${DBUS_RUN_SESSION} -- $<TARGET_FILE:xcb_ibus_review_test> repeat)
      add_test(NAME xcb_ibus_repeat_forward_test
               COMMAND ${DBUS_RUN_SESSION} -- $<TARGET_FILE:xcb_ibus_review_test> repeat_forward)
      add_test(NAME xcb_ibus_space_repeat_test
               COMMAND ${DBUS_RUN_SESSION} -- $<TARGET_FILE:xcb_ibus_review_test> space_repeat)
      add_test(NAME xcb_ibus_textarea_test
               COMMAND ${DBUS_RUN_SESSION} -- $<TARGET_FILE:xcb_ibus_review_test> textarea)
      add_test(NAME xcb_ibus_click_cancel_test
               COMMAND ${DBUS_RUN_SESSION} -- $<TARGET_FILE:xcb_ibus_review_test> click_cancel)
      add_test(NAME xcb_ibus_lifetime_test
               COMMAND ${DBUS_RUN_SESSION} -- $<TARGET_FILE:xcb_ibus_review_test> lifetime)
      add_test(NAME xcb_ibus_preedit_click_test
               COMMAND ${DBUS_RUN_SESSION} -- $<TARGET_FILE:xcb_ibus_review_test> preedit_click)
      add_test(NAME xcb_ibus_preedit_focus_test
               COMMAND ${DBUS_RUN_SESSION} -- $<TARGET_FILE:xcb_ibus_review_test> preedit_focus)
      add_test(NAME xcb_ibus_preedit_refused_test
               COMMAND ${DBUS_RUN_SESSION} -- $<TARGET_FILE:xcb_ibus_review_test> preedit_refused)
      add_test(NAME xcb_ibus_preedit_drop_test
               COMMAND ${DBUS_RUN_SESSION} -- $<TARGET_FILE:xcb_ibus_review_test> preedit_drop)
      if(XCB_XKB_FOUND)
        add_test(NAME xcb_ibus_layout_dead_test
                 COMMAND ${DBUS_RUN_SESSION} -- $<TARGET_FILE:xcb_ibus_review_test> layout_dead)
        add_test(NAME xcb_ibus_layout_compose_test
                 COMMAND ${DBUS_RUN_SESSION} -- $<TARGET_FILE:xcb_ibus_review_test> layout_compose)
        add_test(NAME xcb_ibus_layout_forward_test
                 COMMAND ${DBUS_RUN_SESSION} -- $<TARGET_FILE:xcb_ibus_review_test> layout_forward)
        add_test(NAME xcb_ibus_layout_shift_test
                 COMMAND ${DBUS_RUN_SESSION} -- $<TARGET_FILE:xcb_ibus_review_test> layout_shift)
        add_test(NAME xcb_ibus_layout_shift_forward_test
                 COMMAND ${DBUS_RUN_SESSION} -- $<TARGET_FILE:xcb_ibus_review_test> layout_shift_forward)
      endif()
      set_tests_properties(xcb_ibus_test xcb_plain_key_test
        xcb_ibus_dead_test xcb_ibus_quit_test xcb_ibus_hang_test
        xcb_ibus_forward_test xcb_ibus_switch_test xcb_ibus_password_test
        xcb_ibus_autotype_test xcb_ibus_reconnect_test
        xcb_ibus_instant_close_test xcb_ibus_repeat_test
        xcb_ibus_repeat_forward_test xcb_ibus_space_repeat_test
        xcb_ibus_textarea_test xcb_ibus_click_cancel_test
        xcb_ibus_lifetime_test xcb_ibus_preedit_click_test
        xcb_ibus_preedit_focus_test xcb_ibus_preedit_refused_test
        xcb_ibus_preedit_drop_test PROPERTIES
        SKIP_RETURN_CODE 77 TIMEOUT 60 RESOURCE_LOCK window_display)
      if(XCB_XKB_FOUND)
        set_tests_properties(xcb_ibus_layout_dead_test
          xcb_ibus_layout_compose_test xcb_ibus_layout_forward_test
          xcb_ibus_layout_shift_test xcb_ibus_layout_shift_forward_test
          PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 60
          RESOURCE_LOCK window_display)
      endif()
      set_tests_properties(xcb_ibus_quit_test PROPERTIES TIMEOUT 15)
    endif()
  endif()
  if(WIN32)
    add_executable(smoke_d2d tests/smoke_d2d.cpp)
    target_include_directories(smoke_d2d PRIVATE src)
    target_link_libraries(smoke_d2d PRIVATE kumikokit-core)
    add_test(NAME smoke_d2d
             COMMAND "$<TARGET_FILE:smoke_d2d>"
               "${CMAKE_CURRENT_BINARY_DIR}/smoke_d2d.png")
    add_executable(win32_a11y_test tests/win32_a11y_test.cpp)
    target_link_libraries(win32_a11y_test PRIVATE kumikokit-core
      uiautomationcore ole32 oleaut32)
    add_test(NAME win32_a11y_test COMMAND "$<TARGET_FILE:win32_a11y_test>")
    set_tests_properties(win32_a11y_test PROPERTIES
      SKIP_RETURN_CODE 77 TIMEOUT 60 RESOURCE_LOCK window_display)
    add_executable(win32_session_end_test tests/win32_session_end_test.cpp)
    target_link_libraries(win32_session_end_test PRIVATE kumikokit-core)
    add_test(NAME win32_session_end_test
             COMMAND "$<TARGET_FILE:win32_session_end_test>")
    set_tests_properties(win32_session_end_test PROPERTIES
      SKIP_RETURN_CODE 77 TIMEOUT 60 RESOURCE_LOCK window_display)
    add_executable(win32_menu_test tests/win32_menu_test.cpp)
    target_link_libraries(win32_menu_test PRIVATE kumikokit-core)
    add_test(NAME win32_menu_test COMMAND "$<TARGET_FILE:win32_menu_test>")
    set_tests_properties(win32_menu_test PROPERTIES
      SKIP_RETURN_CODE 77 TIMEOUT 60 RESOURCE_LOCK window_display)
    add_executable(win32_drop_test tests/win32_drop_test.cpp)
    target_include_directories(win32_drop_test PRIVATE src)
    target_link_libraries(win32_drop_test PRIVATE kumikokit-core ole32)
    add_test(NAME win32_drop_test COMMAND "$<TARGET_FILE:win32_drop_test>")
    add_test(NAME win32_drop_no_apartment_test
             COMMAND "$<TARGET_FILE:win32_drop_test>" no_apartment)
    set_tests_properties(win32_drop_test win32_drop_no_apartment_test
      PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 60 RESOURCE_LOCK window_display)
    add_executable(native_metrics_test tests/native_metrics_test.cpp)
    target_link_libraries(native_metrics_test PRIVATE kumikokit-core)
    add_test(NAME native_metrics_test
             COMMAND "$<TARGET_FILE:native_metrics_test>")
    set_tests_properties(native_metrics_test PROPERTIES
      SKIP_RETURN_CODE 77 TIMEOUT 60 RESOURCE_LOCK window_display)
  endif()
  if(APPLE)
    add_executable(smoke_cg tests/smoke_cg.cpp)
    target_include_directories(smoke_cg PRIVATE src)
    target_link_libraries(smoke_cg PRIVATE kumikokit-core)
    add_test(NAME smoke_cg
             COMMAND "$<TARGET_FILE:smoke_cg>"
               "${CMAKE_CURRENT_BINARY_DIR}/smoke_cg.png")
    add_executable(macos_a11y_test tests/macos_a11y_test.mm)
    set_source_files_properties(tests/macos_a11y_test.mm PROPERTIES
      LANGUAGE OBJCXX COMPILE_OPTIONS "-std=c++20;-fobjc-arc")
    target_link_libraries(macos_a11y_test PRIVATE kumikokit-core)
    add_test(NAME macos_a11y_test
             COMMAND "$<TARGET_FILE:macos_a11y_test>")
    set_tests_properties(macos_a11y_test PROPERTIES
      SKIP_RETURN_CODE 77 TIMEOUT 60 RESOURCE_LOCK window_display)
    add_executable(macos_key_test tests/macos_key_test.mm)
    set_source_files_properties(tests/macos_key_test.mm PROPERTIES
      LANGUAGE OBJCXX COMPILE_OPTIONS "-std=c++20;-fobjc-arc")
    target_link_libraries(macos_key_test PRIVATE kumikokit-core)
    add_test(NAME macos_key_test COMMAND "$<TARGET_FILE:macos_key_test>")
    set_tests_properties(macos_key_test PROPERTIES
      SKIP_RETURN_CODE 77 TIMEOUT 60 RESOURCE_LOCK window_display)
    add_executable(macos_quit_test tests/macos_quit_test.mm)
    set_source_files_properties(tests/macos_quit_test.mm PROPERTIES
      LANGUAGE OBJCXX COMPILE_OPTIONS "-std=c++20;-fobjc-arc")
    target_link_libraries(macos_quit_test PRIVATE kumikokit-core)
    add_test(NAME macos_quit_test COMMAND "$<TARGET_FILE:macos_quit_test>")
    set_tests_properties(macos_quit_test PROPERTIES
      SKIP_RETURN_CODE 77 TIMEOUT 60 RESOURCE_LOCK window_display)
    add_executable(macos_menu_test tests/macos_menu_test.mm)
    set_source_files_properties(tests/macos_menu_test.mm PROPERTIES
      LANGUAGE OBJCXX COMPILE_OPTIONS "-std=c++20;-fobjc-arc")
    target_link_libraries(macos_menu_test PRIVATE kumikokit-core)
    add_test(NAME macos_menu_test COMMAND "$<TARGET_FILE:macos_menu_test>")
    set_tests_properties(macos_menu_test PROPERTIES
      SKIP_RETURN_CODE 77 TIMEOUT 60 RESOURCE_LOCK window_display)
    add_executable(macos_drop_test tests/macos_drop_test.mm)
    set_source_files_properties(tests/macos_drop_test.mm PROPERTIES
      LANGUAGE OBJCXX COMPILE_OPTIONS "-std=c++20;-fobjc-arc")
    target_include_directories(macos_drop_test PRIVATE src)
    target_link_libraries(macos_drop_test PRIVATE kumikokit-core)
    add_test(NAME macos_drop_test COMMAND "$<TARGET_FILE:macos_drop_test>")
    set_tests_properties(macos_drop_test PROPERTIES
      SKIP_RETURN_CODE 77 TIMEOUT 60 RESOURCE_LOCK window_display)
    add_executable(native_metrics_test tests/native_metrics_test.cpp)
    set_source_files_properties(tests/native_metrics_test.cpp PROPERTIES
      LANGUAGE OBJCXX COMPILE_OPTIONS "-std=c++20;-fobjc-arc")
    target_link_libraries(native_metrics_test PRIVATE kumikokit-core)
    add_test(NAME native_metrics_test
             COMMAND "$<TARGET_FILE:native_metrics_test>")
    set_tests_properties(native_metrics_test PROPERTIES
      SKIP_RETURN_CODE 77 TIMEOUT 60 RESOURCE_LOCK window_display)
    set_tests_properties(macos_a11y_test macos_key_test macos_quit_test
      macos_menu_test macos_drop_test native_metrics_test
      window_lifetime_test window_title_test input_lifetime_test
      PROPERTIES FAIL_REGULAR_EXPRESSION "FAIL")
  endif()
  if(CMAKE_SYSTEM_NAME STREQUAL "Haiku")
    add_executable(smoke_haiku tests/smoke_haiku.cpp)
    target_include_directories(smoke_haiku PRIVATE src)
    target_link_libraries(smoke_haiku PRIVATE kumikokit-core)
    add_test(NAME smoke_haiku
             COMMAND "$<TARGET_FILE:smoke_haiku>"
               "${CMAKE_CURRENT_BINARY_DIR}/smoke_haiku.png")
    add_executable(haiku_threads_test tests/haiku_threads_test.cpp)
    target_link_libraries(haiku_threads_test PRIVATE kumikokit-core)
    add_test(NAME haiku_threads_test
             COMMAND "$<TARGET_FILE:haiku_threads_test>")
    add_test(NAME haiku_quit_close_handler_test
             COMMAND "$<TARGET_FILE:haiku_threads_test>" --quit-close-handler)
    add_test(NAME haiku_quit_be_window_test
             COMMAND "$<TARGET_FILE:haiku_threads_test>" --quit-be-window)
    add_test(NAME haiku_quit_paint_test
             COMMAND "$<TARGET_FILE:haiku_threads_test>" --quit-paint)
    add_test(NAME haiku_quit_timer_test
             COMMAND "$<TARGET_FILE:haiku_threads_test>" --quit-timer)
    add_test(NAME haiku_quit_key_test
             COMMAND "$<TARGET_FILE:haiku_threads_test>" --quit-key)
    add_test(NAME haiku_close_last_window_test
             COMMAND "$<TARGET_FILE:haiku_threads_test>" --close-last-window)
    set_tests_properties(haiku_threads_test haiku_quit_close_handler_test
      haiku_quit_be_window_test haiku_quit_paint_test
      haiku_quit_timer_test haiku_quit_key_test
      haiku_close_last_window_test PROPERTIES
      RESOURCE_LOCK window_display)
    add_executable(haiku_drop_test tests/haiku_drop_test.cpp)
    target_include_directories(haiku_drop_test PRIVATE src)
    target_link_libraries(haiku_drop_test PRIVATE kumikokit-core)
    add_test(NAME haiku_drop_test COMMAND "$<TARGET_FILE:haiku_drop_test>")
    set_tests_properties(haiku_drop_test PROPERTIES
      SKIP_RETURN_CODE 77 TIMEOUT 60 RESOURCE_LOCK window_display)
    add_executable(native_metrics_test tests/native_metrics_test.cpp)
    target_link_libraries(native_metrics_test PRIVATE kumikokit-core)
    add_test(NAME native_metrics_test
             COMMAND "$<TARGET_FILE:native_metrics_test>")
    set_tests_properties(native_metrics_test PROPERTIES
      SKIP_RETURN_CODE 77 TIMEOUT 60 RESOURCE_LOCK window_display)
  endif()
  if(CMAKE_SYSTEM_NAME STREQUAL "Haiku")
    set(KUMIKOKIT_TEST_FONT
        "/boot/system/data/fonts/ttfonts/NotoSans-Regular.ttf")
  elseif(WIN32)
    if(NOT DEFINED ENV{WINDIR} OR "$ENV{WINDIR}" STREQUAL "")
      message(FATAL_ERROR
        "smoke_raster needs Segoe UI from the Windows Fonts folder, but WINDIR is not set")
    endif()
    file(TO_CMAKE_PATH "$ENV{WINDIR}" _kumikokit_windir)
    string(REGEX REPLACE "/+$" "" _kumikokit_windir "${_kumikokit_windir}")
    set(KUMIKOKIT_TEST_FONT "${_kumikokit_windir}/Fonts/segoeui.ttf")
    if(NOT EXISTS "${KUMIKOKIT_TEST_FONT}")
      message(FATAL_ERROR
        "smoke_raster needs Segoe UI at ${KUMIKOKIT_TEST_FONT}, but the font is missing; check WINDIR")
    endif()
  else()
    # Distros install DejaVu under different roots; fall back to the
    # FreeBSD path so a missing font is reported by the test itself.
    find_file(KUMIKOKIT_TEST_FONT DejaVuSans.ttf
      PATHS /usr/local/share/fonts/dejavu
            /usr/share/fonts/truetype/dejavu
            /usr/share/fonts/dejavu
      NO_DEFAULT_PATH)
    if(NOT KUMIKOKIT_TEST_FONT)
      set(KUMIKOKIT_TEST_FONT
          "/usr/local/share/fonts/dejavu/DejaVuSans.ttf")
    endif()
  endif()
  add_test(NAME smoke_raster
           COMMAND "$<TARGET_FILE:smoke_raster>"
             "${KUMIKOKIT_TEST_FONT}"
             "${CMAKE_CURRENT_BINARY_DIR}/smoke_raster.png")
  add_test(NAME font_family_test
           COMMAND "$<TARGET_FILE:font_family_test>" "${KUMIKOKIT_TEST_FONT}")
  set_tests_properties(font_family_test PROPERTIES
    SKIP_RETURN_CODE 77 TIMEOUT 120 RESOURCE_LOCK window_display)
  add_test(NAME canvas_path_test
           COMMAND "$<TARGET_FILE:canvas_path_test>")
  set_tests_properties(canvas_path_test PROPERTIES
    SKIP_RETURN_CODE 77 TIMEOUT 120 RESOURCE_LOCK window_display)
  if(UNIX AND NOT APPLE AND NOT CMAKE_SYSTEM_NAME STREQUAL "Haiku"
     AND FONTCONFIG_FOUND)
    get_filename_component(_kumikokit_test_font_dir
      "${KUMIKOKIT_TEST_FONT}" DIRECTORY)
    set(_kumikokit_fc_conf
      "${CMAKE_CURRENT_BINARY_DIR}/kumikokit-test-fontconfig.conf")
    set(_kumikokit_fc_cache
      "${CMAKE_CURRENT_BINARY_DIR}/kumikokit-test-fontconfig-cache")
    file(MAKE_DIRECTORY "${_kumikokit_fc_cache}")
    file(WRITE "${_kumikokit_fc_conf}"
"<?xml version=\"1.0\"?>
<!DOCTYPE fontconfig SYSTEM \"urn:fontconfig:fonts.dtd\">
<fontconfig>
  <dir>${_kumikokit_test_font_dir}</dir>
  <cachedir>${_kumikokit_fc_cache}</cachedir>
</fontconfig>
")
    set_tests_properties(font_family_test PROPERTIES
      ENVIRONMENT "FONTCONFIG_FILE=${_kumikokit_fc_conf}")
  endif()
  add_test(NAME widgets_test COMMAND "$<TARGET_FILE:widgets_test>")
  set_tests_properties(widgets_test PROPERTIES RESOURCE_LOCK window_display)
  add_test(NAME tab_stops_test COMMAND "$<TARGET_FILE:tab_stops_test>")
  set_tests_properties(tab_stops_test PROPERTIES RESOURCE_LOCK window_display
    TIMEOUT 60)
  add_test(NAME run_background_test COMMAND "$<TARGET_FILE:run_background_test>")
  set_tests_properties(run_background_test PROPERTIES RESOURCE_LOCK
    window_display TIMEOUT 60)
  add_test(NAME drop_test COMMAND "$<TARGET_FILE:drop_test>")
  set_tests_properties(drop_test PROPERTIES TIMEOUT 60)
endif()
