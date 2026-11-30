#pragma once
#include "esp_http_server.h"

#ifdef __cplusplus
extern "C" {
#endif

/** GET / POST /api/router (routeur solaire tout ou rien). */
void web_router_register(httpd_handle_t server);

#ifdef __cplusplus
}
#endif
