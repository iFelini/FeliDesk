cmake_minimum_required(VERSION 3.24)
set(CMAKE_POLICY_DEFAULT_CMP0077 NEW)
set(CMAKE_POLICY_DEFAULT_CMP0091 NEW)
project(FeliDesk VERSION 1.14.1 LANGUAGES C CXX)

if(WIN32)
  if(NOT MSVC)
    message(FATAL_ERROR "FeliDesk for Windows is built with MSVC.")
  endif()
  enable_language(RC)
elseif(NOT CMAKE_SYSTEM_NAME STREQUAL "Linux")
  message(FATAL_ERROR "FeliDesk is built for Windows (MSVC) or Linux.")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)
set(BUILD_SHARED_LIBS OFF)

if(WIN32)
  set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
  add_compile_definitions(UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN _WIN32_WINNT=0x0A00 _CRT_SECURE_NO_WARNINGS)
  add_compile_options($<$<COMPILE_LANGUAGE:C,CXX>:/utf-8> $<$<COMPILE_LANGUAGE:C,CXX>:/guard:cf> $<$<COMPILE_LANGUAGE:C,CXX>:/MP>)
  add_link_options(/guard:cf /DYNAMICBASE /NXCOMPAT /CETCOMPAT)
  # the libraries a program needs at start-up are taken from System32 only, never from its folder
  add_link_options(/DEPENDENTLOADFLAG:0x800)
else()
  # position independent, read-only relocations, immediate binding, non-executable stack
  add_compile_options($<$<COMPILE_LANGUAGE:C,CXX>:-fPIE> $<$<COMPILE_LANGUAGE:C,CXX>:-fstack-protector-strong>
    $<$<COMPILE_LANGUAGE:C,CXX>:-D_FORTIFY_SOURCE=2>)
  add_link_options(-pie -Wl,-z,relro,-z,now,-z,noexecstack)
  find_package(Threads REQUIRED)
endif()

set(TP ${CMAKE_SOURCE_DIR}/third_party)
if(NOT EXISTS ${TP}/libdatachannel/CMakeLists.txt)
  message(FATAL_ERROR "Missing dependencies: run scripts/fetch-deps.ps1 first.")
endif()

# ---- Mbed TLS ----
set(ENABLE_PROGRAMS OFF CACHE BOOL "" FORCE)
set(ENABLE_TESTING OFF CACHE BOOL "" FORCE)
set(MBEDTLS_FATAL_WARNINGS OFF CACHE BOOL "" FORCE)
set(GEN_FILES OFF CACHE BOOL "" FORCE)
add_compile_definitions(MBEDTLS_USER_CONFIG_FILE="${CMAKE_SOURCE_DIR}/cmake/felidesk_mbedtls_config.h")
add_subdirectory(${TP}/mbedtls-3.6.8 ${CMAKE_BINARY_DIR}/mbedtls EXCLUDE_FROM_ALL)
# An imported wrapper keeps libdatachannel's install/export rules from requiring Mbed TLS targets.
add_library(MbedTLS::MbedTLS INTERFACE IMPORTED GLOBAL)
set_property(TARGET MbedTLS::MbedTLS PROPERTY INTERFACE_LINK_LIBRARIES mbedtls mbedx509 mbedcrypto)

# ---- libdatachannel (WebRTC data channels, ICE/STUN/TURN, WebSocket) ----
set(USE_MBEDTLS ON CACHE BOOL "" FORCE)
set(NO_MEDIA ON CACHE BOOL "" FORCE)
set(NO_EXAMPLES ON CACHE BOOL "" FORCE)
set(NO_TESTS ON CACHE BOOL "" FORCE)
add_subdirectory(${TP}/libdatachannel ${CMAKE_BINARY_DIR}/libdatachannel EXCLUDE_FROM_ALL)

# ---- Opus ----
set(OPUS_STATIC_RUNTIME ON CACHE BOOL "" FORCE)
set(OPUS_BUILD_PROGRAMS OFF CACHE BOOL "" FORCE)
set(OPUS_BUILD_TESTING OFF CACHE BOOL "" FORCE)
set(OPUS_INSTALL_PKG_CONFIG_MODULE OFF CACHE BOOL "" FORCE)
set(OPUS_INSTALL_CMAKE_CONFIG_MODULE OFF CACHE BOOL "" FORCE)
add_subdirectory(${TP}/opus-1.5.2 ${CMAKE_BINARY_DIR}/opus EXCLUDE_FROM_ALL)

# ---- FeliDesk ----
if(WIN32)
  set(FD_WARNINGS /W4 /permissive- /wd4100 /wd4505 /external:anglebrackets /external:W0)
