idf_component_register(
    SRCS
        "src/BleKbdHost.cpp"
        "src/internal/BleKbdHid.cpp"
    INCLUDE_DIRS
        "src"
    PRIV_REQUIRES
        nvs_flash
        esp_timer
        bt
)

# [D469] B′ 快速订阅要直接调 ble_gattc_write_flat() 写 CCCD。
# IDF 的 bt 组件没把 nimble host 头文件放进公共 include 路径，这里显式补一条。
target_include_directories(${COMPONENT_LIB} PRIVATE
    "${IDF_PATH}/components/bt/host/nimble/nimble/nimble/host/include"
)
