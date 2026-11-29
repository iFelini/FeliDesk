cmake_minimum_required(VERSION 3.24)
set(CMAKE_POLICY_DEFAULT_CMP0077 NEW)
set(CMAKE_POLICY_DEFAULT_CMP0091 NEW)
project(FeliDesk VERSION 1.12.0 LANGUAGES C CXX RC)

if(NOT MSVC)
  message(FATAL_ERROR "FeliDesk targets Windows x64 and is built with MSVC.")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)
set(BUILD_SHARED_LIBS OFF)

add_compile_definitions(UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN _WIN32_WINNT=0x0A00 _CRT_SECURE_NO_WARNINGS)
add_compile_options($<$<COMPILE_LANGUAGE:C,CXX>:/utf-8> $<$<COMPILE_LANGUAGE:C,CXX>:/guard:cf> $<$<COMPILE_LANGUAGE:C,CXX>:/MP>)
add_link_options(/guard:cf /DYNAMICBASE /NXCOMPAT /CETCOMPAT)
# the libraries a program needs at start-up are taken from System32 only, never from its folder
add_link_options(/DEPENDENTLOADFLAG:0x800)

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
set(FD_WARNINGS /W4 /permissive- /wd4100 /wd4505 /external:anglebrackets /external:W0)
include(CheckIPOSupported)
check_ipo_supported(RESULT FD_IPO)

function(fd_target name)
  target_include_directories(${name} PRIVATE ${CMAKE_SOURCE_DIR}/src ${CMAKE_BINARY_DIR}/generated)
  target_include_directories(${name} SYSTEM PRIVATE ${TP}/json)
  target_compile_options(${name} PRIVATE $<$<COMPILE_LANGUAGE:CXX>:${FD_WARNINGS}>)
endfunction()

configure_file(${CMAKE_SOURCE_DIR}/cmake/version.h.in ${CMAKE_BINARY_DIR}/generated/version.h)

# update settings: each file holds one public value
foreach(pair "FD_UPDATE_CLIENT_ID;update-client-id.txt" "FD_UPDATE_PUBLIC_KEY;update-key.pub")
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

file(GLOB FD_CORE_SOURCES CONFIGURE_DEPENDS
  src/core/*.cpp src/crypto/*.cpp src/net/*.cpp src/session/*.cpp src/video/*.cpp
  src/audio/*.cpp src/input/*.cpp src/files/*.cpp src/update/*.cpp)
add_library(fd_core STATIC ${FD_CORE_SOURCES})
fd_target(fd_core)
target_link_libraries(fd_core PUBLIC LibDataChannel::LibDataChannelStatic LibJuice::LibJuiceStatic opus mbedtls
  d3d11 dxgi dxguid mf mfplat mfuuid wmcodecdspuuid strmiids ole32 oleaut32 propsys avrt winmm
  bcrypt crypt32 ws2_32 iphlpapi shell32 shlwapi user32 gdi32 advapi32 windowscodecs winhttp mmdevapi version)

file(GLOB FD_UI_SOURCES CONFIGURE_DEPENDS src/ui/*.cpp)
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
