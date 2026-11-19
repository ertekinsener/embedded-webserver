# embedded-webserver (README.md): a web server for embedded systems on
# several network stacks, the stack chosen here and hidden from the
# application.
#
#   include(<path>/webserver.cmake)
#
#   webserver_add(<target>
#     BACKEND netxduo|posix|zephyr|lwip
#     API_PATHS <header>              # the application's API path list,
#     API_PATHS_MACRO <macro>)        # see include/webserver/api_paths.h
#   webserver_add_flatbuffers(<target> [SCHEMAS <file.fbs>...])
#   webserver_add_auth(<target>)      # login, sessions, password change
#   webserver_add_resources(<target> DIR <dir> [DEPENDS <file>...])
#
# Every function adds sources to <target>: they compile with its flags and
# definitions (e.g. the NetX Duo user configuration). <target> must also
# link the logger front end, embedded_core::logging (embedded-core).
#
# Tools are paths (cache variables, or environment variables of the same
# name); PATH is not searched:
#   FLATC_EXECUTABLE  flatc, for webserver_add_flatbuffers() and _auth()
#   NODE_EXECUTABLE   node, for webserver_add_auth() and _resources()
#
# WEBSERVER_FLATBUFFERS_DIR: FlatBuffers source tree (C++ headers; the
# TypeScript runtime for the application's UI), by default the
# external/flatbuffers submodule.
#
# Login (cache variables, webserver_add_auth()): WEBSERVER_ADMIN_USER,
# WEBSERVER_ADMIN_PASSWORD (stored in the firmware only as a
# PBKDF2-HMAC-SHA-256 key), WEBSERVER_PASSWORD_ITERATIONS,
# WEBSERVER_PASSWORD_SALT (random, generated once per build directory).

include_guard(GLOBAL)

set(WEBSERVER_DIR "${CMAKE_CURRENT_LIST_DIR}")
set(WEBSERVER_BACKENDS netxduo posix zephyr lwip)

# A tool of the build, by its path: <variable> <what it is>.
function(_webserver_require_tool variable description)
  if(NOT DEFINED CACHE{${variable}})
    set(${variable} "$ENV{${variable}}" CACHE FILEPATH "${description}")
  endif()
  if("${${variable}}" STREQUAL "" OR NOT EXISTS "${${variable}}")
    message(FATAL_ERROR "webserver: set ${variable} to the path of ${description} "
      "(now '${${variable}}')")
  endif()
endfunction()

set(WEBSERVER_FLATBUFFERS_DIR "${WEBSERVER_DIR}/external/flatbuffers"
    CACHE PATH "FlatBuffers source tree used by the web server")

set(WEBSERVER_ADMIN_USER "admin" CACHE STRING "Web UI user name")
set(WEBSERVER_ADMIN_PASSWORD "admin" CACHE STRING
    "Web UI password (only its PBKDF2 key goes into the firmware)")
set(WEBSERVER_PASSWORD_ITERATIONS "4096" CACHE STRING
    "PBKDF2 iterations of the web UI password (a login costs this many HMACs)")
if(NOT WEBSERVER_PASSWORD_SALT)
  string(RANDOM LENGTH 32 ALPHABET "0123456789abcdef" salt)
  set(WEBSERVER_PASSWORD_SALT "${salt}" CACHE STRING
      "PBKDF2 salt of the web UI password (32 hex digits)" FORCE)
endif()

# Generated files of <target>, one directory per target so that several
# targets of one directory do not generate the same outputs.
function(_webserver_generated_dir target out_dir)
  set(${out_dir} "${CMAKE_CURRENT_BINARY_DIR}/${target}_webserver" PARENT_SCOPE)
endfunction()