else()
  set(FD_WARNINGS -Wall -Wextra -Wno-unused-parameter)
endif()
include(CheckIPOSupported)
check_ipo_supported(RESULT FD_IPO)

function(fd_target name)
  target_include_directories(${name} PRIVATE ${CMAKE_SOURCE_DIR}/src ${CMAKE_BINARY_DIR}/generated)
  target_include_directories(${name} SYSTEM PRIVATE ${TP}/json)
  target_compile_options(${name} PRIVATE $<$<COMPILE_LANGUAGE:CXX>:${FD_WARNINGS}>)
endfunction()

configure_file(${CMAKE_SOURCE_DIR}/cmake/version.h.in ${CMAKE_BINARY_DIR}/generated/version.h)

# update settings: each file holds one public value
foreach(pair "FD_UPDATE_PUBLIC_KEY;update-key.pub")
  list(GET pair 0 name)
  list(GET pair 1 file)
  set(${name} "")
  if(EXISTS ${CMAKE_SOURCE_DIR}/resources/${file})
    file(READ ${CMAKE_SOURCE_DIR}/resources/${file} ${name})
    string(STRIP "${${name}}" ${name})
    if(NOT "${${name}}" MATCHES "^[A-Za-z0-9+/=._-]*$")
      message(FATAL_ERROR "resources/${file} holds unexpected characters")
    endif()
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${CMAKE_SOURCE_DIR}/resources/${file})
  endif()
endforeach()
configure_file(${CMAKE_SOURCE_DIR}/cmake/update_config.h.in ${CMAKE_BINARY_DIR}/generated/update_config.h @ONLY)

