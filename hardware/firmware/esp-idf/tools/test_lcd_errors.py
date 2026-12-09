#!/usr/bin/env python3
"""Host-only LCD error tests; Python stdlib + gcc, with temporary IDF shims.

Runs actual production sources. Does not simulate electrical timing or RTOS
concurrency. Run from any directory; all build artifacts are temporary.
"""
import os
from pathlib import Path
import shlex
import subprocess
import tempfile


def main():
    project = Path(__file__).resolve().parents[1]
    components = project / "components"
    with tempfile.TemporaryDirectory(prefix="lcd-errors-") as temp:
        include = Path(temp)
        headers = {
            "esp_err.h": """
#pragma once
typedef int esp_err_t;
#define ESP_OK 0
#define ESP_FAIL -1
#define ESP_ERR_INVALID_ARG 1
#define ESP_ERR_INVALID_STATE 2
#define ESP_ERR_NO_MEM 3
#define ESP_ERR_NOT_FOUND 4
#define ESP_ERR_TIMEOUT 5
const char *esp_err_to_name(esp_err_t error);
""",
            "driver/gpio.h": """
#pragma once
typedef int gpio_num_t;
#define GPIO_NUM_8 8
#define GPIO_NUM_9 9
#define GPIO_IS_VALID_OUTPUT_GPIO(pin) ((pin) >= 0 && (pin) < 49)
""",
            "driver/uart.h": "#pragma once\n",
            "driver/i2c_master.h": """
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"
#include "driver/gpio.h"
typedef int i2c_port_t;
enum { I2C_NUM_0, I2C_NUM_1, I2C_NUM_MAX };
enum { I2C_CLK_SRC_DEFAULT, I2C_ADDR_BIT_LEN_7 };
typedef struct host_bus *i2c_master_bus_handle_t;
typedef struct host_device *i2c_master_dev_handle_t;
typedef struct {
    i2c_port_t i2c_port;
    gpio_num_t sda_io_num, scl_io_num;
    int clk_source, glitch_ignore_cnt;
    struct { unsigned enable_internal_pullup : 1; } flags;
} i2c_master_bus_config_t;
typedef struct {
    int dev_addr_length;
    uint16_t device_address;
    uint32_t scl_speed_hz;
} i2c_device_config_t;
esp_err_t i2c_new_master_bus(const i2c_master_bus_config_t *, i2c_master_bus_handle_t *);
esp_err_t i2c_del_master_bus(i2c_master_bus_handle_t);
esp_err_t i2c_master_probe(i2c_master_bus_handle_t, uint16_t, int);
esp_err_t i2c_master_bus_add_device(i2c_master_bus_handle_t, const i2c_device_config_t *, i2c_master_dev_handle_t *);
esp_err_t i2c_master_bus_rm_device(i2c_master_dev_handle_t);
esp_err_t i2c_master_transmit(i2c_master_dev_handle_t, const uint8_t *, size_t, int);
esp_err_t i2c_master_receive(i2c_master_dev_handle_t, uint8_t *, size_t, int);
esp_err_t i2c_master_transmit_receive(i2c_master_dev_handle_t, const uint8_t *, size_t, uint8_t *, size_t, int);
""",
            "esp_check.h": """
#pragma once
#include <stdlib.h>
#include "esp_err.h"
#define ESP_ERROR_CHECK(expr) do { if ((expr) != ESP_OK) abort(); } while (0)
""",
            "esp_log.h": """
#pragma once
static inline void host_log(const char *tag, const char *fmt, ...) { (void)tag; (void)fmt; }
#define ESP_LOGI(...) host_log(__VA_ARGS__)
#define ESP_LOGW(...) host_log(__VA_ARGS__)
#define ESP_LOGE(...) host_log(__VA_ARGS__)
""",
            "esp_timer.h": "#pragma once\n#include <stdint.h>\nint64_t esp_timer_get_time(void);\n",
            "esp_rom_sys.h": "#pragma once\nvoid esp_rom_delay_us(unsigned us);\n",
            "freertos/FreeRTOS.h": """
#pragma once
#include <stdint.h>
typedef uint32_t TickType_t;
#define pdMS_TO_TICKS(ms) ((TickType_t)((ms) / 10))
""",
            "freertos/task.h": "#pragma once\n#include \"FreeRTOS.h\"\nvoid vTaskDelay(TickType_t ticks);\n",
        }
        for name, content in headers.items():
            path = include / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text(content)
        executable = include / "test_lcd_errors"
        command = shlex.split(os.environ.get("CC", "gcc")) + [
            "-std=c11", "-Wall", "-Wextra", "-Werror", "-O1", "-g",
            "-fsanitize=undefined", "-fno-sanitize-recover=all",
            "-I", str(include),
            "-I", str(components / "fault_indicators/include"),
            "-I", str(components / "drivers/include"),
            str(project / "tools/test_lcd_errors.c"),
            str(components / "fault_indicators/src/i2c_driver.c"),
            str(components / "fault_indicators/src/lcd.c"),
            "-o", str(executable),
        ]
        subprocess.run(command, check=True)
        scenarios = ("persistent", "first-nibble", "second-nibble",
                     "unavailable-bus", "unavailable-device", "unavailable-attachment")
        for scenario in scenarios:
            subprocess.run([str(executable), scenario], check=True)
        print(f"PASS: {len(scenarios)} LCD host scenarios (UBSan)", flush=True)


if __name__ == "__main__":
    main()
