idf_component_register(
    SRCS
        "main.cpp"
        "bluetooth_hfp.cpp"
        "audio_stream.cpp"
        "mfcc.cpp"
        "inference.cpp"
        "device_control.cpp"
        "oled_display.cpp"
        "model_data.cc"
    INCLUDE_DIRS "."
    REQUIRES
        bt
        nvs_flash
        driver
        esp_timer
        esp-dsp
        esp-tflite-micro
)

