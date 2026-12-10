idf_component_register(
    SRCS "src/uart_buffer.c" "src/data.c"
    INCLUDE_DIRS "include"
    REQUIRES esp_driver_uart drivers model fault_indicators driver
    PRIV_REQUIRES esp_timer
)
