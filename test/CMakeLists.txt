# Host tests of the library: crypto, sessions, headers, routing, the auth
# API, the stream parser and the posix backend end to end.

set(host_options -Wall -Wextra -Werror -fno-exceptions -fno-rtti -g)

add_executable(webserver_test webserver_test.cc)
target_include_directories(webserver_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
webserver_add(webserver_test BACKEND posix
  API_PATHS test_api_paths.h API_PATHS_MACRO TEST_API_PATHS)
webserver_add_auth(webserver_test)
file(GLOB_RECURSE www_files CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/www/*")
webserver_add_resources(webserver_test DIR "${CMAKE_CURRENT_SOURCE_DIR}/www"
  DEPENDS ${www_files})
target_link_libraries(webserver_test PRIVATE embedded_core::logging)
target_compile_options(webserver_test PRIVATE ${host_options})
add_test(NAME webserver_test COMMAND webserver_test)

# The lwip backend on lwIP with NO_SYS on its loopback netif (lwip/), with
# LWIP_ALTCP 0 (tcp_* API) and 1 (altcp_tcp). lwIP: WEBSERVER_LWIP_DIR,
# by default the external/lwip submodule; skipped without it.
set(WEBSERVER_LWIP_DIR "${WEBSERVER_DIR}/external/lwip"
    CACHE PATH "lwIP source tree (lwip backend test)")
if(EXISTS "${WEBSERVER_LWIP_DIR}/src/Filelists.cmake")
  set(LWIP_DIR "${WEBSERVER_LWIP_DIR}")
  include("${LWIP_DIR}/src/Filelists.cmake")
  foreach(altcp IN ITEMS 0 1)
    set(lwip_lib webserver_test_lwip${altcp})
    add_library(${lwip_lib} STATIC ${lwipcore_SRCS} ${lwipcore4_SRCS})
    target_include_directories(${lwip_lib} PUBLIC
      "${CMAKE_CURRENT_SOURCE_DIR}/lwip" "${LWIP_DIR}/src/include"
      "${LWIP_DIR}/contrib/ports/unix/port/include")
    target_compile_definitions(${lwip_lib} PUBLIC LWIP_ALTCP=${altcp})
    set_target_properties(${lwip_lib} PROPERTIES C_STANDARD 11)

    set(test_exe webserver_lwip_test${altcp})
    add_executable(${test_exe} lwip/lwip_test.cc)
    target_include_directories(${test_exe} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/lwip")
    webserver_add(${test_exe} BACKEND lwip
      API_PATHS lwip_api_paths.h API_PATHS_MACRO LWIP_TEST_API_PATHS)
    webserver_add_resources(${test_exe} DIR "${CMAKE_CURRENT_SOURCE_DIR}/www"
      DEPENDS ${www_files})
    target_link_libraries(${test_exe} PRIVATE ${lwip_lib} embedded_core::logging)
    target_compile_options(${test_exe} PRIVATE ${host_options})
    add_test(NAME ${test_exe} COMMAND ${test_exe})
  endforeach()
else()
  message(STATUS "webserver: no lwIP in ${WEBSERVER_LWIP_DIR}, lwip backend test skipped")
endif()
