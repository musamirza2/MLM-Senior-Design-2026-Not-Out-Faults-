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

#define WINDOW_SIZE 32
#define WINDOW_MASK (WINDOW_SIZE - 1)
#define NUM_CHANNELS 6

typedef struct {
    float    samples[WINDOW_SIZE][NUM_CHANNELS];
    float    sum_sq[NUM_CHANNELS];
    uint16_t head;
    uint16_t count;

} SampleWindow_t;

static SampleWindow_t g_window;

void window_init(SampleWindow_t *win) {
    memset(win, 0, sizeof(SampleWindow_t));
}

void window_update(SampleWindow_t *win, const float pt[NUM_CHANNELS], float rms_out[NUM_CHANNELS]) {
    uint16_t idx = win->head & WINDOW_MASK;

    for(int i = 0; i < NUM_CHANNELS; i++) {
        float oldest = win->samples[idx][i];
        float newest = pt[i];

        win->samples[idx][i] = newest;
        win->sum_sq[i] += (newest * newest) - (oldest * oldest);
        if (win->sum_sq[i] < 0.0f) {
            win->sum_sq[i] = 0.0f;
        }

        rms_out[i] = sqrtf(win->sum_sq[i] / (float)WINDOW_SIZE)
    }

    win->head++;
    if(win->count < WINDOW_SIZE) {
        win->count++;
    }
    
}