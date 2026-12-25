idf_component_register(
    SRCS "epd1085.c"
    INCLUDE_DIRS "include"
    REQUIRES driver esp_timer freertos
)
