# Pin map: Waveshare ESP32-S3-Touch-LCD-1.54 (TimPenny Hub)

Derived from these sources:

- **[S]** Schematic `ESP32-S3-LCD-1.54-Schematic.pdf`, from
  https://docs.waveshare.com/ESP32-S3-Touch-LCD-1.54/Resources-And-Documents
- **[D]** Waveshare demo code,
  [waveshareteam/ESP32-S3-Touch-LCD-1.54](https://github.com/waveshareteam/ESP32-S3-Touch-LCD-1.54),
  `examples/ESP32-S3-Touch-LCD-1.54-demo/ESP-IDF-5.5.1/`:
  `06_esp-brookesia/.../bsp/esp32_s3_touch_lcd_1_54.h` and `01_factory/components/esp_bsp/*`.
- **[A]** A separate firmware (not public) known to work on this exact board. It agrees with [D] on every pin below.

Module: ESP32-S3R8, with 8 MB PSRAM and 16 MB flash [D].

## USB check (required for USB-MIDI): ✅ native USB

The Type-C connector's `USB_P`/`USB_N` go through R12/R13 (22 Ω) and an ESD diode to **ESP_USB_P/ESP_USB_N on GPIO20/GPIO19** [S]. The board has **no** USB-UART bridge chip. UART0 (`ESP_TXD`/`ESP_RXD`, GPIO43/44) goes only to pads. [A] uses the native USB-Serial-JTAG console on this board, so it shows up as `/dev/cu.usbmodem…` [A].

Consequence: once TinyUSB owns the USB PHY, the USB-Serial-JTAG (and auto-reset flashing through it) goes away. To reflash, either:
- hold **BOOT (GPIO0)** while plugging in USB, to get ROM download mode, or
- use the `bootloader` command over the TinyUSB CDC port (`tools/hub_cmd.py --flash` does this).

## ESP32-S3 GPIOs

| GPIO | Function | Used by Hub | Source | Notes |
|---|---|---|---|---|
| 0 | KEY_MINUS / BOOT button, active low | ✅ (UI, download mode) | S, D, A | Strapping pin |
| 1 | BAT_ADC | optional | S, D, A | Divider 200 k / 100 k → V_bat = V_adc × 3. Not needed while USB-powered |
| 2 | BAT_EN (power latch) | ✅ set to 1; 0 = power off | S, D, A | Must stay 1. Measured: with it at 0 the board switches off when PWR is let go, on battery **and on USB** |
| 3 | CHG_STAT | ❌ | S, D, A | |
| 4 | KEY_PLUS button | ✅ (UI) | S, A | |
| 5 | KEY_PWR button, active low | ✅ hold 3 s = power off | S, A | |
| 19 | USB D− (native) | ✅ **USB-MIDI + CDC** | S | |
| 20 | USB D+ (native) | ✅ | S | |
| 21 | LCD_CS | ✅ | S, D, A | |
| 38 | LCD_CLK (SPI SCLK) | ✅ | S, D, A | `SPI3_HOST`, 40 MHz, mode 3 [A] |
| 39 | LCD_DIN (MOSI) | ✅ | S, D, A | |
| 40 | LCD_RST | ✅ | S, D, A | |
| 45 | LCD_DC | ✅ | S, D, A | Strapping pin |
| 46 | LCD_BL (PWM, N-FET Q1) | ✅ | S, D, A | **Not inverted** |
| 41 | I2C SCL (codec + touch + IMU) | ✅ touch | S, D, A | |
| 42 | I2C SDA | ✅ touch | S, D, A | |
| 47 | TP_RST | ✅ | S, D, A | |
| 48 | TP_INT | ✅ | S, D, A | |
| 7 | PA_CTRL (NS4150B enable) | ❌ (keep low) | S, D, A | |
| 8 / 9 / 10 / 11 / 12 | I2S MCLK / SCLK / LRCK / DSDIN (from ES7210) / DOUT | ❌ | D, A | |
| 13–18 | SD card (D2, D3, CMD, CLK, D0, D1) | ❌ | D | |
| 43 / 44 | UART0 TXD / RXD (pads only) | ❌ | S | |

## Display and touch

- Display: **ST7789**, 240 × 240, SPI, RGB order RGB, **colour inversion on** [A]. Component: `espressif/esp_lcd_st7789` (built into ESP-IDF).
- Touch: **CST816S** at its default address 0x15, on the shared I2C bus (41/42), 100 kHz [A]. Component: `espressif/esp_lcd_touch_cst816s`.

## I2C devices (bus GPIO41/42)

| Address | Device | Used |
|---|---|---|
| 0x15 | CST816S touch | ✅ |
| 0x18 | ES8311 codec | ❌ |
| 0x40 | ES7210 mic ADC | ❌ |
| 0x6A or 0x6B (not checked) | QMI8658 IMU | ❌ |
