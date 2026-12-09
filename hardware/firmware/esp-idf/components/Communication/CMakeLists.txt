if(CONFIG_UART_LEGACY_CSV_TEST)
    set(communication_sources "src/uart_init.c")
else()
    set(communication_sources "src/uart_buffer.c" "src/data.c")
endif()

idf_component_register(
    SRCS ${communication_sources}
    INCLUDE_DIRS "include"
    REQUIRES esp_driver_uart drivers model fault_indicators driver
    PRIV_REQUIRES esp_timer
)
