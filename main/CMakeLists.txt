idf_component_register(SRCS "main.c" "host_stats.c" "protocol.c" "settings.c" "serial_menu.c" "accessory_config.c" "accessories.c" "chassis.c" "chassis_config.c" "audio.c" "camera.c" "rtsp_publish.c" INCLUDE_DIRS "." REQUIRES esp_driver_tsens esp_adc espressif__esp_ipa json nvs_flash esp_wifi esp_netif esp_event mbedtls esp_driver_ledc esp_driver_uart esp_driver_i2s esp_driver_i2c esp_driver_gpio esp_driver_ppa esp_timer)

if(ROVER_CHASSIS_TEST)
    target_sources(${COMPONENT_LIB} PRIVATE "../tests/chassis_board.c")
    target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=app_main")
endif()
