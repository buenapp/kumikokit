cmake_minimum_required(VERSION 3.24)
# C is needed for the wayland-scanner generated protocol marshalling.
project(KumikoKit VERSION 0.1.0 LANGUAGES C CXX)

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
  src/core/loop_core.cpp
  src/raster/blend2d_canvas.cpp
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
    src/raster/d2d_canvas.cpp
  )
  target_link_libraries(kumikokit-core PUBLIC
    uiautomationcore imm32 shell32 d2d1 dwrite comdlg32)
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
      target_compile_definitions(kumikokit-core PRIVATE KUMIKOKIT_HAVE_ATSPI=1)
    else()
      message(STATUS "Kumiko Kit: libdbus-1 not found; AT-SPI bridge disabled")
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
        ${_wl_gen_sources})
      target_include_directories(kumikokit-core PRIVATE "${KUMIKOKIT_WL_GEN}")
      target_link_libraries(kumikokit-core PUBLIC PkgConfig::WAYLAND)
      set(KUMIKOKIT_PLATFORM_NAME "wayland" CACHE INTERNAL "Selected platform backend")
      add_subdirectory(tools/wlinject)
    else()
      pkg_check_modules(XCB REQUIRED IMPORTED_TARGET xcb xkbcommon
        xkbcommon-x11)
      pkg_check_modules(XCB_CURSOR IMPORTED_TARGET xcb-cursor)
      target_sources(kumikokit-core PRIVATE
        src/platform/unix_xcb/xcb_backend.cpp
        ${_unix_loop_source}
        src/platform/unix_common/notify_freedesktop.cpp
        src/platform/unix_common/theme_fallback.cpp
        src/platform/unix_common/freedesktop_folder_icon.cpp
        src/platform/unix_common/file_dialog_unix.cpp)
      target_link_libraries(kumikokit-core PUBLIC PkgConfig::XCB)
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
  COMPATIBILITY SameMajorVersion)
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
  if(KUMIKOKIT_HAVE_BACKEND AND DBUS_FOUND AND UNIX AND NOT APPLE
     AND NOT CMAKE_SYSTEM_NAME STREQUAL "Haiku")
    add_executable(atspi_runtime_test tests/atspi_runtime_test.cpp)
    target_link_libraries(atspi_runtime_test PRIVATE kumikokit-core)
    find_program(DBUS_RUN_SESSION dbus-run-session)
    find_program(AT_SPI_BUS_LAUNCHER at-spi-bus-launcher
      PATHS /usr/libexec /usr/local/libexec)
    if(DBUS_RUN_SESSION AND AT_SPI_BUS_LAUNCHER)
      add_test(NAME atspi_runtime_test
        COMMAND ${DBUS_RUN_SESSION} -- /bin/sh
          ${CMAKE_CURRENT_SOURCE_DIR}/tests/run_atspi_runtime.sh
          ${AT_SPI_BUS_LAUNCHER} $<TARGET_FILE:atspi_runtime_test>)
    else()
      add_test(NAME atspi_runtime_test COMMAND atspi_runtime_test)
    endif()
    set_tests_properties(atspi_runtime_test PROPERTIES
      SKIP_RETURN_CODE 77 TIMEOUT 60 RESOURCE_LOCK window_display)
  endif()
  if(KUMIKOKIT_HAVE_BACKEND)
    add_executable(file_dialog_api_test tests/file_dialog_api_test.cpp)
    target_link_libraries(file_dialog_api_test PRIVATE kumikokit-core)
    add_test(NAME file_dialog_api_test COMMAND file_dialog_api_test)
    if(UNIX AND NOT APPLE AND NOT CMAKE_SYSTEM_NAME STREQUAL "Haiku")
      add_executable(file_dialog_unix_test tests/file_dialog_unix_test.cpp)
      target_link_libraries(file_dialog_unix_test PRIVATE kumikokit-core)
      add_test(NAME file_dialog_unix_test COMMAND file_dialog_unix_test)
      set_tests_properties(file_dialog_unix_test PROPERTIES TIMEOUT 60)
    endif()
  endif()
  if(KUMIKOKIT_HAVE_BACKEND)
    add_executable(window_lifetime_test tests/window_lifetime_test.cpp)
    target_link_libraries(window_lifetime_test PRIVATE kumikokit-core)
    if(APPLE)
      set_source_files_properties(tests/window_lifetime_test.cpp PROPERTIES
        LANGUAGE OBJCXX COMPILE_OPTIONS "-std=c++20;-fobjc-arc")
    endif()
    add_test(NAME window_lifetime_test COMMAND window_lifetime_test)
    set_tests_properties(window_lifetime_test PROPERTIES
      SKIP_RETURN_CODE 77 TIMEOUT 60)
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
    add_test(NAME input_lifetime_test COMMAND input_lifetime_test)
    set_tests_properties(input_lifetime_test PROPERTIES
      SKIP_RETURN_CODE 77 TIMEOUT 60)
  endif()
  if(WIN32)
    add_executable(smoke_d2d tests/smoke_d2d.cpp)
    target_include_directories(smoke_d2d PRIVATE src)
    target_link_libraries(smoke_d2d PRIVATE kumikokit-core)
    add_executable(win32_a11y_test tests/win32_a11y_test.cpp)
    target_link_libraries(win32_a11y_test PRIVATE kumikokit-core
      uiautomationcore ole32 oleaut32)
    add_test(NAME win32_a11y_test COMMAND win32_a11y_test)
    set_tests_properties(win32_a11y_test PROPERTIES
      SKIP_RETURN_CODE 77 TIMEOUT 60)
  endif()
  if(APPLE)
    add_executable(smoke_cg tests/smoke_cg.cpp)
    target_include_directories(smoke_cg PRIVATE src)
    target_link_libraries(smoke_cg PRIVATE kumikokit-core)
    add_test(NAME smoke_cg
             COMMAND smoke_cg ${CMAKE_CURRENT_BINARY_DIR}/smoke_cg.png)
    add_executable(macos_a11y_test tests/macos_a11y_test.mm)
    set_source_files_properties(tests/macos_a11y_test.mm PROPERTIES
      LANGUAGE OBJCXX COMPILE_OPTIONS "-std=c++20;-fobjc-arc")
    target_link_libraries(macos_a11y_test PRIVATE kumikokit-core)
    add_test(NAME macos_a11y_test COMMAND macos_a11y_test)
    set_tests_properties(macos_a11y_test PROPERTIES
      SKIP_RETURN_CODE 77 TIMEOUT 60)
  endif()
  if(CMAKE_SYSTEM_NAME STREQUAL "Haiku")
    add_executable(smoke_haiku tests/smoke_haiku.cpp)
    target_include_directories(smoke_haiku PRIVATE src)
    target_link_libraries(smoke_haiku PRIVATE kumikokit-core)
    add_test(NAME smoke_haiku
             COMMAND smoke_haiku ${CMAKE_CURRENT_BINARY_DIR}/smoke_haiku.png)
    add_executable(haiku_threads_test tests/haiku_threads_test.cpp)
    target_link_libraries(haiku_threads_test PRIVATE kumikokit-core)
    add_test(NAME haiku_threads_test COMMAND haiku_threads_test)
  endif()
  if(NOT WIN32)
    if(CMAKE_SYSTEM_NAME STREQUAL "Haiku")
      set(KUMIKOKIT_TEST_FONT
          "/boot/system/data/fonts/ttfonts/NotoSans-Regular.ttf")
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
             COMMAND smoke_raster
               ${KUMIKOKIT_TEST_FONT}
               ${CMAKE_CURRENT_BINARY_DIR}/smoke_raster.png)
    add_test(NAME widgets_test COMMAND widgets_test)
  endif()
endif()
