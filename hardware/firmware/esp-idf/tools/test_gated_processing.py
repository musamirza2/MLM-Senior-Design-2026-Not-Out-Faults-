#!/usr/bin/env python3
"""Compile/run actual C processing and model code with minimal host IDF shims.

Run from any directory. Requires Python stdlib + gcc/clang. No production mocks
or configuration changes; generated files stay in TemporaryDirectory. This is
not a simulator for FreeRTOS concurrency, I2C, physical UART or ML accuracy.
"""
import os
from pathlib import Path
import shlex
import subprocess
import tempfile


def main():
    project = Path(__file__).resolve().parents[1]
    components = project / "components"
    with tempfile.TemporaryDirectory(prefix="gated-processing-") as temp:
        include = Path(temp)
        headers = {
            "freertos/FreeRTOS.h": """
#pragma once
#include <stdint.h>
typedef uint32_t TickType_t;
typedef int portMUX_TYPE;
#define portMUX_INITIALIZER_UNLOCKED 0
#define portENTER_CRITICAL(lock) ((void)(lock))
#define portEXIT_CRITICAL(lock) ((void)(lock))
#define pdMS_TO_TICKS(ms) ((TickType_t)((ms) / 10))
""",
            "esp_err.h": "#pragma once\ntypedef int esp_err_t;\n#define ESP_OK 0\n",
            "esp_log.h": """
#pragma once
static inline void host_log(const char *tag, const char *fmt, ...) { (void)tag; (void)fmt; }
#define ESP_LOGI(...) host_log(__VA_ARGS__)
""",
            "esp_timer.h": "#pragma once\n#include <stdint.h>\nint64_t esp_timer_get_time(void);\n",
            "driver/gpio.h": "#pragma once\n",
            "driver/i2c_master.h": "#pragma once\n",
        }
        for name, content in headers.items():
            path = include / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text(content)
        executable = include / "test_gated_processing"
        command = shlex.split(os.environ.get("CC", "cc")) + [
            "-std=c11", "-Wall", "-Wextra", "-Werror", "-O1", "-g",
            "-fsanitize=undefined", "-fno-sanitize-recover=all",
            "-I", str(include),
        ]
        for directory in ("Communication/include", "Communication/src", "model/include",
                          "drivers/include", "fault_indicators/include"):
            command += ["-I", str(components / directory)]
        command += [str(project / "tools/test_gated_processing.c"),
                    str(components / "model/src/mahalanobis_model.c"),
                    str(components / "model/src/features_extraction.c"),
                    "-lm", "-o", str(executable)]
        subprocess.run(command, check=True)
        subprocess.run([str(executable)], check=True)


if __name__ == "__main__":
    main()
