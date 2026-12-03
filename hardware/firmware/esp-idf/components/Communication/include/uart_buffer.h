#ifndef UART_BUFFER_H
#define UART_BUFFER_H

#include "esp_err.h"

/* Lifecycle calls are serialized by the startup/control task. */
esp_err_t pipeline_init(void);
esp_err_t pipeline_start(void);
esp_err_t pipeline_stop(void);

/*
 * @brief Initialize receiving ring buffer
 * @return ESP_OK on success, or an error code on failure.
 */
esp_err_t RX_RING_BUFFER_Init(void);

/*
 * @brief S0 receiver task: blocks without reading or decoding input.
 *        Created and controlled by pipeline_start/pipeline_stop only.
 */
void uart_Ring_Buffer_task(void *pvParameters);

/* Status-only UI task in S0; no inference or prediction queue. */
void lcd_prediction_task(void *pvParameters);

#endif
