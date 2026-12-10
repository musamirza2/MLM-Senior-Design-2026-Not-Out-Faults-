#include "Fault_Indicators_Led.h"

#include <stdint.h>
#include "esp_err.h"
#include "driver/gpio.h"
#include "board.h"

static const gpio_num_t led_gpios[LED_COUNT] = {
    BOARD_LED_1_GPIO,
    BOARD_LED_2_GPIO,
    BOARD_LED_3_GPIO,
    BOARD_LED_4_GPIO,
    BOARD_LED_5_GPIO
};


#define LED_A       BOARD_LED_1_GPIO
#define LED_B       BOARD_LED_2_GPIO
#define LED_C       BOARD_LED_3_GPIO
#define LED_G       BOARD_LED_4_GPIO
#define LED_HEALTHY BOARD_LED_5_GPIO

void led_init(void)
{
    uint64_t pin_mask = 0;

    for (int i = 0; i < LED_COUNT; i++) {
        pin_mask |= (1ULL << led_gpios[i]);
    }

    gpio_config_t config = {
        .pin_bit_mask = pin_mask,
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };

    ESP_ERROR_CHECK(gpio_config(&config));
    led_all_off();
}

void led_set(led_id_t led, bool on)
{
    if (led < 0 || led >= LED_COUNT) {
        return;
    }

    ESP_ERROR_CHECK(gpio_set_level(led_gpios[led], on ? 1 : 0));
}

void led_on(led_id_t led)
{
    led_set(led, true);
}

void led_off(led_id_t led)
{
    led_set(led, false);
}

void led_all_on(void)
{
    for (int i = 0; i < LED_COUNT; i++) {
        led_on((led_id_t)i);
    }
}

void led_all_off(void)
{
    for (int i = 0; i < LED_COUNT; i++) {
        led_off((led_id_t)i);
    }
}

void LED_fault_control(int fault_idx)  {
    
led_all_off();
switch (fault_idx) {
    case 1: // "AB"
        led_on(LED_A);
        led_on(LED_B);
        break;
    case 2: // "ABC"
        led_on(LED_A);
        led_on(LED_B);
        led_on(LED_C);
        break;
    case 3: // "ABG"
        led_on(LED_A);
        led_on(LED_B);
        led_on(LED_G);
        break;
    case 4: // "AG"
        led_on(LED_A);
        led_on(LED_G);
        break;
    case 5: // "BC"
        led_on(LED_B);
        led_on(LED_C);
        break;
    case 6: // "BCG"
        led_on(LED_B);
        led_on(LED_C);
        led_on(LED_G);
        break;
    case 7: // "BG"
        led_on(LED_B);
        led_on(LED_G);
        break;
    case 8: // "CA"
        led_on(LED_C);
        led_on(LED_A);
        break;
    case 9: // "CAG"
        led_on(LED_C);
        led_on(LED_A);
        led_on(LED_G);
        break;
    case 10: // "CG"
        led_on(LED_C);
        led_on(LED_G);
        break;
    case 11: // "Healthy"
        led_on(LED_HEALTHY);
        break;
    default:
        break;
}


}

