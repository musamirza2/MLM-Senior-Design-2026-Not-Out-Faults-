idf_component_register(
    SRCS "src/uart_init.c" "src/uart_buffer.c"
    INCLUDE_DIRS "include"
    REQUIRES esp_driver_uart drivers model fault_indicators driver
)