function(webserver_add target)
  cmake_parse_arguments(PARSE_ARGV 1 arg "" "BACKEND;API_PATHS;API_PATHS_MACRO" "")
  set(context "webserver_add(${target})")
  if(arg_UNPARSED_ARGUMENTS)
    message(FATAL_ERROR "${context}: unexpected arguments: ${arg_UNPARSED_ARGUMENTS}")
  endif()
  if(NOT arg_BACKEND IN_LIST WEBSERVER_BACKENDS)
    message(FATAL_ERROR "${context}: BACKEND must be one of ${WEBSERVER_BACKENDS}, "
      "not '${arg_BACKEND}'")
  endif()
  if(NOT arg_API_PATHS OR NOT arg_API_PATHS_MACRO)
    message(FATAL_ERROR "${context}: API_PATHS <header> and API_PATHS_MACRO <macro> "
      "are required (include/webserver/api_paths.h)")
  endif()

  set(backend_dir "${WEBSERVER_DIR}/backends/${arg_BACKEND}")
  set(sources
      "${WEBSERVER_DIR}/source/api_paths.cc"
      "${WEBSERVER_DIR}/source/api_router.cc"
      "${WEBSERVER_DIR}/source/http_server.cc"
      "${WEBSERVER_DIR}/source/http_types.cc"
      "${WEBSERVER_DIR}/source/resource_registry.cc"
      "${WEBSERVER_DIR}/source/server.cc")
  if(arg_BACKEND STREQUAL "netxduo")
    list(APPEND sources "${backend_dir}/netxduo_server.cc")
  elseif(arg_BACKEND STREQUAL "zephyr")
    # The HTTP service and its resources are defined in zephyr_server.cc
    # from the path list and web_resources.h; their linker section here.
    list(APPEND sources "${backend_dir}/zephyr_server.cc")
    zephyr_linker_sources(SECTIONS "${backend_dir}/sections-rom.ld")
  elseif(arg_BACKEND STREQUAL "lwip")
    # <target> provides lwIP's headers and lwipopts.h (its lwIP target).
    list(APPEND sources "${backend_dir}/lwip_server.cc"
                        "${WEBSERVER_DIR}/source/detail/http_connection.cc")
  elseif(arg_BACKEND STREQUAL "posix")
    list(APPEND sources "${backend_dir}/posix_server.cc"
                        "${WEBSERVER_DIR}/source/detail/http_connection.cc")
    find_package(Threads REQUIRED)
    target_link_libraries(${target} PRIVATE Threads::Threads)
  endif()

  target_sources(${target} PRIVATE ${sources})
  # PUBLIC, so a library built with webserver_add() passes them on.
  target_include_directories(${target} PUBLIC
    "${WEBSERVER_DIR}/include" "${backend_dir}/include")
  target_compile_features(${target} PUBLIC cxx_std_23)
  # source/api_paths.cc (and the zephyr backend) use them.
  target_compile_definitions(${target} PRIVATE
    "WEBSERVER_API_PATHS_HEADER=\"${arg_API_PATHS}\""
    "WEBSERVER_API_PATHS_MACRO=${arg_API_PATHS_MACRO}")
endfunction()

# The FlatBuffers headers, and C++ headers for <file.fbs>... at build time
# (<name>_generated.h). Schemas may include each other and the library's
# schema/ (auth.fbs).
function(webserver_add_flatbuffers target)
  cmake_parse_arguments(PARSE_ARGV 1 arg "" "" "SCHEMAS")
  _webserver_generated_dir(${target} out_dir)
  target_include_directories(${target} PUBLIC
    "${WEBSERVER_FLATBUFFERS_DIR}/include" "${out_dir}")
  if(NOT arg_SCHEMAS)
    return()
  endif()
  _webserver_require_tool(FLATC_EXECUTABLE "flatc (FlatBuffers compiler)")
  set(include_dirs "${WEBSERVER_DIR}/schema")
  foreach(schema IN LISTS arg_SCHEMAS)
    get_filename_component(schema_dir "${schema}" DIRECTORY)
    list(APPEND include_dirs "${schema_dir}")
  endforeach()
  list(REMOVE_DUPLICATES include_dirs)
  set(include_args)
  foreach(dir IN LISTS include_dirs)
    list(APPEND include_args -I "${dir}")
  endforeach()
  set(headers)
  foreach(schema IN LISTS arg_SCHEMAS)
    get_filename_component(name "${schema}" NAME_WE)
    set(header "${out_dir}/${name}_generated.h")
    add_custom_command(
      OUTPUT "${header}"
      COMMAND "${FLATC_EXECUTABLE}" --cpp --scoped-enums ${include_args}
              -o "${out_dir}" "${schema}"
      DEPENDS ${arg_SCHEMAS}
      COMMENT "flatc ${name}.fbs"
      VERBATIM)
    list(APPEND headers "${header}")
  endforeach()
  target_sources(${target} PRIVATE ${headers})
