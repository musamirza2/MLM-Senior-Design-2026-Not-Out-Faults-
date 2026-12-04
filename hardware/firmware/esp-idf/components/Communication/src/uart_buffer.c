#include <stdbool.h>
#include "sdkconfig.h"
#include "uart_buffer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/event_groups.h"
#include "driver/uart.h"
#include "esp_log.h"
#include "board.h"
#include "peripherals.h"
#include "lcd.h"
#include "freertos/queue.h"

#define PIPELINE_START_BIT       BIT0
#define PIPELINE_STOP_BIT        BIT1
#define PIPELINE_RX_STOPPED_BIT  BIT2
#define PIPELINE_UI_STOPPED_BIT  BIT3
#define PIPELINE_DATA_RX_BIT     BIT4
#define PIPELINE_STOP_TIMEOUT_MS 1000


typedef enum {
    PIPELINE_UNINITIALIZED,
    PIPELINE_INITIALIZED,
    PIPELINE_STARTING,
    PIPELINE_RUNNING,
    PIPELINE_STOPPING,
} pipeline_state_t;

typedef struct {
    pipeline_state_t state;
    bool uart_owned;
    QueueHandle_t uart_events; // Owned and deleted by the UART driver.
    EventGroupHandle_t lifecycle_events;
    TaskHandle_t rx_task;
    TaskHandle_t ui_task;
} uart_resources_t;

static uart_resources_t resources;
static const char *TAG = "UART_Buffer";

static bool valid_port(uart_port_t port) {
    return port >= UART_NUM_0 && port < UART_NUM_MAX;
}

static TickType_t stop_timeout_ticks(void) {
    TickType_t ticks = pdMS_TO_TICKS(PIPELINE_STOP_TIMEOUT_MS);
    return ticks > 0 ? ticks : 1;
}

esp_err_t pipeline_init(void) {
    if (resources.state != PIPELINE_UNINITIALIZED) {
        return ESP_ERR_INVALID_STATE;
    }

    resources.lifecycle_events = xEventGroupCreate();
    if (resources.lifecycle_events == NULL) {
        return ESP_ERR_NO_MEM;
    }

    resources.state = PIPELINE_INITIALIZED;
    return ESP_OK;
}

esp_err_t RX_RING_BUFFER_Init(void) {
    if ((resources.state != PIPELINE_INITIALIZED &&
         resources.state != PIPELINE_STARTING) || resources.uart_owned) {
        return ESP_ERR_INVALID_STATE;
    }

    // Reject unconfirmed wiring instead of silently retaining a pin mapping.
    if (!valid_port(UART_PORT_NUM) || !GPIO_IS_VALID_OUTPUT_GPIO(UART_TX_PIN) ||
        !GPIO_IS_VALID_GPIO(UART_RX_PIN) || UART_TX_PIN == UART_RX_PIN ||
        UART_BAUD_RATE <= 0 || RX_BUF_SIZE <= 0 || UART_RX_EVENT_QUEUE_SIZE <= 0) {
        return ESP_ERR_INVALID_ARG;
    }

#if defined(CONFIG_ESP_CONSOLE_UART) && CONFIG_ESP_CONSOLE_UART
    if (CONFIG_ESP_CONSOLE_UART_NUM == UART_PORT_NUM) {
        ESP_LOGE(TAG, "Console and sample link cannot share the same UART");
        return ESP_ERR_INVALID_STATE;
    }
#endif

    if (uart_is_driver_installed(UART_PORT_NUM)) {
        return ESP_ERR_INVALID_STATE;
    }

    const uart_config_t uart_cfg = {
        .baud_rate  = UART_BAUD_RATE,
        .data_bits  = UART_DATA_8_BITS,
        .parity     = UART_PARITY_DISABLE,
        .stop_bits  = UART_STOP_BITS_1,
        .flow_ctrl  = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_DEFAULT,
    };

    esp_err_t err = uart_param_config(UART_PORT_NUM, &uart_cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to configure UART parameters: %s", esp_err_to_name(err));
        return err;
    }
    err = uart_set_pin(UART_PORT_NUM, UART_TX_PIN, UART_RX_PIN,
                       UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to configure UART pins: %s", esp_err_to_name(err));
        return err;
    }

    // The driver owns its RX ring and event queue; application code only borrows the handle.
    err = uart_driver_install(UART_PORT_NUM, RX_BUF_SIZE, 0,
                              UART_RX_EVENT_QUEUE_SIZE, &resources.uart_events, 0);
    if (err != ESP_OK) {
        resources.uart_events = NULL;
        ESP_LOGE(TAG, "Failed to install UART driver: %s", esp_err_to_name(err));
        return err;
    }
    resources.uart_owned = true;

    // Set data thresholds without replacing the driver's default error interrupt mask.
    err = uart_set_rx_full_threshold(UART_PORT_NUM, UART_RX_FIFO_FULL_THRESHOLD);
    if (err == ESP_OK) {
        err = uart_set_rx_timeout(UART_PORT_NUM, UART_RX_TIMEOUT_SYMBOLS);
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to configure UART thresholds: %s", esp_err_to_name(err));
        esp_err_t cleanup_err = uart_driver_delete(UART_PORT_NUM);
        if (cleanup_err == ESP_OK) {
            resources.uart_owned = false;
            resources.uart_events = NULL;
        } else {
            // A retained, partially configured driver must never be started as usable.
            resources.state = PIPELINE_STOPPING;
            ESP_LOGE(TAG, "UART rollback failed: %s", esp_err_to_name(cleanup_err));
        }
    }
    return err;
}

