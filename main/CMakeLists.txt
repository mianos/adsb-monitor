idf_component_register(SRCS "main.cpp" "Display.cpp" "SmartConfigP4.cpp" "Feed.cpp" "Ui.cpp" "WebApi.cpp" "Ctl.cpp" "LogBuffer.cpp" "CoastRuntime.cpp" "Assets.cpp" "Glyphs.cpp"
                       INCLUDE_DIRS "."
                       REQUIRES
                         nvsstoragemanager
                         wifimanager
                         webserver wifiwebserver
                         jsonwrapper
                         settingsbase
                         app_update
                         esp_http_client
                         mbedtls
                         esp_lcd
                         esp_driver_spi
                         esp_driver_i2c
                         esp_driver_ledc
                         esp_driver_gpio
                         esp_timer
                         esp_wifi
                         esp_netif
                         esp_event
                         nvs_flash)

# The MIPI-DSI panel and GT911 are configured with the drivers' C designated
# initialisers (EK79007_1024_600_PANEL_60HZ_CONFIG_CF, ESP_LCD_TOUCH_IO_I2C_GT911_CONFIG);
# C++ counts every field they leave out, and that is an error in this build.
target_compile_options(${COMPONENT_LIB} PRIVATE -Wno-missing-field-initializers)

# libmain.a is scanned before libwifimanager.a, so nothing would pull the
# SmartConfig shim (SmartConfigP4.cpp) out of it, and the component that needs it
# comes later on the link line. Keeping every object of the app in fixes the order.
idf_component_set_property(${COMPONENT_NAME} WHOLE_ARCHIVE TRUE)
