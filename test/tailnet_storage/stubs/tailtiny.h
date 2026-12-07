#pragma once

using esp_err_t = int;
constexpr esp_err_t ESP_OK = 0;
bool tailtiny_has_saved_identity();
esp_err_t tailtiny_forget_identity();
