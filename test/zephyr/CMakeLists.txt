# The library's test application on Zephyr (backend "zephyr"): the routes
# and files of test/ on Zephyr's HTTP server. On the PC:
#
#   west build -b native_sim/native/64 test/zephyr -- \
#     -DFLATC_EXECUTABLE=<flatc> -DNODE_EXECUTABLE=<node>
#   build/zephyr/zephyr.exe          # http://localhost:8080
cmake_minimum_required(VERSION 3.20.0)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(webserver_zephyr_test LANGUAGES C CXX)

get_filename_component(webserver_dir "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
if(EXISTS "${webserver_dir}/external/embedded-core/CMakeLists.txt")
  set(core_dir "${webserver_dir}/external/embedded-core")
else()
  set(core_dir "${webserver_dir}/../embedded-core")
endif()
add_subdirectory("${core_dir}" embedded-core)
include("${webserver_dir}/webserver.cmake")

target_sources(app PRIVATE src/main.cc)
target_include_directories(app PRIVATE "${webserver_dir}/test")
target_link_libraries(app PRIVATE embedded_core::logging)
webserver_add(app BACKEND zephyr
  API_PATHS test_api_paths.h API_PATHS_MACRO TEST_API_PATHS)
webserver_add_auth(app)
file(GLOB_RECURSE www_files CONFIGURE_DEPENDS "${webserver_dir}/test/www/*")
webserver_add_resources(app DIR "${webserver_dir}/test/www" DEPENDS ${www_files})
# GCC notes about an ABI change of GCC 7.1 for std::span arguments.
target_compile_options(app PRIVATE -Wno-psabi)