esp_err_t pipeline_stop(void) {
    if (resources.state == PIPELINE_UNINITIALIZED) {
        return ESP_OK;
    }

    // Lifecycle functions are control-task only; a worker cannot wait for its own stop.
    TaskHandle_t caller = xTaskGetCurrentTaskHandle();
    if ((resources.rx_task != NULL && caller == resources.rx_task) ||
        (resources.ui_task != NULL && caller == resources.ui_task)) {
        return ESP_ERR_INVALID_STATE;
    }

    resources.state = PIPELINE_STOPPING;
    EventBits_t required = 0;
    if (resources.rx_task != NULL) required |= PIPELINE_RX_STOPPED_BIT;
    if (resources.ui_task != NULL) required |= PIPELINE_UI_STOPPED_BIT;
    xEventGroupSetBits(resources.lifecycle_events, PIPELINE_STOP_BIT);

    if (required != 0) {
        EventBits_t stopped = xEventGroupWaitBits(resources.lifecycle_events, required,
                                                  pdFALSE, pdTRUE, stop_timeout_ticks());
        if ((stopped & required) != required) {
            ESP_LOGE(TAG, "Pipeline stop timed out; resources retained for a later retry");
            return ESP_ERR_TIMEOUT;
        }
    }

    // An acknowledgment can wake this core before the worker finishes SetBits.
    // Wait until both workers actually park before deleting their event group.
    TickType_t remaining = stop_timeout_ticks();
    while ((resources.rx_task != NULL && eTaskGetState(resources.rx_task) != eSuspended) ||
           (resources.ui_task != NULL && eTaskGetState(resources.ui_task) != eSuspended)) {
        if (remaining == 0) {
            ESP_LOGE(TAG, "Pipeline workers did not park; resources retained for a later retry");
            return ESP_ERR_TIMEOUT;
        }
        --remaining;
        vTaskDelay(1);
    }

    // Workers are suspended after acknowledgment; no kernel resource access remains.
    if (resources.rx_task != NULL) {
        vTaskDelete(resources.rx_task);
        resources.rx_task = NULL;
    }
    if (resources.ui_task != NULL) {
        vTaskDelete(resources.ui_task);
        resources.ui_task = NULL;
    }
    if (resources.uart_owned) {
        esp_err_t err = uart_driver_delete(UART_PORT_NUM);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "Failed to remove owned UART driver: %s", esp_err_to_name(err));
            return err;
        }
        resources.uart_owned = false;
        resources.uart_events = NULL;
    }

    vEventGroupDelete(resources.lifecycle_events);
    resources.lifecycle_events = NULL;
    resources.state = PIPELINE_UNINITIALIZED;
    return ESP_OK;
}

esp_err_t pipeline_start(void) {
    if (resources.state != PIPELINE_INITIALIZED) {
        return ESP_ERR_INVALID_STATE;
    }
    resources.state = PIPELINE_STARTING;

    esp_err_t err = ESP_ERR_NO_MEM;
    if (xTaskCreate(lcd_prediction_task, "lcd_prediction", UART_UI_TASK_STACK_SIZE,
                     NULL, UART_UI_TASK_PRIORITY, &resources.ui_task) != pdPASS) {
        goto fail;
    }
    if (xTaskCreate(uart_Ring_Buffer_task, "uart_rx_task", UART_RX_TASK_STACK_SIZE,
                     NULL, UART_RX_TASK_PRIORITY, &resources.rx_task) != pdPASS) {
        goto fail;
    }

    if (!resources.uart_owned) {
        err = RX_RING_BUFFER_Init();
        if (err != ESP_OK) goto fail;
    }
    err = uart_flush_input(UART_PORT_NUM);
    if (err != ESP_OK) goto fail;

    resources.state = PIPELINE_RUNNING;
    xEventGroupSetBits(resources.lifecycle_events, PIPELINE_START_BIT);
    ESP_LOGI(TAG, "S0 started: UART%d %d baud; receiver idle, no decoding or predictions",
             (int)UART_PORT_NUM, UART_BAUD_RATE);
    return ESP_OK;

fail:
    ESP_LOGE(TAG, "Pipeline startup failed: %s", esp_err_to_name(err));
    esp_err_t cleanup_err = pipeline_stop();
    return cleanup_err == ESP_OK ? err : cleanup_err;
}

