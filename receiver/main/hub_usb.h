// USB for the TimPenny Hub: one composite device on the native USB port.
//
//   interface 0-1  CDC-ACM  "TimPenny Debug"  logs + text commands
//   interface 2-3  MIDI     "TimPenny"        notes to the computer
//
// Owning the native USB port means the built-in USB-Serial-JTAG is gone while
// the app runs; hub_usb_reboot_to_bootloader() hands it back for flashing.
#pragma once

#include <stdbool.h>
#include <stddef.h>

#include "esp_err.h"

typedef void (*hub_usb_rx_cb_t)(const char *data, size_t len);
typedef void (*hub_usb_mount_cb_t)(bool mounted);

esp_err_t hub_usb_init(hub_usb_rx_cb_t on_cdc_rx, hub_usb_mount_cb_t on_mount);

bool hub_usb_mounted(void);

// Detach from the host, give the USB PHY back to the USB-Serial-JTAG and
// reboot into the ROM download mode, so `idf.py flash` works without buttons.
void hub_usb_reboot_to_bootloader(void);
