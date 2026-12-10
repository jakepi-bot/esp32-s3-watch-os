#pragma once
/* host shim so the firmware headers compile off-target */
typedef int esp_err_t;
#define ESP_OK 0
#define ESP_FAIL -1
