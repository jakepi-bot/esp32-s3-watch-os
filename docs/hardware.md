# Hardware

## The board

[Waveshare ESP32-S3-Touch-AMOLED-2.06](https://www.waveshare.com/esp32-s3-touch-amoled-2.06.htm)

| | |
|---|---|
| SoC | ESP32-S3R8 — dual-core LX7 at 240 MHz, 8 MB octal PSRAM in package |
| Flash | 32 MB |
| Display | 2.06" AMOLED, 410 × 502, QSPI, SH8601 command set (CO5300 panel) |
| Touch | FT6146 capacitive, I2C address **0x38** |
| Audio | ES8311 speaker codec + ES7210 dual-microphone ADC |
| Power | AXP2101 PMU, MX1.25 lithium cell |
| RTC | PCF85063, I2C **0x51**, with its own backup cell |
| Motion | QMI8658 6-axis IMU |
| Storage | microSD |
| Radio | Wi-Fi 2.4 GHz + Bluetooth 5 LE |

## Pins

From the vendor BSP header (`esp32_s3_touch_amoled_2_06.h`):

| Function | GPIO |
|---|---|
| QSPI data 0–3 | 4, 5, 6, 7 |
| QSPI PCLK / CS | 11 / 12 |
| Panel reset | 8 |
| Touch reset / interrupt | 9 / 38 |
| I2C SCL / SDA | 14 / 15 |
| I2S MCLK / BCLK / WS | 16 / 41 / 45 |
| I2S DIN (mic) / DOUT (speaker) | 42 / 40 |
| Speaker amplifier enable | 46 |
| Vibration motor | 18 (LEDC PWM, undocumented on the vendor pinout) |
| microSD CLK / CMD / D0 | 2 / 1 / 3 |
| Backlight | none — panel command `0x51` |
| Power key | AXP2101 interrupt, not a GPIO |
| BOOT button | 0 (GPIO0) |
| Panel tearing input (LCD_TE) | 13 |

The power key is deliberately *not* a GPIO: it is an interrupt from the PMU, polled at
about 2 Hz by the firmware. Holding it at power-on puts the board into download mode.

## What the vendor BSP gives you, and what it does not

`waveshare/esp32_s3_touch_amoled_2_06` (v2.0.1) covers the display, touch, audio codecs,
I2C bus and SD card. It does **not** provide:

- **AXP2101** — battery voltage, charge state, power-key IRQ, backlight-independent shutdown
- **PCF85063** — the real-time clock
- **QMI8658** — the accelerometer behind raise-to-wake and step counting

All three are implemented in `components/watch_drivers`. `CONFIG_BSP_CAPS_IMU` is off, so
the BSP does not try to bring up its own IMU driver on the same bus.

Panel notes worth knowing before you change anything:

- There is **no backlight GPIO**. Brightness is panel command `0x51`, 0 = off, 255 = max.
  `bsp_display_start()` sets it to 100%, which is too bright for a worn watch — the
  firmware restores the stored value after the BSP starts.
- Touch is an FT6146 at `0x38`, not the FT3168 some wiki pages list for this board.
- **GPIO13 is the panel's tearing-effect input (LCD_TE), not a boost enable.** Do not
  drive it. The panel's supply enable is `DSI_PWR_EN` on ALDO2 (the board owner
  measured that switching ALDO2 off costs +13 mA); sleep is `SLPIN (0x10)` and wake is
  `SLPOUT (0x11)` alone.
- The glass has roughly a 56 px corner radius while the panel is 410 × 502. Anything drawn
  near a corner is physically cut off, which is why the UI keeps a safe inset and why
  `ui audit` exists.

## Battery and charging

The MX1.25 cell that ships with the board option is the intended battery. Charging is over
USB-C and managed by the AXP2101; the Power app shows percentage, cell voltage, charge
state and PMU temperature. The PMU also cuts the rails on shutdown, so the watch really
does stop drawing current when it is off.

The cell is sold as 400 mAh, but an owner's measurement of the board's cell put it nearer
150–200 mAh, so treat the label as marketing and judge life from the voltage trace.

Measured on the bench: roughly a day and a half with Bluetooth on and default brightness,
longer with Bluetooth off or the minimal face. The single largest lever is brightness;
see [power.md](power.md) for the full picture and the on-device trace.

## What is not on this board

- No speaker amplifier beyond the ES8311's own output — it is a small watch speaker.
- No Wi-Fi 5 GHz radio.
- No crown. There are two buttons: the AXP2101 power key on the top edge and the BOOT
  button (GPIO0) on the board edge. The coin motor is on GPIO18 with LEDC PWM — the pin
  is wired on the board but missing from the published GPIO table, so it is easy to miss.

## Before you flash

Back up the stock image. There is no way to download it again, and the board has no
recovery partition:

```bash
esptool.py --chip esp32s3 -p /dev/ttyACM0 -b 921600 \
  read_flash 0x0 0x2000000 watch-stock-backup.bin
```
