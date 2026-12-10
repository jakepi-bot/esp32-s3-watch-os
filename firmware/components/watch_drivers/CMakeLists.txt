idf_component_register(
    SRCS "drv_rtc.c" "drv_pmu.cpp" "drv_touch_probe.c" "drv_motor.c" "drv_imu.c"
    INCLUDE_DIRS "include"
    REQUIRES esp_driver_i2c esp_driver_ledc esp_timer log xpowers
)
