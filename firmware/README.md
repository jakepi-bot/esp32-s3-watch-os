# Firmware source

ESP-IDF project for the Waveshare ESP32-S3-Touch-AMOLED-2.06. This is the code behind
the image the [browser flasher](../webflasher) serves.

- **Build**: `idf.py set-target esp32s3 && idf.py build` with ESP-IDF v5.5.x, then
  `idf.py -p <port> flash`. [docs/flashing.md](../docs/flashing.md#building-from-source)
  has the whole sequence, including the merged image the web flasher needs.
- **Tests**: `python3 tests/run_tests.py layout tap corners steps` drives the watch over
  a serial console. It needs a host with the watch on USB and `WATCH_SSH_HOST` set; see
  [tests/README.md](tests/README.md).
- **Architecture**: [docs/architecture.md](../docs/architecture.md).
- **Hardware notes** (pins, panel, what the vendor BSP does not provide):
  [docs/hardware.md](../docs/hardware.md).

```
main/
  main.c            boot order, power management, the button, the main loop
  ui.c              view manager, gestures, corner audit
  face_*.c          clock faces
  app_*.c           launcher, notifications, steps, recorder, settings, calc, timer
  svc_*.c           services: audio, recorder+upload, steps, ANCS, connectivity, time, alarm
components/watch_drivers/
  AXP2101 PMU, PCF85063 RTC, QMI8658 IMU, motor, touch, panel helpers
```
