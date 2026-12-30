set(MAIN_SRCS
    "main.c"
    "keymap.c"
    "usb_device.c"
    "ble_fire_remote.c"
    "opus_bridge.c"
)

if(NOT BOARD_S3_ZERO)
    list(APPEND MAIN_SRCS "amoled_ui.c")
endif()

idf_component_register(
    SRCS ${MAIN_SRCS}
    INCLUDE_DIRS "."
    REQUIRES
        bt
        nvs_flash
        driver
        esp_timer
        esp_tinyusb
        esp_audio_codec
        led_strip
)

if(BOARD_S3_ZERO)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE BOARD_S3_ZERO=1)
endif()

# Enable TinyUSB UAC 1.0 Microphone (16 kHz mono 16-bit) alongside HID
idf_component_get_property(tusb_lib espressif__tinyusb COMPONENT_LIB)
set(uac_defs
    CFG_TUD_AUDIO=1
    CFG_TUD_AUDIO_FUNC_1_N_AS_INT=1
    CFG_TUD_AUDIO_FUNC_1_CTRL_BUF_SZ=64
    CFG_TUD_AUDIO_ENABLE_EP_IN=1
    CFG_TUD_AUDIO_FUNC_1_N_BYTES_PER_SAMPLE_TX=2
    CFG_TUD_AUDIO_FUNC_1_N_CHANNELS_TX=1
    CFG_TUD_AUDIO_FUNC_1_SAMPLE_RATE=16000
    CFG_TUD_AUDIO_EP_SZ_IN=34
    CFG_TUD_AUDIO_FUNC_1_EP_IN_SZ_MAX=34
    CFG_TUD_AUDIO_FUNC_1_EP_IN_SW_BUF_SZ=256
    CFG_TUD_AUDIO_FUNC_1_DESC_LEN=TUD_AUDIO10_MIC_ONE_CH_DESC_LEN\(1\)
)
target_compile_definitions(${tusb_lib} PUBLIC ${uac_defs})
target_compile_definitions(${COMPONENT_LIB} PRIVATE ${uac_defs})
