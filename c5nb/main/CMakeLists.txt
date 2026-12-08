idf_component_register(SRCS "main.c" "tx.c" "rx.c"
                       REQUIRES esp_phy esp_wifi nvs_flash esp_timer esp_driver_gpio esp_hal_usb esp_app_format esp_hw_support)
# the RF switch GPIO (build.sh: C5NB_ANT_GPIO, default 26 = Waveshare ESP32-C5-Zero; -1: none, e.g. the NiceMCU C5 Mini)
if(DEFINED C5NB_ANT_GPIO)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE C5NB_ANT_GPIO=${C5NB_ANT_GPIO})
endif()
