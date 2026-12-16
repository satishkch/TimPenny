# Pin map: Waveshare ESP32-S3-Touch-LCD-3.49 **V2** (sticks Tim and Penny)

Derived from these sources:

- **[S]** V2 schematic: `schematic/ESP32-S3-Touch-LCD-3.49 V2.pdf` in
  [waveshareteam/ESP32-S3-Touch-LCD-3.49-V2](https://github.com/waveshareteam/ESP32-S3-Touch-LCD-3.49-V2).
  Its title block still reads "V1.1". That is the file Waveshare ships in the V2 repo.
- **[D]** V2 demo code, same repo: `ESP-IDF/11_FactoryProgram/main/user_config.h`, `main.cpp`,
  `components/user_app/user_app.cpp`, `components/codec_board/board_cfg.txt` (board `S3_LCD_3_49`),
  `components/adc_bsp/adc_bsp.c`, `components/lcd_bl_pwm_bsp/`.
- **[X]** Cross-check: the xiaozhi board config `esp32-s3-touch-lcd-3.49-v2/config.h` from the [xiaozhi-esp32](https://github.com/78/xiaozhi-esp32) project. It agrees with [D] on every pin listed below.

Module: ESP32-S3R8, with 8 MB octal PSRAM and 16 MB flash [S][D].

## ESP32-S3 GPIOs

| GPIO | Function | Used by TimPenny | Source | Notes |
|---|---|---|---|---|
| 0 | BOOT button (Key1), active low | ✅ capture marker, straight ahead | S, D | Strapping pin |
| 4 | BAT_ADC (ADC1_CH3) | ✅ battery | S, D | Divider 200 k / 100 k → **V_bat = V_adc × 3** |
| 8 | EXIO_INT (TCA9554 INT, via R39 0 Ω) | optional | S, D | Interrupt-on-change from the expander. The only path for the IMU interrupts |
| 9 | LCD_CS (QSPI) | ✅ | S, D | |
| 10 | LCD_PCLK / SCL (QSPI) | ✅ | S, D | Demo runs it at 40 MHz, SPI mode 3, on `SPI3_HOST` |
| 11 | LCD_D0 | ✅ | S, D | |
| 12 | LCD_D1 | ✅ | S, D | |
| 13 | LCD_D2 | ✅ | S, D | |
| 14 | LCD_D3 | ✅ | S, D | |
| 16 | SYS_OUT: PWR button sense (Key3), active low | ✅ power-off | S, D | Also reads high/low to tell battery power from USB power at boot (`power_Test`) |
| 17 | TP_SDA (touch I2C, port 1) | ✅ | S, D | **Separate bus** from the IMU |
| 18 | TP_SCL (touch I2C, port 1) | ✅ | S, D | |
| 19 | USB D− (native USB, R17 22 Ω) | ✅ logging / flashing | S | USB-Serial-JTAG console |
| 20 | USB D+ (native USB, R26 22 Ω) | ✅ | S | |
| 21 | LCD_TE (tearing effect) | optional | S, D | |
| 42 | LCD_BL (PWM into the AP3032 boost CTRL) | ✅ | S, D | **Inverted**: duty = 255 − brightness. The demo uses LEDC 50 kHz, 8-bit. Hold it low at boot before init (`example_lcd_pwm_off_early`). **This is the pin that differs from V1** |
| 47 | SDA, system I2C (port 0) | ✅ IMU | S, D | Shared: IMU, RTC, TCA9554, ES8311, ES7210. 4.7 k pull-ups (R4/R5) |
| 48 | SCL, system I2C (port 0) | ✅ IMU | S, D | |
| 7 | I2S_MCLK | ❌ (later, local sound) | S, D | |
| 15 | I2S_SCLK (BCLK) | ❌ | S, D | |
| 46 | I2S_LRCK (WS) | ❌ | S, D | Strapping pin |
| 45 | I2S_DSDIN (ESP → ES8311) | ❌ | S, D | Strapping pin |
| 6 | I2S_DSOUT (ES7210 → ESP) | ❌ | S, D | |
| 38–41 | SD card, 1-bit SDMMC (D3/CMD/D0/CLK) | ❌ | S, D | Could hold long IMU logs later |
| 43 / 44 | UART0 TXD / RXD (header J3) | ❌ | S | |
| 1, 2, 3, 5 | Free, on header J6 | ❌ | S | |

## TCA9554 I/O expander (I2C 0x20, port 0)

| EXIO | Signal | Direction | Used | Source | Notes |
|---|---|---|---|---|---|
| 0 | TP_INT | in | optional | S, D | Touch interrupt (the demo polls touch instead) |
| 1 | BL_EN | out | ✅ | S, D | Backlight boost enable. Demo: 0 at init, 1 after the first frame |
| 2 | **IMU_INT1** | in | optional | S, D | QMI8658 INT1. Reaches the ESP only via expander INT → GPIO8 |
| 3 | **IMU_INT2** | in | optional | S, D | QMI8658 INT2 (data-ready / FIFO watermark) |
| 4 | RTC_INT | in | ❌ | S, D | |
| 5 | LCD_RST | out | ✅ | S, D | Demo sequence: 1 → 30 ms → 0 → 250 ms → 1 → 30 ms |
| 6 | **SYS_EN (power latch)** | out | ✅ **set to 1 first** | S, D | Holds the battery power switch (Q2 AO3401 via T1) on. Driving it to 0 powers the board off on battery |
| 7 | NS_MODE (NS4150B amp mode) | out | ❌ | S, D | Demo drives it to 1 |

## I2C devices

| Bus | Address | Device | Source |
|---|---|---|---|
| port 0 (47/48) | 0x6B | QMI8658 IMU | D (`EXAMPLE_IMU_ADDR`), SensorLib `QMI8658_L_SLAVE_ADDRESS` |
| port 0 | 0x51 | PCF85063 RTC | D |
| port 0 | 0x20 | TCA9554 | D (`ESP_IO_EXPANDER_I2C_TCA9554_ADDRESS_000`) |
| port 0 | 0x18 | ES8311 codec | D (codec default), not used yet |
| port 0 | 0x40 | ES7210 mic ADC | S (marked "0x40"), not used yet |
| port 1 (17/18) | 0x3B | AXS15231B touch | D (`EXAMPLE_PIN_NUM_TOUCH_ADDR`) |

## Display

- Controller: **AXS15231B** for both display and touch (QSPI display, I2C touch). This is not the ST7701 listed on the resources page. Component: `espressif/esp_lcd_axs15231b` [D].
- 172 × 640, RGB565, `LV_COLOR_16_SWAP=y`. The demo needs `full_refresh = 1`, flushing in 64-row DMA chunks from a full-frame PSRAM buffer [D].
- Touch read: write the 11-byte command `b5 ab a5 5a 00 00 00 0e 00 00 00`, read 32 bytes. Points = `buf[1]` (1–4), X = `((buf[2]&0x0f)<<8)|buf[3]`, Y = `((buf[4]&0x0f)<<8)|buf[5]`. The demo maps them to portrait as `x = Y`, `y = 640 − X` [D].

## IMU (QMI8658)

- Ranges: accel up to ±16 g, gyro up to ±2048 dps.
- Rate: in 6-DOF mode the accel runs at the gyro rate: 7174.4, 3587.2, 1793.6, **896.8** (our "~1 kHz") or 448.4 Hz.
- **Interrupt routing problem**: INT1 and INT2 go only to the TCA9554, not to a GPIO. DRDY is also
  a short pulse, and the TCA9554 clears its interrupt if an input returns to its old level before
  it's read, so data-ready through the expander is unreliable. **Implemented: polling on a gptimer**
  (300 µs; 500 µs lost samples with the radio on) in **SyncSample mode with the locking mechanism** (datasheet §13):
  1. Read STATUSINT (1 byte). If Avail = 0, there's no new sample; stop here (a cheap poll).
  2. Otherwise the sample is now locked. Burst-read STATUS0..GZ_H (19 bytes, ~0.5 ms).
     Reading GZ_H releases the lock.

  Without locking, about 1 sample in 2,000 was torn (registers updated mid-burst). This was
  measured on hardware: the 24-bit counter read as N+256, then N+1. With locking:
  0 in 53,000. Locking over I2C also needs the internal AHB clock gating disabled
  (CAL1_L = 1, CTRL9 command 0x12, handshake on STATUSINT.bit7 with CTRL8.bit7 = 1).
- Measured on a stick: QMI8658 revision 0x7C. The IMU's real rate is **882.8 Hz**,
  1.6% under the nominal 896.8 Hz (internal oscillator). Use `imu_ts` for timing, not the
  nominal rate. At rest: accel noise σ ≈ 2 mg; gyro noise σ ≈ 0.2 °/s; gyro bias ≈ (−1.0, +1.0, +0.2) °/s.
- The IMU's I2C bus is shared with the TCA9554, so backlight and LCD-reset writes compete with it. Do those only at init or from the IMU task itself, behind one bus mutex. Touch is on the other bus, so it doesn't compete.

## Power

- Charger: ETA6098, LED1 charge indicator. No charge-status GPIO on this board [S].
- 3V3 from the MP1605 buck, which runs from VSYS (USB or battery) [S].
- Boot order for the stick firmware:
  1. Hold GPIO42 low (backlight off).
  2. Bring up I2C port 0.
  3. **TCA9554: EXIO6 = 1 (latch power)**, EXIO1 = 0.
  4. LCD reset via EXIO5.
  5. Everything else.
- Power off (on battery): EXIO6 = 0 (long press of the PWR button in the demo).
