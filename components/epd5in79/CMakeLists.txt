idf_component_register(
    SRCS "epd5in79.c" "epd_waveform.c"
    INCLUDE_DIRS "include"
    REQUIRES driver esp_timer freertos
)
