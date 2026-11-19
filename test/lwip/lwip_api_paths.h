#ifndef WEBSERVER_TEST_LWIP_LWIP_API_PATHS_
#define WEBSERVER_TEST_LWIP_LWIP_API_PATHS_

// The API path list of the lwip backend's test (webserver/api_paths.h).
#define LWIP_TEST_API_PATHS(X, ...)      \
  X(__VA_ARGS__, hello, "/api/hello")    \
  X(__VA_ARGS__, big, "/api/big")        \
  X(__VA_ARGS__, echo, "/api/echo")

#endif  // WEBSERVER_TEST_LWIP_LWIP_API_PATHS_
