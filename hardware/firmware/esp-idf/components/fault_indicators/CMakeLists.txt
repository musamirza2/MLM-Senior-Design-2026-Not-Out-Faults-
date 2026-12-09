if(CONFIG_LCD_TEST_MODE)
    set(lcd_sources "src/lcd_stub.c")
else()
    set(lcd_sources "src/i2c_driver.c" "src/lcd.c")
endif()

idf_component_register(
    SRCS "src/Fault_Indicators_Led.c" ${lcd_sources}
    INCLUDE_DIRS "include"
    REQUIRES esp_driver_gpio esp_driver_i2c drivers
    PRIV_REQUIRES esp_rom esp_timer
)
