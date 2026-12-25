idf_component_register(
    SRCS "oled1322.c"
    INCLUDE_DIRS "include"
    REQUIRES driver esp_timer freertos
)
