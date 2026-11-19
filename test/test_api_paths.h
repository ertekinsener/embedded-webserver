#ifndef WEBSERVER_TEST_TEST_API_PATHS_
#define WEBSERVER_TEST_TEST_API_PATHS_

#include "webserver/auth/auth_api.h"

// The API path list of the test application (webserver/api_paths.h).
#define TEST_API_PATHS(X, ...)                 \
  WEBSERVER_AUTH_API_PATHS(X, __VA_ARGS__)     \
  X(__VA_ARGS__, hello, "/api/hello")          \
  X(__VA_ARGS__, echo, "/api/echo")

#endif  // WEBSERVER_TEST_TEST_API_PATHS_
