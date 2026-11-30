#pragma once
#include "esp_http_server.h"

#ifdef __cplusplus
extern "C" {
#endif

/** WebSocket /ocpp/<id> (bornes de recharge) et API /api/ocpp. */
void web_ocpp_register(httpd_handle_t server);

#ifdef __cplusplus
}
#endif
