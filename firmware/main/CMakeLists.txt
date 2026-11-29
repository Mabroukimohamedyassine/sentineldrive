set(srcs "main.c" "storage.c" "sensors.c" "actuators.c" "events.c" "net.c" "power.c" "ai_cmd.cpp")
idf_component_register(SRCS ${srcs}
                       INCLUDE_DIRS "."
                       REQUIRES nvs_flash spiffs esp_wifi esp_netif esp_event mqtt json esp_adc
                                esp_driver_gpio esp_driver_i2c esp_driver_uart esp_driver_ledc esp_timer esp_pm)
target_compile_options(${COMPONENT_LIB} PRIVATE -Wno-format-truncation)
