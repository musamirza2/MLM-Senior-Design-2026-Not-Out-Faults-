if(CONFIG_LCD_TEST_MODE)
    set(lcd_sources "src/lcd_stub.c")
else()
    set(lcd_sources "src/i2c_driver.c" "src/lcd.c")
endif()

idf_component_register(
    SRCS "src/Fault_Indicators_Led.c" "src/i2c_driver.c" "src/lcd.c" "src/lcd_stub.c"
    INCLUDE_DIRS "include"
    REQUIRES esp_driver_gpio esp_driver_i2c drivers
    PRIV_REQUIRES esp_rom
)
