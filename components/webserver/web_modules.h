#pragma once
// Page Système > Modules : routes /api/modules (voir web_modules.cpp)
#include "esp_http_server.h"

void web_modules_register(httpd_handle_t server);
#include "cJSON.h"
/** Etat des modules et du materiel, comme GET /api/modules (a liberer). */
cJSON *web_modules_json(void);
