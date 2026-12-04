if(CONFIG_UART_LEGACY_CSV_TEST)
    set(communication_sources "src/uart_init.c")
else()
    set(communication_sources "src/uart_buffer.c")
endif()

idf_component_register(
<<<<<<< HEAD
    SRCS ${communication_sources}
=======
    SRCS "src/uart_init.c" "src/uart_buffer.c"
>>>>>>> aff1158eabb383b61bd4ed212d178e51f36d27e8
    INCLUDE_DIRS "include"
    REQUIRES esp_driver_uart drivers model fault_indicators driver
)