endfunction()

# Login, bearer-token sessions and password change (webserver/auth/): the
# sources, auth.fbs and the build-time credentials (BuildCredentials()).
function(webserver_add_auth target)
  _webserver_require_tool(NODE_EXECUTABLE "node (Node.js)")
  if(NOT WEBSERVER_PASSWORD_SALT MATCHES "^[0-9a-f]+$")
    message(FATAL_ERROR "WEBSERVER_PASSWORD_SALT must be hex digits")
  endif()
  execute_process(
    COMMAND "${NODE_EXECUTABLE}" "${WEBSERVER_DIR}/tools/derive_key.mjs"
            "${WEBSERVER_ADMIN_PASSWORD}" "${WEBSERVER_PASSWORD_SALT}"
            "${WEBSERVER_PASSWORD_ITERATIONS}"
    OUTPUT_VARIABLE key_hex
    RESULT_VARIABLE result)
  if(NOT result EQUAL 0)
    message(FATAL_ERROR "Deriving the web UI password key failed")
  endif()
  if(WEBSERVER_ADMIN_PASSWORD STREQUAL "admin")
    message(WARNING "The web UI uses the default login admin/admin; set "
                    "WEBSERVER_ADMIN_PASSWORD for a real device.")
  endif()
  string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," WEBSERVER_KEY_BYTES "${key_hex}")
  string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," WEBSERVER_SALT_BYTES
                       "${WEBSERVER_PASSWORD_SALT}")
  _webserver_generated_dir(${target} out_dir)
  configure_file("${WEBSERVER_DIR}/cmake/build_credentials.cc.in"
                 "${out_dir}/build_credentials.cc" @ONLY)

  webserver_add_flatbuffers(${target} SCHEMAS "${WEBSERVER_DIR}/schema/auth.fbs")
  target_sources(${target} PRIVATE
    "${WEBSERVER_DIR}/source/auth/auth_api.cc"
    "${WEBSERVER_DIR}/source/auth/session_manager.cc"
    "${WEBSERVER_DIR}/source/auth/sha256.cc"
    "${out_dir}/build_credentials.cc")
endfunction()

# The files under <dir> (a built web UI) as C++ byte arrays: WebResources()
# and WEBSERVER_WEB_RESOURCES in "web_resources.h". DEPENDS: the files or
# stamp the build of <dir> produces, so the embedding reruns after it.
function(webserver_add_resources target)
  cmake_parse_arguments(PARSE_ARGV 1 arg "" "DIR" "DEPENDS")
  if(NOT arg_DIR)
    message(FATAL_ERROR "webserver_add_resources(${target}): DIR is required")
  endif()
  _webserver_require_tool(NODE_EXECUTABLE "node (Node.js)")
  _webserver_generated_dir(${target} out_dir)
  set(outputs "${out_dir}/web_resources.cc" "${out_dir}/web_resources.h")
  add_custom_command(
    OUTPUT ${outputs}
    COMMAND "${NODE_EXECUTABLE}" "${WEBSERVER_DIR}/tools/embed_resources.mjs"
            --in "${arg_DIR}" --out "${out_dir}"
    # The script leaves unchanged outputs alone; touch them so this rule
    # does not run again.
    COMMAND "${CMAKE_COMMAND}" -E touch_nocreate ${outputs}
    DEPENDS ${arg_DEPENDS} "${WEBSERVER_DIR}/tools/embed_resources.mjs"
    COMMENT "Embedding ${arg_DIR}"
    VERBATIM)
  target_sources(${target} PRIVATE ${outputs})
  target_include_directories(${target} PUBLIC "${out_dir}")
endfunction()
