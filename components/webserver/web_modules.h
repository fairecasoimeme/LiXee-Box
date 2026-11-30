#pragma once
// Page Système > Modules : routes /api/modules (voir web_modules.cpp)
#include "esp_http_server.h"

void web_modules_register(httpd_handle_t server);
