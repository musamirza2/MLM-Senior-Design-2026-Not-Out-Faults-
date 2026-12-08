#!/usr/bin/env python3
"""HOST-ONLY S0 lifecycle regression; Python stdlib + a host C compiler.

Run: python3 hardware/firmware/esp-idf/tools/test_s0_lifecycle.py
Optionally select the compiler with CC (default: cc).

All generated headers, harnesses and executables live in TemporaryDirectory.
The harness includes ACTUAL uart_buffer.c for explicitly test-only private-state
inspection, and uses the actual public header, board.h and peripherals.h. No
lifecycle implementation is copied and no production mocking guards are needed.

Scheduler LIMITS: tasks are recorded, not scheduled concurrently. On a stop wait,
eligible worker entry points run deterministically with STOP already set; their
actual acknowledgment/park code executes. A separate render probe runs each real
worker until its first blocking wait. setjmp/longjmp represents blocking/parking,
not stack resumption. A park-delay probe yields just after setting an ack bit;
vTaskDelay advances that worker's synthetic completion to suspended, or leaves it
pending indefinitely. No worker stack or kernel execution is resumed. Ack/park
withholding models control-plane timeout, not a real deadline or scheduler
failure. This cannot validate races, cross-core visibility,
IDF ABI/driver behavior, heap fragmentation, LCD timing/errors, wiring, console
routing on hardware, throughput, inference, or a target build/boot. Stub allocation
counts measure stub-owned objects only. These are host regression results only.
Exit status is nonzero for assertion/build failures or reported production bugs;
known bugs are deliberately not marked as passing/expected failures.
"""

import os
from pathlib import Path
import shlex
import subprocess
import tempfile


COMMON = r'''
#ifndef HOST_STUBS_H
#define HOST_STUBS_H
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <setjmp.h>
typedef int esp_err_t;
#define ESP_OK 0
#define ESP_FAIL -1
#define ESP_ERR_INVALID_STATE 0x103
#define ESP_ERR_INVALID_ARG 0x102
#define ESP_ERR_NO_MEM 0x101
#define ESP_ERR_TIMEOUT 0x107
typedef unsigned TickType_t;
typedef unsigned EventBits_t;
typedef int BaseType_t;
typedef unsigned UBaseType_t;
typedef int uart_port_t;
typedef int gpio_num_t;
typedef int i2c_port_t;
typedef struct host_event *EventGroupHandle_t;
typedef struct host_task *TaskHandle_t;
typedef struct host_queue *QueueHandle_t;
typedef void (*TaskFunction_t)(void *);
typedef enum { eRunning, eReady, eBlocked, eSuspended, eDeleted, eInvalid } eTaskState;
#define BIT0 1u
#define BIT1 2u
#define BIT2 4u
#define BIT3 8u
#define pdFALSE 0
#define pdTRUE 1
#define pdPASS 1
#define pdMS_TO_TICKS(ms) ((TickType_t)((ms) / 10))
#define portMAX_DELAY UINT32_MAX
#define UART_NUM_0 0
#define UART_NUM_MAX 3
#define UART_DATA_8_BITS 8
#define UART_PARITY_DISABLE 0
#define UART_STOP_BITS_1 1
#define UART_HW_FLOWCTRL_DISABLE 0
#define UART_SCLK_DEFAULT 0
#define UART_PIN_NO_CHANGE -1
#define GPIO_NUM_43 43
#define GPIO_NUM_44 44
#define GPIO_IS_VALID_GPIO(pin) ((pin) >= 0 && (pin) < 49)
#define GPIO_IS_VALID_OUTPUT_GPIO(pin) GPIO_IS_VALID_GPIO(pin)
typedef struct {
    int baud_rate, data_bits, parity, stop_bits, flow_ctrl, source_clk;
} uart_config_t;
void host_log(const char *tag, const char *fmt, ...);
#define ESP_LOGE(...) host_log(__VA_ARGS__)
#define ESP_LOGI(...) host_log(__VA_ARGS__)
const char *esp_err_to_name(esp_err_t err);
EventGroupHandle_t xEventGroupCreate(void);
void vEventGroupDelete(EventGroupHandle_t group);
EventBits_t xEventGroupSetBits(EventGroupHandle_t group, EventBits_t bits);
EventBits_t xEventGroupWaitBits(EventGroupHandle_t group, EventBits_t bits,
                              BaseType_t clear, BaseType_t all, TickType_t ticks);
BaseType_t xTaskCreate(TaskFunction_t fn, const char *name, unsigned stack,
                      void *arg, UBaseType_t priority, TaskHandle_t *out);
TaskHandle_t xTaskGetCurrentTaskHandle(void);
void vTaskDelete(TaskHandle_t task);
void vTaskSuspend(TaskHandle_t task);
eTaskState eTaskGetState(TaskHandle_t task);
void vTaskDelay(TickType_t ticks);
bool uart_is_driver_installed(uart_port_t port);
esp_err_t uart_param_config(uart_port_t port, const uart_config_t *config);
esp_err_t uart_set_pin(uart_port_t port, int tx, int rx, int rts, int cts);
esp_err_t uart_driver_install(uart_port_t port, int rx, int tx, int count,
                              QueueHandle_t *out, int flags);
esp_err_t uart_driver_delete(uart_port_t port);
esp_err_t uart_set_rx_full_threshold(uart_port_t port, int threshold);
esp_err_t uart_set_rx_timeout(uart_port_t port, int timeout);
esp_err_t uart_flush_input(uart_port_t port);
void lcd_send_command(uint8_t command);
void lcd_print(const char *text);
/* S0 must not acquire bytes, consume prediction queues, or invoke inference.
 * Poisoning makes even an unexecuted reference a build failure (GCC/Clang). */
#pragma GCC poison uart_read_bytes uart_read uart_write_bytes xQueueReceive
#pragma GCC poison score model_predict model_standardize feature_extract
#endif
'''


