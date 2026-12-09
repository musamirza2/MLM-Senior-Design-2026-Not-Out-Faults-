#include "lcd.h"

#include <stdbool.h>
#include "driver/i2c_master.h"
#include "esp_check.h"
#include "esp_log.h"
#include "esp_rom_sys.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "board.h"
#include "i2c_driver.h"
#include "esp_timer.h"

#define LCD_RS 0x01
#define LCD_ENABLE 0x04
#define LCD_BACKLIGHT 0x08
#define LCD_TIMEOUT_MS 20



static const char *TAG = "lcd";
static i2c_port_t lcd_port;
static uint8_t lcd_address;
static bool lcd_ready;
static bool lcd_connected;
static esp_err_t lcd_status = ESP_ERR_INVALID_STATE;
static int64_t retry_after_us;

/* Standard PCF8574 backpack mapping. RW stays low for all writes. */
static void lcd_write_nibble(uint8_t nibble, bool is_data) {
    if (lcd_status != ESP_OK) return;
    uint8_t value = (uint8_t)((nibble & 0x0F) << 4) |
                    LCD_BACKLIGHT | (is_data ? LCD_RS : 0);
    const uint8_t pulse[] = {value, value | LCD_ENABLE, value};
    lcd_status = i2c_driver_write_timeout(
        lcd_port,
        lcd_address,
        pulse,
        sizeof(pulse), LCD_TIMEOUT_MS
    );
    if (lcd_status != ESP_OK) {
        retry_after_us = esp_timer_get_time() + 1000000;
        ESP_LOGE(TAG, "LCD transfer failed: %s", esp_err_to_name(lcd_status));
        return;
    }

    esp_rom_delay_us(50);
}

static void lcd_write_byte(uint8_t value, bool is_data) {
    lcd_write_nibble(value >> 4, is_data);
    lcd_write_nibble(value & 0x0F, is_data);
}

static esp_err_t lcd_connect(void) {
    const i2c_driver_config_t config = {
        .port = I2C_DRIVER_MASTER_PORT_DEFAULT,
        .sda_io_num = I2C_DRIVER_SDA_IO_DEFAULT,
        .scl_io_num = I2C_DRIVER_SCL_IO_DEFAULT,
        .clk_speed_hz = I2C_DRIVER_CLOCK_SPEED_DEFAULT,
        .pullup_enable = true,
    };

    ESP_LOGI(TAG, "LCD I2C: SDA=GPIO%d SCL=GPIO%d, clock=%lu Hz",
             (int)config.sda_io_num, (int)config.scl_io_num,
             (unsigned long)config.clk_speed_hz);
    esp_err_t err = i2c_driver_init(&config);
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        return err;
    }

    const uint8_t addresses[] = {0x27, 0x3F};

    for (size_t i = 0; i < sizeof(addresses); i++) {
        err = i2c_driver_probe(config.port, addresses[i]);
        if (err == ESP_OK) {
            lcd_port = config.port;
            lcd_address = addresses[i];
            ESP_LOGI(TAG, "LCD backpack acknowledged at 0x%02X", lcd_address);
            return i2c_driver_attach(lcd_port, lcd_address);
        }
    }

    // Diagnose other addresses without sending LCD commands to unknown devices.
    ESP_LOGW(TAG, "No ACK at 0x27/0x3F; scanning I2C addresses 0x08-0x77");
    unsigned found = 0;
    for (uint8_t address = 0x08; address <= 0x77; ++address) {
        err = i2c_driver_probe(config.port, address);
        if (err == ESP_OK) {
            ESP_LOGI(TAG, "I2C device found at 0x%02X", address);
            ++found;
        } else if (err != ESP_ERR_NOT_FOUND) {
            ESP_LOGE(TAG, "I2C scan failed at 0x%02X: %s; check SDA/SCL idle levels and pull-ups",
                     address, esp_err_to_name(err));
            return err;
        }
    }
    ESP_LOGW(TAG, "I2C scan complete: %u device(s) found", found);
    return ESP_ERR_NOT_FOUND;
}

static void lcd_initialize_controller(void) {
    lcd_ready = false;
    /* Recover nibble alignment as well as controller settings after a failed
     * transfer. Reuse the attached device; never rescan/reallocate in the UI. */
    lcd_write_nibble(0x03, false);
    vTaskDelay(pdMS_TO_TICKS(10));
    lcd_write_nibble(0x03, false);
    esp_rom_delay_us(150);
    lcd_write_nibble(0x03, false);
    lcd_write_nibble(0x02, false);
    if (lcd_status != ESP_OK) return;
    lcd_ready = true;
    lcd_send_command(0x28); /* 4-bit, two lines, 5x8 font. */
    lcd_send_command(0x08);
    lcd_send_command(0x01);
    lcd_send_command(0x06);
    lcd_send_command(0x0C);
    if (lcd_status == ESP_OK) ESP_LOGI(TAG, "LCD initialization commands sent");
    else lcd_ready = false;
}

void lcd_init(void) {
    if (lcd_ready) return;
    vTaskDelay(pdMS_TO_TICKS(50));
    if (!lcd_connected) {
        lcd_status = lcd_connect();
        if (lcd_status != ESP_OK) {
            ESP_LOGE(TAG, "LCD unavailable (%s): check wiring, power and backpack address",
                     esp_err_to_name(lcd_status));
            return;
        }
        lcd_connected = true;
    }
    lcd_status = ESP_OK;
    lcd_initialize_controller();
}

void lcd_send_command(uint8_t command) {
    if (!lcd_ready || lcd_status != ESP_OK) return;
    lcd_write_byte(command, false);
    if (command == 0x01 || command == 0x02) esp_rom_delay_us(2000);
}

void lcd_print(const char *str) {
    if (!lcd_ready || str == NULL) return;
    while (*str != '\0' && lcd_status == ESP_OK) lcd_write_byte((uint8_t)*str++, true);
}

bool lcd_begin_update(void) {
    if (!lcd_connected) return false;
    if (lcd_status != ESP_OK || !lcd_ready) {
        if (esp_timer_get_time() < retry_after_us) return false;
        lcd_status = ESP_OK;
        lcd_initialize_controller();
    }
    return lcd_ready && lcd_status == ESP_OK;
}

esp_err_t lcd_get_status(void) {
    return lcd_status;
}
