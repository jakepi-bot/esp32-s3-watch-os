idf_component_register(
    SRCS "main.c"
         "console.c"
         "ui.c"
         "apps.c"
         "app_settings.c"
         "app_notif.c"
         "app_stopwatch.c"
         "app_timer.c"
         "app_alarm.c"
         "app_calc.c"
         "app_recorder.c"
         "settings.c"
         "svc_time.c"
         "svc_notif.c"
         "svc_alarm.c"
         "svc_conn.c"
         "svc_ancs.c"
         "svc_gatt.c"
         "ancs_parse.c"
         "svc_rec.c"
         "rec_multipart.c"
         "rec_adpcm.c"
         "svc_audio.c"
         "svc_steps.c"
         "pwr_log.c"
         "app_steps.c"
         "app_sleep.c"
         "svc_sleep.c"
         "svc_night.c"
         "face_digital.c"
         "face_minimal.c"
         "face_info.c"
         "fonts/time_120.c"
         "build_stamp.c"
    INCLUDE_DIRS "."
    REQUIRES sdmmc esp_driver_i2c nvs_flash esp_timer esp_app_format esp_coex esp_pm
             bt esp_driver_i2s esp_codec_dev esp_wifi esp_netif esp_event esp_http_client driver esp_driver_ledc esp_lcd_touch esp_lcd console
             waveshare__esp32_s3_touch_amoled_2_06
             lvgl__lvgl
             watch_drivers
)

# The BSP's own Kconfig switch for this is not reaching its build, so it is forced
# here: the TF card is a scratch disk for recordings, and IDF's FatFs cannot read
# exFAT at all, so a blank or exFAT card must be formatted rather than rejected.
idf_component_get_property(wd_bsp_lib waveshare__esp32_s3_touch_amoled_2_06 COMPONENT_LIB)
target_compile_definitions(${wd_bsp_lib} PRIVATE CONFIG_BSP_SD_FORMAT_ON_MOUNT_FAIL=1)
