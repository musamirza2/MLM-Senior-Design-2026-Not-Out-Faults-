#include "lcd.h"

#include <stddef.h>
#include <stdint.h>

#include "esp_log.h"

static const char *TAG = "lcd_stub";
static unsigned current_row = 1;

bool lcd_begin_update(void) { return true; }
esp_err_t lcd_get_status(void) { return ESP_OK; }

void lcd_init(void)
{
    current_row = 1;
    ESP_LOGI(TAG, "LCD test mode enabled; output redirected to native USB console");
}

void lcd_send_command(uint8_t command)
{
    if (command == 0x80) {
        current_row = 1;
    } else if (command == 0xC0) {
        current_row = 2;
    }
}

void lcd_print(const char *str)
{
    if (str == NULL) {
        return;
    }

    ESP_LOGI(TAG, "LCD row %u: %s", current_row, str);
}
