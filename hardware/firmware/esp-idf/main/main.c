#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "Fault_Indicators_Led.h"
#include "lcd.h"
#include "esp_log.h"
#include "features_extraction.h"

#include "uart_buffer.h"

void app_main(void) {
    led_init();
    led_all_off();
    lcd_init();
    lcd_send_command(0x80);
    lcd_print("DATA UNAVAILABLE");
    lcd_send_command(0xC0);
    lcd_print("STARTING        ");

    esp_err_t uart_status = pipeline_init();
    if (uart_status == ESP_OK) {
        uart_status = pipeline_start();
    }
    if (uart_status != ESP_OK) {
        ESP_LOGE("main", "S0 pipeline initialization failed: %s; data remains unavailable",
                 esp_err_to_name(uart_status));
    }
}
