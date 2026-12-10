# Face preview (host renderer)

Renders a watch face to an image on the build host — no flashing, no bench time.
Uses the real face sources and the real Montserrat fonts, with LVGL 9.5 built for
the host in software rendering mode.

```
./build.sh                       # builds ./build/preview (first run takes a minute)
./build/preview digital out.ppm 9 5 0 0      # name out hour minute 24h seconds
./build/preview analog  out.ppm 17 47 1 0
ffmpeg -y -i out.ppm out.png
```

Arguments after the output path are `hour`, `minute`, `use_24h` (0/1), `show_seconds`
(0/1). Example renders live in `docs/renders/`.

Notes:
- `shim/esp_err.h` is a one-line stand-in so the firmware headers compile off-target.
- `lv_conf.h` enables colour depth 16 plus Montserrat 14/16/20/28/48, matching the
  device's Kconfig settings. Keep them in sync when adding fonts.
- `face_info.c` is not built here: it pulls in the I2C drivers and ESP headers.
