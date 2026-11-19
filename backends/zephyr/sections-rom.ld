/* The resources of the web server's HTTP service (zephyr_server.cc). */
#include <zephyr/linker/iterable_sections.h>

ITERABLE_SECTION_ROM(http_resource_desc_webserver_service, Z_LINK_ITERABLE_SUBALIGN)
