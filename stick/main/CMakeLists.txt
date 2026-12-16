idf_component_register(
    SRCS "main.c" "board.c" "settings.c" "qmi8658.c" "imu.c" "console.c" "radio.c"
         "display.c" "ui.c" "battery.c" "touch.c"
    INCLUDE_DIRS "."
    REQUIRES common esp_driver_i2c esp_driver_gpio esp_driver_gptimer
             esp_driver_usb_serial_jtag esp_timer esp_wifi esp_event esp_netif nvs_flash freertos log
             esp_lcd esp_driver_spi esp_driver_ledc esp_adc)