HARNESS = r'''
#include "host_stubs.h"
#include "uart_buffer.h"
/* TEST ONLY: include production source to inspect private resources/state. */
#include "uart_buffer.c"

#define CHECK(expr) do { if (!(expr)) { \
    fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr); \
    exit(1); } } while (0)
enum fault { NONE, EVENT_ALLOC, UI_CREATE, RX_CREATE, PARAM, PIN, INSTALL,
             THRESHOLD, TIMEOUT, FLUSH };
struct host_event { EventBits_t bits; };
struct host_queue { int marker; };
struct host_task {
    TaskFunction_t fn;
    void *arg;
    EventBits_t ack;
    bool parked;
    bool park_pending;
    int park_delays_remaining;
};
static enum fault fault;
static int delete_failures;
static EventBits_t withheld;
static EventBits_t deferred_park;
static int park_after_delays;
static unsigned delay_calls, delay_call_limit;
static int live_events, live_tasks, live_queues;
static int event_allocs, event_frees, task_allocs, task_frees;
static int queue_allocs, queue_frees, installs, deletes, delete_calls;
static int config_calls, pin_calls, flush_calls;
static bool installed, foreign;
static bool threshold_ready, timeout_ready;
static QueueHandle_t driver_queue;
static TaskHandle_t current;
static jmp_buf worker_escape;
static bool executing_worker;
static int lcd_commands, lcd_lines;
static unsigned cases;
static unsigned bugs;

void host_log(const char *tag, const char *fmt, ...) {
    /* Keep arguments evaluated without emitting expected failure-path logs. */
    (void)tag;
    (void)fmt;
}
const char *esp_err_to_name(esp_err_t err) { (void)err; return "host error"; }
static esp_err_t injected(enum fault point) { return fault == point ? ESP_FAIL : ESP_OK; }
static void port_check(uart_port_t port) { CHECK(port == UART_PORT_NUM); }

EventGroupHandle_t xEventGroupCreate(void) {
    if (fault == EVENT_ALLOC) return NULL;
    EventGroupHandle_t group = calloc(1, sizeof(*group));
    CHECK(group != NULL);
    ++live_events; ++event_allocs;
    return group;
}
void vEventGroupDelete(EventGroupHandle_t group) {
    CHECK(group != NULL && live_events == 1 && live_tasks == 0);
    CHECK(!resources.uart_owned);
    free(group); --live_events; ++event_frees;
}
EventBits_t xEventGroupSetBits(EventGroupHandle_t group, EventBits_t bits) {
    CHECK(group != NULL && live_events == 1);
    if ((bits & (PIPELINE_RX_STOPPED_BIT | PIPELINE_UI_STOPPED_BIT)) != 0) {
        CHECK(executing_worker && current != NULL);
        CHECK(bits == current->ack);
    }
    if ((bits & PIPELINE_START_BIT) != 0) {
        CHECK(live_tasks == 2 && installed && resources.uart_owned);
        CHECK(flush_calls > 0 && resources.state == PIPELINE_RUNNING);
    }
    group->bits |= bits;
    if ((bits & deferred_park) != 0) {
        CHECK(executing_worker && current != NULL && !current->parked);
        current->park_pending = true;
        current->park_delays_remaining = park_after_delays;
        /* Model the cross-core gap after ack publication but before SetBits
         * returns and the worker suspends. No real stack resumption occurs. */
        longjmp(worker_escape, 1);
    }
    return group->bits;
}
static void run_worker(TaskHandle_t task) {
    CHECK(task != NULL && !executing_worker);
    current = task;
    executing_worker = true;
    if (setjmp(worker_escape) == 0) {
        task->fn(task->arg);
        CHECK(false); /* Actual worker must block or park, never return. */
    }
    executing_worker = false;
    current = NULL;
}
EventBits_t xEventGroupWaitBits(EventGroupHandle_t group, EventBits_t bits,
                              BaseType_t clear, BaseType_t all, TickType_t ticks) {
    CHECK(group != NULL && clear == pdFALSE && ticks > 0);
    if (!executing_worker) {
        CHECK(all == pdTRUE && ticks != portMAX_DELAY);
        CHECK((group->bits & PIPELINE_STOP_BIT) != 0);
        TaskHandle_t tasks[] = {resources.ui_task, resources.rx_task};
        for (size_t i = 0; i < sizeof(tasks) / sizeof(tasks[0]); ++i) {
            TaskHandle_t task = tasks[i];
            if (task && !task->parked && !task->park_pending &&
                !(withheld & task->ack)) run_worker(task);
        }
    } else {
        CHECK(ticks == portMAX_DELAY);
        bool ready = all ? (group->bits & bits) == bits : (group->bits & bits) != 0;
        if (!ready) longjmp(worker_escape, 1); /* Render probe reaches blocking wait. */
    }
    return group->bits;
}
BaseType_t xTaskCreate(TaskFunction_t fn, const char *name, unsigned stack,
                      void *arg, UBaseType_t priority, TaskHandle_t *out) {
    CHECK(out != NULL && *out == NULL && resources.state == PIPELINE_STARTING);
    CHECK(!(resources.lifecycle_events->bits & PIPELINE_START_BIT));
    bool ui = fn == lcd_prediction_task;
    CHECK(ui || fn == uart_Ring_Buffer_task);
    CHECK(strcmp(name, ui ? "lcd_prediction" : "uart_rx_task") == 0);
    CHECK(stack == (ui ? UART_UI_TASK_STACK_SIZE : UART_RX_TASK_STACK_SIZE));
    CHECK(priority == (ui ? UART_UI_TASK_PRIORITY : UART_RX_TASK_PRIORITY));
    if (fault == (ui ? UI_CREATE : RX_CREATE)) return !pdPASS;
    TaskHandle_t task = calloc(1, sizeof(*task));
    CHECK(task != NULL);
    task->fn = fn; task->arg = arg;
    task->ack = ui ? PIPELINE_UI_STOPPED_BIT : PIPELINE_RX_STOPPED_BIT;
    *out = task;
    ++live_tasks; ++task_allocs;
    return pdPASS;
}
TaskHandle_t xTaskGetCurrentTaskHandle(void) { return current; }
eTaskState eTaskGetState(TaskHandle_t task) {
    CHECK(task != NULL && !executing_worker);
    CHECK(task == resources.rx_task || task == resources.ui_task);
    return task->parked ? eSuspended : eReady;
}
void vTaskDelay(TickType_t ticks) {
    CHECK(ticks == 1 && !executing_worker && deferred_park != 0);
    CHECK(++delay_calls <= delay_call_limit); /* Fail boundedly if teardown spins. */
    /* Every delay must precede ANY worker, driver, queue or event-group release. */
    CHECK(live_tasks == 2 && live_events == 1 && live_queues == 1);
    CHECK(resources.rx_task != NULL && resources.ui_task != NULL);
    CHECK(resources.state == PIPELINE_STOPPING && resources.uart_owned && installed);
    CHECK(resources.uart_events == driver_queue && resources.lifecycle_events != NULL);
    TaskHandle_t tasks[] = {resources.rx_task, resources.ui_task};
    for (size_t i = 0; i < sizeof(tasks) / sizeof(tasks[0]); ++i) {
        TaskHandle_t task = tasks[i];
        CHECK(resources.lifecycle_events->bits & task->ack);
        if (!task->park_pending) continue;
        if (task->park_delays_remaining < 0) continue; /* Never parks this attempt. */
        CHECK(task->park_delays_remaining > 0);
        if (--task->park_delays_remaining == 0) {
            task->park_pending = false;
            task->parked = true;
        }
    }
}
void vTaskSuspend(TaskHandle_t task) {
    CHECK(task == NULL && executing_worker && current != NULL);
    CHECK(resources.lifecycle_events->bits & current->ack);
    current->parked = true;
    longjmp(worker_escape, 1);
}
void vTaskDelete(TaskHandle_t task) {
    CHECK(task != NULL && task->parked && !task->park_pending && !executing_worker);
    CHECK(resources.lifecycle_events->bits & task->ack);
    free(task); --live_tasks; ++task_frees;
}
bool uart_is_driver_installed(uart_port_t port) { port_check(port); return installed; }
esp_err_t uart_param_config(uart_port_t port, const uart_config_t *config) {
    port_check(port); ++config_calls;
    CHECK(!installed && config->baud_rate == UART_BAUD_RATE);
    CHECK(config->data_bits == UART_DATA_8_BITS && config->parity == UART_PARITY_DISABLE);
    CHECK(config->stop_bits == UART_STOP_BITS_1);
    CHECK(config->flow_ctrl == UART_HW_FLOWCTRL_DISABLE && config->source_clk == UART_SCLK_DEFAULT);
    return injected(PARAM);
}
esp_err_t uart_set_pin(uart_port_t port, int tx, int rx, int rts, int cts) {
    port_check(port); ++pin_calls;
    CHECK(tx == UART_TX_PIN && rx == UART_RX_PIN);
    CHECK(rts == UART_PIN_NO_CHANGE && cts == UART_PIN_NO_CHANGE);
    return injected(PIN);
}
esp_err_t uart_driver_install(uart_port_t port, int rx, int tx, int count,
                              QueueHandle_t *out, int flags) {
    port_check(port);
    CHECK(!installed && !foreign && out != NULL && *out == NULL);
    CHECK(rx == RX_BUF_SIZE && tx == 0 && count == UART_RX_EVENT_QUEUE_SIZE && flags == 0);
    if (fault == INSTALL) return ESP_FAIL;
    driver_queue = calloc(1, sizeof(*driver_queue));
    CHECK(driver_queue != NULL);
    *out = driver_queue; installed = true;
    threshold_ready = false; timeout_ready = false;
    ++installs; ++live_queues; ++queue_allocs;
    return ESP_OK;
}
esp_err_t uart_driver_delete(uart_port_t port) {
    port_check(port); ++delete_calls;
    CHECK(installed && !foreign && resources.uart_owned);
    /* Initializer rollback may remove the driver while workers still wait at
     * the unreleased start barrier. Normal teardown must delete workers first. */
    CHECK(live_tasks == 0 ||
          (resources.state == PIPELINE_STARTING &&
           !(resources.lifecycle_events->bits & PIPELINE_START_BIT)));
    CHECK(resources.uart_events == driver_queue && driver_queue != NULL);
    if (delete_failures > 0) { --delete_failures; return ESP_FAIL; }
    free(driver_queue); driver_queue = NULL; installed = false;
    ++deletes; --live_queues; ++queue_frees;
    return ESP_OK;
}
esp_err_t uart_set_rx_full_threshold(uart_port_t port, int threshold) {
    port_check(port); CHECK(installed && threshold == UART_RX_FIFO_FULL_THRESHOLD);
    if (fault != THRESHOLD) threshold_ready = true;
    return injected(THRESHOLD);
}
esp_err_t uart_set_rx_timeout(uart_port_t port, int timeout) {
    port_check(port); CHECK(installed && timeout == UART_RX_TIMEOUT_SYMBOLS);
    if (fault != TIMEOUT) timeout_ready = true;
    return injected(TIMEOUT);
}
esp_err_t uart_flush_input(uart_port_t port) {
    port_check(port); ++flush_calls;
    CHECK(installed && resources.uart_owned && live_tasks == 2);
    CHECK(!(resources.lifecycle_events->bits & PIPELINE_START_BIT));
    return injected(FLUSH);
}
void lcd_send_command(uint8_t command) {
    CHECK(executing_worker && current == resources.ui_task);
    CHECK(command == (lcd_commands % 2 == 0 ? 0x80 : 0xC0));
    ++lcd_commands;
}
void lcd_print(const char *text) {
    CHECK(executing_worker && current == resources.ui_task);
    CHECK(strcmp(text, lcd_lines % 2 == 0 ? "DATA UNAVAILABLE" : "S0: RX IDLE     ") == 0);
    ++lcd_lines;
}

static void clean(void) {
    CHECK(resources.state == PIPELINE_UNINITIALIZED);
    CHECK(resources.lifecycle_events == NULL && resources.uart_events == NULL);
    CHECK(resources.rx_task == NULL && resources.ui_task == NULL && !resources.uart_owned);
    CHECK(live_events == 0 && live_tasks == 0 && live_queues == 0);
    CHECK(event_allocs == event_frees && task_allocs == task_frees);
    CHECK(queue_allocs == queue_frees && installs == deletes && !installed);
}
static void retained(void) {
    CHECK(resources.lifecycle_events != NULL && live_events == 1);
    CHECK(resources.uart_owned && installed && live_queues == 1);
    CHECK(resources.uart_events == driver_queue && driver_queue != NULL);
    CHECK(event_allocs - event_frees == 1 && queue_allocs - queue_frees == 1);
    CHECK(task_allocs - task_frees == live_tasks);
}
static void passed(const char *name) { ++cases; printf("PASS %s\n", name); }

static void normal_tests(void) {
    clean();
    CHECK(pipeline_stop() == ESP_OK); clean(); passed("stop before init");
    CHECK(pipeline_start() == ESP_ERR_INVALID_STATE);
    CHECK(RX_RING_BUFFER_Init() == ESP_ERR_INVALID_STATE); clean();
    passed("start/driver init before init rejected");

    CHECK(pipeline_init() == ESP_OK && pipeline_stop() == ESP_OK); clean();
    passed("init then stop without driver or tasks");

    CHECK(pipeline_init() == ESP_OK);
    EventGroupHandle_t group = resources.lifecycle_events;
    CHECK(pipeline_init() == ESP_ERR_INVALID_STATE && resources.lifecycle_events == group);
    CHECK(RX_RING_BUFFER_Init() == ESP_OK);
    QueueHandle_t queue = resources.uart_events;
    int installed_before = installs;
    CHECK(RX_RING_BUFFER_Init() == ESP_ERR_INVALID_STATE);
    CHECK(resources.uart_events == queue && installs == installed_before);
    CHECK(pipeline_start() == ESP_OK && installs == installed_before);
    TaskHandle_t rx = resources.rx_task, ui = resources.ui_task;
    CHECK(pipeline_start() == ESP_ERR_INVALID_STATE);
    CHECK(pipeline_init() == ESP_ERR_INVALID_STATE);
    CHECK(RX_RING_BUFFER_Init() == ESP_ERR_INVALID_STATE);
    CHECK(resources.rx_task == rx && resources.ui_task == ui);
    retained();
    run_worker(ui); run_worker(rx);
    CHECK(lcd_commands == 2 && lcd_lines == 2);
    CHECK(!ui->parked && !rx->parked);
    CHECK(pipeline_stop() == ESP_OK); clean();
    CHECK(pipeline_stop() == ESP_OK); clean();
    passed("init/driver init/start, duplicates preserve handles, actual idle RX/status UI, stop");

    for (int i = 0; i < 100; ++i) {
        CHECK(pipeline_init() == ESP_OK);
        CHECK(pipeline_start() == ESP_OK);
        CHECK(resources.state == PIPELINE_RUNNING && live_tasks == 2);
        retained();
        CHECK(pipeline_stop() == ESP_OK); clean();
    }
    passed("100 lifecycle loops with balanced allocation/free counts");

    fault = EVENT_ALLOC;
    CHECK(pipeline_init() == ESP_ERR_NO_MEM); clean();
    fault = NONE;
    CHECK(pipeline_init() == ESP_OK && pipeline_stop() == ESP_OK); clean();
    passed("event group allocation failure and retry");

    const char *names[] = {"UI task create", "RX task create", "UART param", "UART pin",
                           "UART install", "UART threshold", "UART timeout", "UART flush"};
    for (enum fault f = UI_CREATE; f <= FLUSH; f = (enum fault)(f + 1)) {
        CHECK(pipeline_init() == ESP_OK);
        fault = f;
        CHECK(pipeline_start() == (f <= RX_CREATE ? ESP_ERR_NO_MEM : ESP_FAIL));
        clean();
        fault = NONE;
        CHECK(pipeline_init() == ESP_OK && pipeline_start() == ESP_OK);
        CHECK(pipeline_stop() == ESP_OK); clean();
        printf("PASS %s failure rollback and fresh retry\n", names[f - UI_CREATE]); ++cases;
    }

    /* Initializer rollback can fail independently of pipeline_start cleanup. */
    for (enum fault f = THRESHOLD; f <= TIMEOUT; f = (enum fault)(f + 1)) {
        CHECK(pipeline_init() == ESP_OK);
        fault = f; delete_failures = 1;
        CHECK(RX_RING_BUFFER_Init() == ESP_FAIL);
        retained(); CHECK(live_tasks == 0);
        queue = resources.uart_events; group = resources.lifecycle_events;
        CHECK(RX_RING_BUFFER_Init() == ESP_ERR_INVALID_STATE);
        CHECK(resources.uart_events == queue && resources.lifecycle_events == group);
        fault = NONE;
        CHECK(pipeline_stop() == ESP_OK); clean();
    }
    passed("threshold/timeout rollback delete failure retains driver/event handle for stop retry");

    CHECK(pipeline_init() == ESP_OK && pipeline_start() == ESP_OK);
    delete_failures = 1;
    queue = resources.uart_events; group = resources.lifecycle_events;
    CHECK(pipeline_stop() == ESP_FAIL);
    retained(); CHECK(live_tasks == 0 && resources.state == PIPELINE_STOPPING);
    CHECK(resources.uart_events == queue && resources.lifecycle_events == group);
    CHECK(pipeline_init() == ESP_ERR_INVALID_STATE && pipeline_start() == ESP_ERR_INVALID_STATE);
    CHECK(pipeline_stop() == ESP_OK); clean();
    passed("stop driver delete failure retains resources and retry succeeds");

    CHECK(pipeline_init() == ESP_OK);
    fault = FLUSH; delete_failures = 1;
    CHECK(pipeline_start() == ESP_FAIL);
    retained(); CHECK(live_tasks == 0 && resources.state == PIPELINE_STOPPING);
    fault = NONE;
    CHECK(pipeline_stop() == ESP_OK); clean();
    passed("startup cleanup delete failure and stop retry");

    EventBits_t masks[] = {PIPELINE_RX_STOPPED_BIT, PIPELINE_UI_STOPPED_BIT,
                          PIPELINE_RX_STOPPED_BIT | PIPELINE_UI_STOPPED_BIT};
    for (size_t i = 0; i < sizeof(masks) / sizeof(masks[0]); ++i) {
        CHECK(pipeline_init() == ESP_OK && pipeline_start() == ESP_OK);
        rx = resources.rx_task; ui = resources.ui_task;
        group = resources.lifecycle_events; queue = resources.uart_events;
        int frees = task_frees, calls = delete_calls;
        withheld = masks[i];
        CHECK(pipeline_stop() == ESP_ERR_TIMEOUT);
        CHECK(pipeline_stop() == ESP_ERR_TIMEOUT);
        retained(); CHECK(live_tasks == 2 && task_frees == frees && delete_calls == calls);
        CHECK(resources.rx_task == rx && resources.ui_task == ui);
        CHECK(resources.lifecycle_events == group && resources.uart_events == queue);
        CHECK(resources.state == PIPELINE_STOPPING);
        CHECK(pipeline_init() == ESP_ERR_INVALID_STATE && pipeline_start() == ESP_ERR_INVALID_STATE);
        withheld = 0;
        CHECK(pipeline_stop() == ESP_OK); clean();
    }
    passed("RX/UI/both stop ack timeouts retain ALL handles across two timeouts; retry");

    for (size_t i = 0; i < sizeof(masks) / sizeof(masks[0]); ++i) {
        CHECK(pipeline_init() == ESP_OK && pipeline_start() == ESP_OK);
        deferred_park = masks[i]; park_after_delays = 3;
        unsigned before = delay_calls;
        delay_call_limit = before + 3;
        CHECK(pipeline_stop() == ESP_OK);
        CHECK(delay_calls - before == 3); clean();
        deferred_park = 0;
    }
    passed("RX/UI/both acknowledged before suspension: three delays then park, stop succeeds");

    for (size_t i = 0; i < sizeof(masks) / sizeof(masks[0]); ++i) {
        CHECK(pipeline_init() == ESP_OK && pipeline_start() == ESP_OK);
        rx = resources.rx_task; ui = resources.ui_task;
        group = resources.lifecycle_events; queue = resources.uart_events;
        int frees = task_frees, calls = delete_calls;
        int group_frees = event_frees, driver_queue_frees = queue_frees;
        deferred_park = masks[i]; park_after_delays = -1;
        unsigned before = delay_calls;
        delay_call_limit = before + 2 * stop_timeout_ticks();
        for (unsigned attempt = 1; attempt <= 2; ++attempt) {
            CHECK(pipeline_stop() == ESP_ERR_TIMEOUT);
            CHECK(delay_calls - before == attempt * stop_timeout_ticks());
            CHECK((group->bits & (PIPELINE_RX_STOPPED_BIT | PIPELINE_UI_STOPPED_BIT)) ==
                  (PIPELINE_RX_STOPPED_BIT | PIPELINE_UI_STOPPED_BIT));
            retained(); CHECK(live_tasks == 2 && resources.state == PIPELINE_STOPPING);
            CHECK(resources.rx_task == rx && resources.ui_task == ui);
            CHECK(resources.lifecycle_events == group && resources.uart_events == queue);
            CHECK(task_frees == frees && delete_calls == calls);
            CHECK(event_frees == group_frees && queue_frees == driver_queue_frees);
            CHECK(rx->parked == !(masks[i] & PIPELINE_RX_STOPPED_BIT));
            CHECK(ui->parked == !(masks[i] & PIPELINE_UI_STOPPED_BIT));
            CHECK(pipeline_init() == ESP_ERR_INVALID_STATE);
            CHECK(pipeline_start() == ESP_ERR_INVALID_STATE);
        }
        /* Release the pending synthetic completion; do not replay worker entry
         * points or publish a fresh ack on retry. The existing ack must suffice. */
        if (rx->park_pending) rx->park_delays_remaining = 1;
        if (ui->park_pending) ui->park_delays_remaining = 1;
        delay_call_limit = delay_calls + 1;
        CHECK(pipeline_stop() == ESP_OK);
        CHECK(delay_calls - before == 2 * stop_timeout_ticks() + 1); clean();
        deferred_park = 0;
    }
    passed("RX/UI/both acked but never park: bounded timeouts retain ALL resources; retry cleans");

    CHECK(pipeline_init() == ESP_OK);
    fault = RX_CREATE; withheld = PIPELINE_UI_STOPPED_BIT;
    CHECK(pipeline_start() == ESP_ERR_TIMEOUT);
    CHECK(live_tasks == 1 && live_events == 1 && live_queues == 0);
    CHECK(resources.ui_task != NULL && resources.rx_task == NULL);
    CHECK(resources.state == PIPELINE_STOPPING);
    fault = NONE; withheld = 0;
    CHECK(pipeline_stop() == ESP_OK); clean();
    passed("partial startup stop ack timeout retention and retry");

    CHECK(pipeline_init() == ESP_OK && pipeline_start() == ESP_OK);
    TaskHandle_t workers[] = {resources.rx_task, resources.ui_task};
    for (size_t i = 0; i < sizeof(workers) / sizeof(workers[0]); ++i) {
        current = workers[i];
        CHECK(pipeline_stop() == ESP_ERR_INVALID_STATE);
        CHECK(resources.state == PIPELINE_RUNNING);
        CHECK(!(resources.lifecycle_events->bits & PIPELINE_STOP_BIT));
        retained(); CHECK(live_tasks == 2);
        current = NULL;
    }
    CHECK(pipeline_stop() == ESP_OK); clean();
    passed("RX and UI callers cannot stop their own pipeline");

    for (int via_start = 0; via_start < 2; ++via_start) {
        CHECK(pipeline_init() == ESP_OK);
        foreign = true; installed = true;
        int calls = delete_calls, configs = config_calls;
        CHECK((via_start ? pipeline_start() : RX_RING_BUFFER_Init()) == ESP_ERR_INVALID_STATE);
        CHECK(pipeline_stop() == ESP_OK);
        CHECK(installed && foreign && delete_calls == calls && config_calls == configs);
        CHECK(resources.uart_events == NULL && !resources.uart_owned);
        foreign = false; installed = false; clean();
    }
    passed("foreign driver rejected without configuration or deletion (direct and start)");

    /* A retained owned handle is not evidence that configuration succeeded.
     * Report this as a genuine failing regression, not an expected-success test.
     * Keep running so both build variants and cleanup are still verified. */
    for (enum fault f = THRESHOLD; f <= TIMEOUT; f = (enum fault)(f + 1)) {
        CHECK(pipeline_init() == ESP_OK);
        fault = f; delete_failures = 1;
        CHECK(RX_RING_BUFFER_Init() == ESP_FAIL);
        retained();
        fault = NONE;
        esp_err_t result = pipeline_start();
        if (result == ESP_OK && !(threshold_ready && timeout_ready)) {
            ++bugs;
            fprintf(stderr, "BUG: pipeline_start accepted partially configured owned UART "
                    "after %s failure + rollback delete failure\n",
                    f == THRESHOLD ? "threshold" : "timeout");
        } else {
            passed("partially configured retained driver is not started");
        }
        CHECK(pipeline_stop() == ESP_OK); clean();
    }
}

static void console_tests(void) {
    clean(); CHECK(pipeline_init() == ESP_OK);
    CHECK(RX_RING_BUFFER_Init() == ESP_ERR_INVALID_STATE);
    CHECK(config_calls == 0 && pin_calls == 0 && installs == 0);
    CHECK(pipeline_start() == ESP_ERR_INVALID_STATE);
    CHECK(config_calls == 0 && installs == 0 && delete_calls == 0);
    clean(); passed("separate same-UART console build rejects direct init/start and cleans tasks");
}
int main(int argc, char **argv) {
    CHECK(argc == 2);
    if (strcmp(argv[1], "console") == 0) console_tests(); else normal_tests();
    clean();
    printf("HOST-ONLY: %u cases passed, %u bugs; balanced events=%d tasks=%d driver queues=%d\n",
           cases, bugs, event_allocs, task_allocs, queue_allocs);
    return bugs == 0 ? 0 : 1;
}
'''


