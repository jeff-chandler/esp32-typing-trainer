idf_component_register(SRCS "main.cpp" "esp_hid_gap.c"
                       INCLUDE_DIRS "."
                       REQUIRES arduino-esp32 esp_hid bt nvs_flash
                       PRIV_REQUIRES LovyanGFX Talkie ESP8266Audio ArduinoJson)
