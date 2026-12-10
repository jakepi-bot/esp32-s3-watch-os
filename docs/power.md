# Power and battery

The watch runs from a single-cell LiPo on an AXP2101 PMU. That chip is a charger and a
regulator; it is not a fuel gauge, and it has **no battery current ADC**. XPowersLib
implements `getBattDischargeCurrent()` for the AXP192 and AXP202 only. Registers
`0x34/0x35` look like a current reading but are the battery **voltage** ADC, and the
charge-current registers hold the configured limit (300 mA), not a measurement.

So there is no honest milliamp number to print, and the firmware says `current n/a`. If
you add a power meter, measure it in-line with the battery, not on USB.

## How to measure discharge

Everything below is measured with the on-device tracer, which records one sample per
minute in PSRAM (mirrored to NVS, so it survives a reboot) and prints it over the
console:

```
pwrlog          # t_s, uptime, %, mV, current, screen-on seconds, radio flags
pwrlog clear    # start a fresh run
```

Voltage slope off the cable is the only comparable signal. Compare equal windows from
the same starting voltage, and let the pack rest a minute after unplugging — the first
minutes are charge relaxation, not load.

## What was actually draining it (1.1.0)

1. **The Bluetooth controller never released `APB_FREQ_MAX`.** With modem sleep off, the
   controller holds that power-management lock for as long as it is initialised, which
   pins the CPU at 240 MHz around the clock. `esp_pm_dump_locks` shows it as
   `bt APB_FREQ_MAX active=1` in every sample. Enabling
   `BT_CTRL_MODEM_SLEEP` + `MODEM_SLEEP_MODE_1` + `LPCLK_SEL_MAIN_XTAL` +
   `MAIN_XTAL_PU_DURING_LIGHT_SLEEP` lets the controller release it between events.
2. **Brightness 0 is not display-off.** The SH8601 keeps scanning and LVGL keeps
   re-rendering the face every 15 ms, so the display path never leaves the power budget.
   The display refresh timer is now paused when the screen sleeps and resumed on every
   wake path.
3. **Advertising backoff never engaged without a previous connection.** The slow-adv
   timer was anchored on the last connection time, so a watch that had not connected
   since boot advertised at 100 ms forever. It now anchors on boot: 100 ms for the first
   two minutes, 500 ms after that until a phone connects.

Measured on the bench, screen off, phone absent, Wi-Fi parked: 8.9 mV/min before,
4.9 mV/min after, on the same protocol.

## What is left

The panel is still powered while the screen is dark — this BSP exposes no panel sleep
command, so `SLPIN` would need a change to the Waveshare component or a vendored copy of
it. The percentage readout is derived from voltage through a lookup curve and is coarse
at the top of the range; treat 100% as "4.2 V" rather than a capacity measurement.