def main():
    project = Path(__file__).resolve().parents[1]
    communication = project / "components/Communication"
    drivers = project / "components/drivers/include"
    compiler = shlex.split(os.environ.get("CC", "cc"))
    if not compiler:
        raise SystemExit("CC must name a host C compiler")
    with tempfile.TemporaryDirectory(prefix="s0-host-lifecycle-") as directory:
        temporary = Path(directory)
        headers = [
            "esp_err.h", "esp_log.h", "lcd.h", "freertos/FreeRTOS.h",
            "freertos/task.h", "freertos/event_groups.h", "driver/uart.h",
            "driver/gpio.h", "driver/i2c_master.h",
        ]
        (temporary / "host_stubs.h").write_text(COMMON)
        for header in headers:
            path = temporary / header
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text('#include "host_stubs.h"\n')
        harness = temporary / "harness.c"
        harness.write_text(HARNESS)
        # Also compile the actual public header as the first/only project include.
        header_probe = temporary / "header_probe.c"
        header_probe.write_text('#include "uart_buffer.h"\nint main(void) { return 0; }\n')
        flags = ["-std=c11", "-Wall", "-Wextra", "-Werror"]
        includes = ["-I" + str(path) for path in (
            temporary, communication / "include", communication / "src", drivers,
        )]
        subprocess.run(compiler + flags + includes + ["-fsyntax-only", str(header_probe)], check=True)
        print("PASS actual uart_buffer.h self-contained compile", flush=True)
        failed = False
        for variant in ("normal", "console"):
            (temporary / "sdkconfig.h").write_text(
                "#define CONFIG_ESP_CONSOLE_UART 1\n#define CONFIG_ESP_CONSOLE_UART_NUM 0\n"
                if variant == "console" else "/* Host console is not on sample UART. */\n"
            )
            executable = temporary / ("s0_" + variant)
            command = compiler + flags + includes + [str(harness), "-o", str(executable)]
            print("HOST-ONLY build:", shlex.join(command), flush=True)
            subprocess.run(command, check=True)
            result = subprocess.run([str(executable), variant], check=False)
            failed = failed or result.returncode != 0
    print("PASS forbidden UART read/inference references compile guard in both builds")
    print("HOST-ONLY " + ("FAIL (see reported bugs/failures)." if failed else "PASS."))
    print("No target build, concurrency, timing or hardware validation.")
    return 1 if failed else 0


if __name__ == "__main__":
    raise SystemExit(main())
