#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include "uart_drivers.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/uart.h"
#include "esp_log.h"
#include "uart.h"
#include "board.h"
#include "peripherals.h"

#define FRAME_SIZE      17
#define header_big      0xAA
#define header_little   0x55

typedef struct {
    double features[21];
} prediction_request_t;

static QueueHandle_t prediction_queue = NULL;

static const char *TAG = "UART_Buffer"; 

static bool valid_port(uart_port_t port) {
    return port >= UART_NUM_0 && port < UART_NUM_MAX;
}

typedef struct __attribute__((packed)) {
    uint16_t header; // header
    uint8_t seqNum;  // 
    uint16_t v_t[3]; // Payload: voltage for a,b,c
    uint16_t i_t[3]; // Payload: current for a,b,c
    uint16_t crc16;  // CRC
} ContinousFrame_t;

esp_err_t RX_RING_BUFFER_Init(void) {
    esp_err_t err = ESP_OK;
 // Reject unconfirmed wiring instead of silently retaining a pin mapping.
    if (!valid_port(UART_PORT_NUM) || !GPIO_IS_VALID_OUTPUT_GPIO(UART_TX_PIN) ||
        !GPIO_IS_VALID_GPIO(UART_RX_PIN) || UART_TX_PIN == UART_RX_PIN) {
        return ESP_ERR_INVALID_ARG;
    }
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

    err = uart_param_config(UART_PORT_NUM, &uart_cfg);
    if (err != ESP_OK) {
        ESP_LOGE("RX_RING_BUFFER_Init", "Failed to configure UART parameters: %s", esp_err_to_name(err));
        return err;
    }
    err = uart_set_pin(UART_PORT_NUM, UART_TX_PIN, UART_RX_PIN, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE);
    if (err != ESP_OK) {
        ESP_LOGE("RX_RING_BUFFER_Init", "Failed to configure UART pins: %s", esp_err_to_name(err));
        return err;
    }

    // Allocates the 1024-byte FreeRTOS ring buffer inside uart_driver
    err = uart_driver_install(UART_PORT_NUM, RX_BUF_SIZE, 0, 0, NULL, 0);
    if (err != ESP_OK) {
        ESP_LOGE("RX_RING_BUFFER_Init", "Failed to install UART driver: %s", esp_err_to_name(err));
        return err;
    }
    // b
    uart_intr_config_t uart_intr = {
        .intr_enable_mask = UART_INTR_RXFIFO_FULL | UART_INTR_RXFIFO_TOUT,
        .rxfifo_full_thresh = FRAME_SIZE,
        .rxtimout_thresh = 2, 
    };
    err = uart_intr_config(UART_PORT_NUM, &uart_intr);
    if (err != ESP_OK) {
        ESP_LOGE("uart_intr_config", "Failed set UART interrupt and timeouts.: %s", esp_err_to_name(err));
        return err;
    }
    return err;
}

extern uint16_t crc16_ccitt(uint16_t crc, const uin16_t *data, size_t len);
extern bool window_push_and_extract(const ContinousFrame_t *frame, prediction_request_t *out_req);

void uart_Ring_Buffer_task(void *pvParameters) {
    (void)pvParameters;
    // 1. SETUP:
    uint8_t frame_buf[FRAME_SIZE];
    uint8_t rx_chunk[64];
    size_t buf_idx = 0;
    uint8_t expected_seq = 0;
    bool first_frame = true;


    while(1) {
        // Task should sleep until the UART driver triggers an event
        int len = uart_read_bytes(UART_PORT_NUM, rx_chunk, sizeof(rx_chunk), pdMS_TO_TICKS(5));
        if (len <= 0) {
            // error

        }

        for(int i = 0; i < len; i++) {
            uint8_t byte = rx_chunk[i];
            if(buf_idx == 0) {
                if(header_little == byte) {
                    frame_buf[buf_idx++] = byte;
                } else if (buf_idx == 1) {
                    if(header_big == byte) {
                        frame_buf[buf_idx++] = byte;
                    } else {
                        // false start
                    }
                } else {
                    // push data
                    frame_buf[buf_idx++] = byte;

                    if (buf_idx == FRAME_SIZE) {
                        // CRC
                        const ContinousFrame_t *frame = (const ContinousFrame_t *)frame_buf;
                        uint16_t calc_crc = crc16_ccitt(buf_idx, frame, len);
                        if (calc_crc == frame->crc16) {
                            if(!first_frame && frame->seqNum == expected_seq) {
                                // error
                            }
                            // check increment
                            expected_seq = (uint8_t)(frame->seqNum + 1);
                            first_frame = false;

                            process_verified_sample(frame);
                            buf_idx = 0;
                        } else {
                            // CRC failed
                            memmove(frame_buf, frame_buf + 1, FRAME_SIZE - 1);
                            buf_idx = FRAME_SIZE - 1;
                        }
                    }
                }
            }
        }
    }
}


void lcd_prediction_task(void *pvParameters) {
    (void)pvParameters;
    prediction_request_t request;
    double scores[11];
    char text[24];

    while (true) {
        if (xQueueReceive(prediction_queue, &request,
                          portMAX_DELAY) == pdTRUE) {
            double scaled[21];
            bool values_valid = true;

            for (int i = 0; i < 21; ++i) {
                scaled[i] = (request.features[i] - feature_mean[i])
                            / feature_scale[i];
                if (!isfinite(scaled[i])) values_valid = false;
            }
            if (!values_valid) {
                lcd_send_command(0x80);
                lcd_print("SCALING NaN/Inf ");
                ESP_LOGE("prediction", "Invalid scaled input; prediction skipped");
                continue;
            }

            score(scaled, scores);
            for (int i = 0; i < 11; ++i) {
                if (!isfinite(scores[i])) values_valid = false;
            }
            if (!values_valid) {
                lcd_send_command(0x80);
                lcd_print("MODEL NaN/Inf   ");
                ESP_LOGE("prediction", "Invalid model score; prediction skipped");
                continue;
            }

            int prediction = 0;
            for (int i = 1; i < 11; ++i) {
                if (scores[i] > scores[prediction]) {
                    prediction = i;
                }
            }

            lcd_send_command(0x80); // First row
            snprintf(text, sizeof(text), "Prediction: %-5d", prediction);
            lcd_print(text);

            lcd_send_command(0xC0); // Second row: first received value
            snprintf(text, sizeof(text), "X0:%12.4g", request.features[0]);
            lcd_print(text);
        }
    }
}