if(WIN32)
file(GLOB FD_CORE_SOURCES CONFIGURE_DEPENDS
  src/core/*.cpp src/crypto/*.cpp src/net/*.cpp src/session/*.cpp src/video/*.cpp
  src/audio/*.cpp src/input/*.cpp src/files/*.cpp src/update/*.cpp)
list(FILTER FD_CORE_SOURCES EXCLUDE REGEX "(crypto_mbed|openh264_codec|nvenc_codec|host_pipeline_x11|receiver_cpu|_posix|_x11|_pulse|_linux|_cairo)[.]cpp$")
add_library(fd_core STATIC ${FD_CORE_SOURCES})
fd_target(fd_core)
target_link_libraries(fd_core PUBLIC LibDataChannel::LibDataChannelStatic LibJuice::LibJuiceStatic opus mbedtls
  d3d11 dxgi dxguid mf mfplat mfuuid wmcodecdspuuid strmiids ole32 oleaut32 propsys avrt winmm
  bcrypt crypt32 ws2_32 iphlpapi shell32 shlwapi user32 gdi32 advapi32 windowscodecs winhttp mmdevapi version)

file(GLOB FD_UI_SOURCES CONFIGURE_DEPENDS src/ui/*.cpp)
list(FILTER FD_UI_SOURCES EXCLUDE REGEX "(_x11|_linux|_cairo)[.]cpp$")
add_library(fd_ui STATIC ${FD_UI_SOURCES})
fd_target(fd_ui)
target_link_libraries(fd_ui PUBLIC fd_core d2d1 dcomp dwrite dwmapi uxtheme comctl32 imm32 runtimeobject)

set(FD_RES ${CMAKE_SOURCE_DIR}/resources)
configure_file(${FD_RES}/app.rc.in ${CMAKE_BINARY_DIR}/generated/app.rc @ONLY)

add_executable(FeliDesk WIN32 src/app/main.cpp ${CMAKE_BINARY_DIR}/generated/app.rc)
fd_target(FeliDesk)
target_link_libraries(FeliDesk PRIVATE fd_ui)
target_link_options(FeliDesk PRIVATE /MANIFEST:NO)

configure_file(${CMAKE_SOURCE_DIR}/server/server.rc.in ${CMAKE_BINARY_DIR}/generated/server.rc @ONLY)
add_executable(FeliDeskServer server/main.cpp ${CMAKE_BINARY_DIR}/generated/server.rc)
fd_target(FeliDeskServer)
target_link_libraries(FeliDeskServer PRIVATE fd_core)

add_executable(felidesk_tests tests/test_main.cpp tests/netsim.cpp)
fd_target(felidesk_tests)
target_link_libraries(felidesk_tests PRIVATE fd_ui)
# the interface code needs version 6 of the common controls, like the application manifest
target_link_options(felidesk_tests PRIVATE
  "/MANIFESTDEPENDENCY:type='win32' name='Microsoft.Windows.Common-Controls' version='6.0.0.0' processorArchitecture='*' publicKeyToken='6595b64144ccf1df' language='*'")

# signs update releases (publisher only)
add_executable(felidesk_sign tools/sign.cpp)
fd_target(felidesk_sign)
target_link_libraries(felidesk_sign PRIVATE fd_core)

# the checks of what runs on both Windows and Linux
add_executable(felidesk_selftest tests/selftest.cpp)
fd_target(felidesk_selftest)
target_link_libraries(felidesk_selftest PRIVATE fd_core)
add_executable(felidesk_peercheck tests/peercheck.cpp)
fd_target(felidesk_peercheck)
target_link_libraries(felidesk_peercheck PRIVATE fd_core)

# checks a running FeliDeskServer from outside, with the real client code
add_executable(felidesk_linkcheck tools/linkcheck.cpp)
fd_target(felidesk_linkcheck)
target_link_libraries(felidesk_linkcheck PRIVATE fd_core)

# latency and frame rate benchmark (shows a probe window while it runs)
add_executable(felidesk_bench tests/bench.cpp)
fd_target(felidesk_bench)
target_link_libraries(felidesk_bench PRIVATE fd_core)

configure_file(${CMAKE_SOURCE_DIR}/installer/setup.rc.in ${CMAKE_BINARY_DIR}/generated/setup.rc @ONLY)
add_executable(FeliDeskSetup WIN32 installer/setup.cpp ${CMAKE_BINARY_DIR}/generated/setup.rc)
fd_target(FeliDeskSetup)
target_link_libraries(FeliDeskSetup PRIVATE fd_ui)
target_link_options(FeliDeskSetup PRIVATE /MANIFEST:NO)
add_dependencies(FeliDeskSetup FeliDesk FeliDeskServer)
# every embedded file must trigger a rebuild of the setup resources
file(GLOB FD_PAYLOAD_TEXTS CONFIGURE_DEPENDS ${CMAKE_SOURCE_DIR}/docs/*.md ${CMAKE_SOURCE_DIR}/licenses/*)
set_source_files_properties(${CMAKE_BINARY_DIR}/generated/setup.rc PROPERTIES OBJECT_DEPENDS
  "${CMAKE_BINARY_DIR}/bin/FeliDesk.exe;${CMAKE_BINARY_DIR}/bin/FeliDeskServer.exe;${FD_PAYLOAD_TEXTS}")

# the resource compiler does not report the pictures it embeds: rebuild when they change
set_property(SOURCE ${CMAKE_BINARY_DIR}/generated/app.rc ${CMAKE_BINARY_DIR}/generated/server.rc
  ${CMAKE_BINARY_DIR}/generated/setup.rc APPEND PROPERTY OBJECT_DEPENDS
  ${FD_RES}/felidesk.ico)

if(FD_IPO)
  set_target_properties(fd_core fd_ui FeliDesk FeliDeskServer FeliDeskSetup PROPERTIES
    INTERPROCEDURAL_OPTIMIZATION_RELEASE ON)
endif()
else()
# ---- Linux: the connection server first; the program with a screen follows (see docs/LINUX.md) ----
set(FD_LINUX_SOURCES
  src/core/util.cpp src/core/log.cpp src/core/executor.cpp
  src/crypto/crypto.cpp src/crypto/crypto_mbed.cpp
  src/net/envelope.cpp src/net/relay_policy.cpp src/net/server.cpp src/net/signaling.cpp
  src/core/fileio_posix.cpp src/core/config.cpp src/net/peer.cpp
  src/files/share.cpp src/files/share_posix.cpp src/files/transfer.cpp
  src/update/version.cpp src/update/updater_linux.cpp)
add_library(fd_core STATIC ${FD_LINUX_SOURCES})
fd_target(fd_core)
target_link_libraries(fd_core PUBLIC LibDataChannel::LibDataChannelStatic LibJuice::LibJuiceStatic opus mbedtls
  Threads::Threads)

add_executable(FeliDeskServer server/main.cpp)
fd_target(FeliDeskServer)
target_link_libraries(FeliDeskServer PRIVATE fd_core)

add_executable(felidesk_selftest tests/selftest.cpp)
fd_target(felidesk_selftest)
target_link_libraries(felidesk_selftest PRIVATE fd_core)

# Software H.264 for the video of the program with a screen: OpenH264, taken from the system
target_sources(fd_core PRIVATE src/video/cpu_image.cpp src/input/keymap.cpp)
find_package(PkgConfig QUIET)
if(PkgConfig_FOUND)
  pkg_check_modules(OPENH264 QUIET IMPORTED_TARGET openh264)
endif()
if(OPENH264_FOUND)
  target_sources(fd_core PRIVATE src/video/openh264_codec.cpp)
  target_link_libraries(fd_core PUBLIC PkgConfig::OPENH264)
  add_executable(felidesk_videocheck tests/videocheck.cpp)
  fd_target(felidesk_videocheck)
  target_link_libraries(felidesk_videocheck PRIVATE fd_core)
  set(FD_HAVE_OPENH264 ON)
  # NVENC: only the headers (ffnvcodec); the libraries of the driver are loaded while running
  pkg_check_modules(FFNVCODEC QUIET IMPORTED_TARGET ffnvcodec)
  if(FFNVCODEC_FOUND)
    target_sources(fd_core PRIVATE src/video/nvenc_codec.cpp)
    target_link_libraries(fd_core PUBLIC PkgConfig::FFNVCODEC ${CMAKE_DL_LIBS})
    target_compile_definitions(fd_core PUBLIC FD_HAVE_NVENC)
  else()
    message(STATUS "ffnvcodec headers not found: no encoding on NVIDIA cards")
  endif()
else()
  message(STATUS "OpenH264 not found: the video codec and its checks are not built")
endif()

# X11: capture of the screen and the pointer, and the input of the remote side
if(PkgConfig_FOUND)
  pkg_check_modules(X11LIBS QUIET IMPORTED_TARGET x11 xext xtst xfixes xrandr xi xrender)
endif()
if(X11LIBS_FOUND)
  target_sources(fd_core PRIVATE src/x11/x11_display.cpp src/x11/input_watch.cpp)
  target_link_libraries(fd_core PUBLIC PkgConfig::X11LIBS)
  add_executable(felidesk_x11check tests/x11check.cpp)
  fd_target(felidesk_x11check)
  target_link_libraries(felidesk_x11check PRIVATE fd_core)
  if(FD_HAVE_OPENH264)
    # the video from one end to the other: host pipeline on the X screen, receiver and decoder
    target_sources(fd_core PRIVATE src/video/host_pipeline_x11.cpp src/video/receiver.cpp src/video/receiver_cpu.cpp
      src/video/rate_control.cpp)
    # the sessions: the protocol between two computers, with the Linux side of video, input, clipboard and audio
    target_sources(fd_core PRIVATE src/input/injector_x11.cpp src/input/remote_guard_x11.cpp src/input/remote_guard.cpp
      src/input/clipboard_x11.cpp src/input/keyboard_linux.cpp src/audio/apps_linux.cpp src/audio/mix.cpp
      src/session/engine.cpp src/session/session.cpp src/session/host_session.cpp src/session/viewer_session.cpp)
    target_compile_definitions(felidesk_x11check PRIVATE FD_CHECK_GUARD=1)  # the guard is in: the owner's mouse too
    # being controlled on the Wayland desktops that offer it (niri, Sway, Hyprland): their protocols for taking the
    # picture of the screen and for a mouse and a keyboard, whose descriptions are in protocols/
    pkg_check_modules(WAYLAND QUIET IMPORTED_TARGET wayland-client xkbcommon)
    find_program(WAYLAND_SCANNER wayland-scanner)
    target_sources(fd_core PRIVATE src/wayland/wayland_display.cpp)
    if(WAYLAND_FOUND AND WAYLAND_SCANNER)
      set(FD_PROTOCOLS ${CMAKE_BINARY_DIR}/wayland-protocols)
      file(MAKE_DIRECTORY ${FD_PROTOCOLS})
      foreach(protocol wlr-screencopy-unstable-v1 wlr-virtual-pointer-unstable-v1 virtual-keyboard-unstable-v1)
        set(xml ${CMAKE_SOURCE_DIR}/protocols/${protocol}.xml)
        add_custom_command(OUTPUT ${FD_PROTOCOLS}/${protocol}-client.h ${FD_PROTOCOLS}/${protocol}-code.c
          COMMAND ${WAYLAND_SCANNER} client-header ${xml} ${FD_PROTOCOLS}/${protocol}-client.h
          COMMAND ${WAYLAND_SCANNER} private-code ${xml} ${FD_PROTOCOLS}/${protocol}-code.c
          DEPENDS ${xml} VERBATIM)
        target_sources(fd_core PRIVATE ${FD_PROTOCOLS}/${protocol}-code.c ${FD_PROTOCOLS}/${protocol}-client.h)
      endforeach()
      target_include_directories(fd_core PRIVATE ${FD_PROTOCOLS})
      target_compile_definitions(fd_core PRIVATE FD_WITH_WAYLAND=1)
      target_link_libraries(fd_core PUBLIC PkgConfig::WAYLAND)
    else()
      message(STATUS "Wayland libraries not found: being controlled works on X11 only")
    endif()
    pkg_check_modules(PULSE QUIET IMPORTED_TARGET libpulse-simple)
    if(PULSE_FOUND)
      target_sources(fd_core PRIVATE src/audio/audio_pulse.cpp)
      target_link_libraries(fd_core PUBLIC PkgConfig::PULSE)
      add_executable(felidesk_sessioncheck tests/sessioncheck.cpp)
      fd_target(felidesk_sessioncheck)
      target_link_libraries(felidesk_sessioncheck PRIVATE fd_core)
      add_executable(felidesk_xprobe tests/xprobe.cpp)
      fd_target(felidesk_xprobe)
      target_link_libraries(felidesk_xprobe PRIVATE fd_core)
      add_executable(felidesk_peercheck tests/peercheck.cpp)
      fd_target(felidesk_peercheck)
      target_link_libraries(felidesk_peercheck PRIVATE fd_core)
      add_executable(felidesk_audiocheck tests/audiocheck.cpp)
      fd_target(felidesk_audiocheck)
      target_link_libraries(felidesk_audiocheck PRIVATE fd_core)
      add_executable(felidesk_clipboardcheck tests/clipboardcheck.cpp)
      fd_target(felidesk_clipboardcheck)
      target_link_libraries(felidesk_clipboardcheck PRIVATE fd_core)
      # the interface: Cairo for the drawing, Xlib for the windows
      pkg_check_modules(CAIRO QUIET IMPORTED_TARGET cairo freetype2)
      if(CAIRO_FOUND)
        add_library(fd_ui STATIC
          src/ui/gfx_cairo.cpp src/ui/window_x11.cpp src/ui/widgets.cpp src/ui/panels.cpp src/ui/main_window.cpp
          src/ui/strings.cpp src/ui/changelog.cpp src/ui/backdrop.cpp src/ui/remote_policy.cpp
          src/ui/session_window_x11.cpp src/ui/session_views.cpp src/ui/pointer_use.cpp src/ui/snap.cpp
          src/ui/host_windows_x11.cpp src/ui/app_linux.cpp src/ui/tray_linux.cpp)
        fd_target(fd_ui)
        target_compile_definitions(fd_ui PRIVATE FD_SOURCE_FONT_DIR="${CMAKE_SOURCE_DIR}/third_party/fonts"
          FD_SOURCE_ICON="${CMAKE_SOURCE_DIR}/resources/felidesk.png")
        target_link_libraries(fd_ui PUBLIC fd_core PkgConfig::CAIRO)
        # the icon beside the clock speaks to the panel over the session bus (GLib)
        pkg_check_modules(GIO QUIET IMPORTED_TARGET gio-2.0)
        if(GIO_FOUND)
          target_compile_definitions(fd_ui PRIVATE FD_WITH_TRAY=1)
          target_link_libraries(fd_ui PUBLIC PkgConfig::GIO)
          add_executable(felidesk_traycheck tests/traycheck.cpp)
          fd_target(felidesk_traycheck)
          target_link_libraries(felidesk_traycheck PRIVATE PkgConfig::GIO)
        else()
          message(STATUS "GLib not found: no icon beside the clock")
        endif()
        # the program itself: the window and, with a command (host, view, server, config), the terminal
        add_executable(felidesk src/app/main_linux.cpp)
        fd_target(felidesk)
        target_compile_definitions(felidesk PRIVATE FD_WITH_GUI=1)
        target_link_libraries(felidesk PRIVATE fd_ui)
        # a hand and an eye for the tests of the window (screenshots, clicks, keys)
        add_executable(felidesk_guicheck tests/guicheck.cpp)
        fd_target(felidesk_guicheck)
        target_link_libraries(felidesk_guicheck PRIVATE fd_ui)
      else()
        message(STATUS "Cairo not found: the program is built for the terminal only")
        add_executable(felidesk src/app/main_linux.cpp)
        fd_target(felidesk)
        target_link_libraries(felidesk PRIVATE fd_core)
      endif()
    else()
      message(STATUS "PulseAudio not found: the sessions cannot be built without audio")
    endif()
    add_executable(felidesk_pipelinecheck tests/pipelinecheck.cpp)
    fd_target(felidesk_pipelinecheck)
    target_link_libraries(felidesk_pipelinecheck PRIVATE fd_core)
  endif()
else()
  message(STATUS "X11 libraries not found: the screen capture and its checks are not built")
endif()
endif()
