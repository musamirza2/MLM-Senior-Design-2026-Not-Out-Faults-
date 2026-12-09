#include "sdkconfig.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "Fault_Indicators_Led.h"
#include "lcd.h"
#include "esp_log.h"
#include "features_extraction.h"

#if CONFIG_UART_LEGACY_CSV_TEST
#include "uart_drivers.h"
#else
#include "uart_buffer.h"
#endif

void app_main(void) {
    led_init();
    led_all_off();
    lcd_init();
    lcd_send_command(0x80);
    lcd_print("DATA UNAVAILABLE");
    lcd_send_command(0xC0);
    lcd_print("STARTING        ");

#if CONFIG_UART_LEGACY_CSV_TEST
    // Legacy diagnostics are an exclusive build, not a second reader on the final UART.
    esp_err_t uart_status = uart_init();
    if (uart_status != ESP_OK) {
        ESP_LOGE("main", "Legacy UART initialization failed: %s", esp_err_to_name(uart_status));
        return;
    }
    TaskHandle_t rx_task = NULL;
    if (xTaskCreate(uart_rx_task, "uart_rx_task", TASK_STACK_SIZE,
                     NULL, 10, &rx_task) != pdPASS) {
        ESP_LOGE("main", "Legacy UART task creation failed");
        return;
    }
    if (xTaskCreate(lcd_prediction_task, "lcd_prediction", TASK_STACK_SIZE,
                     NULL, 4, NULL) != pdPASS) {
        vTaskDelete(rx_task);
        ESP_LOGE("main", "Legacy display task creation failed");
        return;
    }
    ESP_LOGW("main", "Legacy CSV diagnostic selected; binary pipeline is not running");
#else
    esp_err_t uart_status = pipeline_init();
    if (uart_status == ESP_OK) {
        uart_status = pipeline_start();
    }
    if (uart_status != ESP_OK) {
        ESP_LOGE("main", "S0 pipeline initialization failed: %s; data remains unavailable",
                 esp_err_to_name(uart_status));
    }
#endif
}
