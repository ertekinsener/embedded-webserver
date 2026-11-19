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
