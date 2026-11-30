#pragma once
#include "esp_http_server.h"

/** Routes /api/packages (paquets de Système > Modules). */
void web_packages_register(httpd_handle_t server);
