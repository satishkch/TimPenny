idf_component_register(
    SRCS "main.c" "hub_usb.c" "midi_out.c" "hub_console.c" "hub_link.c" "hub_display.c" "hub_power.c"
    INCLUDE_DIRS "."
    REQUIRES common esp_driver_gpio esp_driver_i2c esp_driver_spi esp_lcd esp_timer esp_hw_support
             esp_wifi esp_event esp_netif nvs_flash freertos log)