static bool task_wait_for_start(void) {
    EventBits_t bits = xEventGroupWaitBits(resources.lifecycle_events,
                                           PIPELINE_START_BIT | PIPELINE_STOP_BIT,
                                           pdFALSE, pdFALSE, portMAX_DELAY);
    return (bits & PIPELINE_STOP_BIT) == 0;
}

static void task_park(EventBits_t stopped_bit) {
    xEventGroupSetBits(resources.lifecycle_events, stopped_bit);
    // The control task deletes this worker after acknowledgment, before releasing resources.
    vTaskSuspend(NULL);
}

/*
void uart_Ring_Buffer_task(void *pvParameters) {
    (void)pvParameters;
    if (task_wait_for_start()) { 
        // S0 deliberately does not read UART input. Byte reception starts in S1.
        xEventGroupWaitBits(resources.lifecycle_events, PIPELINE_STOP_BIT,
                             pdFALSE, pdTRUE, portMAX_DELAY);
    }
    task_park(PIPELINE_RX_STOPPED_BIT);
}

void lcd_prediction_task(void *pvParameters) {
    (void)pvParameters;
    if (task_wait_for_start()) {
        // If received data, display message
        lcd_send_command(0x80);
        lcd_print("DATA UNAVAILABLE");
        lcd_send_command(0xC0);
        lcd_print("S0: RX IDLE     ");
        xEventGroupWaitBits(resources.lifecycle_events, PIPELINE_STOP_BIT,
                             pdFALSE, pdTRUE, portMAX_DELAY);
    }
    task_park(PIPELINE_UI_STOPPED_BIT);
}
*/

void uart_Ring_Buffer_task(void *pvParameters) {
    (void)pvParameters;

    uint8_t rx_chunk[64];
    uart_event_t event;
    bool data_reported = false;

    TickType_t timeout = pdMS_TO_TICKS(10);
    if (timeout == 0) {
        timeout = 1;
    }

    if (task_wait_for_start()) {
        while ((xEventGroupGetBits(resources.lifecycle_events) &
                PIPELINE_STOP_BIT) == 0) {

            // Block for an event, but wake periodically to check shutdown.
            if (xQueueReceive(resources.uart_events, &event,
                              timeout) == pdTRUE) {
                if (event.type == UART_FIFO_OVF    ||
                    event.type == UART_BUFFER_FULL ||
                    event.type == UART_FRAME_ERR   ||
                    event.type == UART_PARITY_ERR  ||
                    event.type == UART_BREAK) {
                    // Discard uncertain input for this basic reception test.
                    uart_flush_input(UART_PORT_NUM);
                    continue;
                }
            }

            // Nonblocking read also handles bytes whose event was lost/coalesced.
            int len = uart_read_bytes(UART_PORT_NUM, rx_chunk,
                                      sizeof(rx_chunk), 0);

            if (len > 0 && !data_reported) {
                // Notify the separate LCD task only after actual reception.
                xEventGroupSetBits(resources.lifecycle_events,
                                   PIPELINE_DATA_RX_BIT);
                data_reported = true;
            }

            // Testing only: bytes are consumed here, not decoded into frames.
        }
    }

    task_park(PIPELINE_RX_STOPPED_BIT);
}


void lcd_prediction_task(void *pvParameters) {
    (void)pvParameters;

    if (task_wait_for_start()) {
        lcd_send_command(0x80);
        lcd_print("WAITING FOR DATA");
        lcd_send_command(0xC0);
        lcd_print("UART RX TEST    ");

        EventBits_t bits = xEventGroupWaitBits(
            resources.lifecycle_events,
            PIPELINE_DATA_RX_BIT | PIPELINE_STOP_BIT,
            pdFALSE,
            pdFALSE,
            portMAX_DELAY
        );

        if ((bits & PIPELINE_STOP_BIT) == 0 &&
            (bits & PIPELINE_DATA_RX_BIT) != 0) {
            lcd_send_command(0x80);
            lcd_print("DATA TRANSFERRED");
            lcd_send_command(0xC0);
            lcd_print("TEST: BYTES ONLY");

            // Keep the message displayed without repeatedly writing to the LCD.
            xEventGroupWaitBits(resources.lifecycle_events,
                               PIPELINE_STOP_BIT,
                               pdFALSE,
                               pdTRUE,
                               portMAX_DELAY);
        }
    }

    task_park(PIPELINE_UI_STOPPED_BIT);
}